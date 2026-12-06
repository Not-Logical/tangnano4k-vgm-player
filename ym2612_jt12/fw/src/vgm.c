/* VGM player, see vgm.h. */
#include "vgm.h"
#include "hw.h"
#include "hram.h"
#include "ff.h"

#define LEAD            4410        /* stream time kept queued: 0.1 s */
#define FIFO_RESERVE    16u         /* one player step pushes at most a few entries */
#define LOAD_CHUNK      256u        /* bytes per f_read when copying to the HyperRAM */
#define LOAD_STEP       2048u       /* bytes copied per vgm_load_more() call */
#define MAX_BLOCKS      32          /* YM2612 PCM data blocks */
#define MAX_STREAMS     2           /* DAC streams (ids 0 and 1) */

static inline void irq_off(void) { __asm volatile ("cpsid i" ::: "memory"); }
static inline void irq_on(void)  { __asm volatile ("cpsie i" ::: "memory"); }

/*------------------------------------------------------------------------
 * sound bridge
 *----------------------------------------------------------------------*/
static uint32_t ctrl_bits = SND_CTRL_RESET | SND_CTRL_PSG(16);

void snd_ctrl(uint32_t mask, uint32_t bits)
{
    irq_off();
    ctrl_bits = (ctrl_bits & ~mask) | (bits & mask);
    SND_CTRL = ctrl_bits;
    irq_on();
}

/* chips into reset, the FIFO drains (the FPGA discards it while in reset) */
static void snd_hold(void)
{
    snd_ctrl(SND_CTRL_RESET | SND_CTRL_PAUSE | SND_CTRL_MUTE, SND_CTRL_RESET);
    while (!(SND_STATUS & SND_ST_EMPTY))
        ;
    SND_VOLUME = 256u;
}

int vgm_init(void)
{
    if (SND_ID != SND_ID_VALUE)
        return -1;
    snd_hold();
    return 0;
}

/*------------------------------------------------------------------------
 * song state
 *----------------------------------------------------------------------*/
enum { ST_IDLE, ST_PLAY, ST_END };

static FIL      vf;
static int      file_open;
static uint32_t file_end;           /* bytes of VGM data (EOF offset) */
static volatile uint32_t loaded;    /* bytes copied to the HyperRAM so far */
static int      load_err;

static uint32_t hdr_version, clk_ym, clk_psg, total_smp, loop_smp, loop_pos, data_pos;
static int      other_chips;

static volatile int state;
static volatile int paused;
static uint32_t pos;                /* read position in the file */
static uint32_t pending;            /* wait still to be queued (samples) */
static uint32_t pushed;             /* stream time queued since the start */
static volatile int loops;
static volatile int fading;
static uint32_t fade_start;         /* stream time when the fade-out began */
static volatile uint32_t stalls;
static int      stalled;

/* YM2612 PCM data bank: blocks as they appear in the file */
static struct { uint32_t addr, size, ofs; } blk[MAX_BLOCKS];
static int      nblk;
static uint32_t bank_size;
static uint32_t pcm_pos;            /* 0x8n / 0xE0 pointer into the bank */

static struct stream {
    uint8_t  active, valid, port, reg, step, base, loop;
    uint32_t freq, acc, pos, remain, start, len;
} st[MAX_STREAMS];

/* level meter */
static volatile uint8_t  fm_key;        /* key on per FM channel (bit 0..5) */
static volatile uint32_t meter_hits;
static volatile uint8_t  dac_lvl, dac_on;
static volatile uint8_t  psg_att[4] = { 15, 15, 15, 15 };
static uint8_t  psg_latch;

/*------------------------------------------------------------------------
 * reading the song from the HyperRAM (PendSV only)
 *----------------------------------------------------------------------*/
/* Two small read caches. A cache only counts bytes that were already copied
 * from the card when it was filled (rbuf_len / pbuf_len), so it never keeps
 * stale HyperRAM contents of a part that is loaded later. */
static uint8_t  rbuf[64];
static uint32_t rbuf_addr, rbuf_len;
static uint8_t  pbuf[32];
static uint32_t pbuf_addr, pbuf_len;

static uint32_t fill(uint32_t a, uint8_t *buf, uint32_t size)
{
    uint32_t l = loaded;
    hram_read(a, buf, size);
    return l <= a ? 0u : (l - a < size ? l - a : size);
}

static int rd8(uint32_t a)
{
    if (a - rbuf_addr >= rbuf_len) {
        rbuf_addr = a & ~3u;
        rbuf_len = fill(rbuf_addr, rbuf, sizeof rbuf);
        if (a - rbuf_addr >= rbuf_len)
            return 0x66;                /* not loaded (only past the end of data) */
    }
    return rbuf[a - rbuf_addr];
}

static uint32_t rd32(uint32_t a)
{
    return (uint32_t)rd8(a) | ((uint32_t)rd8(a + 1) << 8) |
           ((uint32_t)rd8(a + 2) << 16) | ((uint32_t)rd8(a + 3) << 24);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* byte ofs of the PCM data bank, 0x80 (DAC centre) outside it */
static int pcm_byte(uint32_t ofs)
{
    static int cur;
    if (cur >= nblk || ofs - blk[cur].ofs >= blk[cur].size) {
        for (cur = 0; cur < nblk; cur++)
            if (ofs - blk[cur].ofs < blk[cur].size)
                break;
        if (cur >= nblk) {
            cur = 0;
            return 0x80;
        }
    }
    uint32_t a = blk[cur].addr + (ofs - blk[cur].ofs);
    if (a - pbuf_addr >= pbuf_len) {
        pbuf_addr = a & ~3u;
        pbuf_len = fill(pbuf_addr, pbuf, sizeof pbuf);
        if (a - pbuf_addr >= pbuf_len)
            return 0x80;                /* sample data not loaded yet */
    }
    return pbuf[a - pbuf_addr];
}

/*------------------------------------------------------------------------
 * output
 *----------------------------------------------------------------------*/
static void push(uint32_t cmd)
{
    SND_CMD = cmd;      /* space was checked by the caller (FIFO_RESERVE) */
}

static void ym_write(int port, int reg, int d)
{
    push(port ? SND_YM1(reg, d) : SND_YM0(reg, d));
    if (port == 0) {
        if (reg == 0x28) {                          /* key on/off */
            int ch = d & 7;
            if ((ch & 3) != 3) {
                int n = (ch & 4) ? (ch & 3) + 3 : ch;
                if (d & 0xF0) {
                    fm_key |= (uint8_t)(1u << n);
                    meter_hits |= 1u << n;
                } else {
                    fm_key &= (uint8_t)~(1u << n);
                }
            }
        } else if (reg == 0x2A) {
            int v = d - 0x80;
            if (v < 0) v = -v;
            if (v / 16 > dac_lvl) dac_lvl = (uint8_t)(v / 16);
        } else if (reg == 0x2B) {
            dac_on = (uint8_t)(d >> 7);
        }
    }
}

static void psg_write(int d)
{
    push(SND_PSG(d));
    if (d & 0x80)
        psg_latch = (uint8_t)((d >> 4) & 7);        /* 1cctdddd: channel, type */
    if (psg_latch & 1)                              /* volume (latch or data byte) */
        psg_att[psg_latch >> 1] = (uint8_t)(d & 15);
}

/*------------------------------------------------------------------------
 * DAC streams
 *----------------------------------------------------------------------*/
static void stream_emit(struct stream *s)
{
    if (!s->remain) {
        if (s->loop && s->len) {
            s->pos = s->start;
            s->remain = s->len;
        } else {
            s->active = 0;
            return;
        }
    }
    ym_write(s->port, s->reg, pcm_byte(s->base + s->pos));
    s->pos += s->step;
    s->remain--;
}

static void stream_start(struct stream *s, uint32_t start, uint32_t cmds, int loop)
{
    if (!s->valid || !s->freq || !s->step)
        return;
    s->pos = s->start = start;
    s->remain = s->len = cmds;
    s->loop = (uint8_t)loop;
    s->acc = 44100u;                    /* first write right away */
    s->active = 1;
}

/* Queues the next piece of the pending wait (stream writes in between). */
static void wait_step(void)
{
    uint32_t k = pending;
    for (int i = 0; i < MAX_STREAMS; i++) {
        struct stream *s = &st[i];
        if (!s->active) continue;
        if (s->acc >= 44100u) {
            s->acc -= 44100u;
            stream_emit(s);
        }
        if (s->active) {
            uint32_t need = s->acc >= 44100u ? 0u : (44100u - s->acc + s->freq - 1u) / s->freq;
            if (need < k) k = need;
        }
    }
    if (k == 0)
        return;                         /* another write is due at this instant */
    if (k > 65535u) k = 65535u;
    push(SND_WAIT(k));
    pushed += k;
    pending -= k;
    for (int i = 0; i < MAX_STREAMS; i++)
        if (st[i].active)
            st[i].acc += k * st[i].freq;
}

/*------------------------------------------------------------------------
 * one VGM command
 *----------------------------------------------------------------------*/
static void add_block(uint32_t addr, uint32_t size)
{
    if (nblk && addr <= blk[nblk - 1].addr)     /* seen before (loop) */
        return;
    if (nblk >= MAX_BLOCKS)
        return;
    blk[nblk].addr = addr;
    blk[nblk].size = size;
    blk[nblk].ofs = bank_size;
    bank_size += size;
    nblk++;
}

static void end_of_data(void)
{
    if (loop_pos && (fading || loops < VGM_MAX_LOOPS)) {
        pos = loop_pos;
        loops++;
        if (loops >= VGM_MAX_LOOPS && !fading) {
            fading = 1;
            fade_start = pushed;
        }
    } else {
        state = ST_END;
    }
}

static void step(void)
{
    int c = rd8(pos);
    if (c >= 0x70 && c <= 0x7F) {           /* short wait */
        pending += (uint32_t)(c & 15) + 1u;
        pos++;
        return;
    }
    if (c >= 0x80 && c <= 0x8F) {           /* YM2612 DAC from the bank + wait */
        ym_write(0, 0x2A, pcm_byte(pcm_pos++));
        pending += (uint32_t)(c & 15);
        pos++;
        return;
    }
    switch (c) {
    case 0x50: psg_write(rd8(pos + 1)); pos += 2; return;
    case 0x52: ym_write(0, rd8(pos + 1), rd8(pos + 2)); pos += 3; return;
    case 0x53: ym_write(1, rd8(pos + 1), rd8(pos + 2)); pos += 3; return;
    case 0x61: pending += (uint32_t)rd8(pos + 1) | ((uint32_t)rd8(pos + 2) << 8); pos += 3; return;
    case 0x62: pending += 735u; pos++; return;
    case 0x63: pending += 882u; pos++; return;
    case 0x66: end_of_data(); return;
    case 0x67: {                            /* 0x67 0x66 tt ssssssss data */
        int type = rd8(pos + 2);
        uint32_t size = rd32(pos + 3) & 0x7FFFFFFFu;
        if (type == 0x00)
            add_block(pos + 7, size);
        pos += 7u + size;
        return;
    }
    case 0xE0: pcm_pos = rd32(pos + 1); pos += 5; return;
    case 0x90: {                            /* setup: ss tt pp cc */
        int id = rd8(pos + 1);
        if (id < MAX_STREAMS) {
            struct stream *s = &st[id];
            s->valid = rd8(pos + 2) == 0x02;    /* YM2612 (first chip) only */
            s->port = (uint8_t)(rd8(pos + 3) & 1);
            s->reg = (uint8_t)rd8(pos + 4);
            s->active = 0;
        }
        pos += 5;
        return;
    }
    case 0x91: {                            /* data: ss dd ll bb */
        int id = rd8(pos + 1);
        if (id < MAX_STREAMS) {
            if (rd8(pos + 2) != 0x00) st[id].valid = 0;   /* bank other than YM2612 PCM */
            st[id].step = (uint8_t)rd8(pos + 3);
            st[id].base = (uint8_t)rd8(pos + 4);
        }
        pos += 5;
        return;
    }
    case 0x92: {                            /* frequency: ss ffffffff */
        int id = rd8(pos + 1);
        if (id < MAX_STREAMS) {
            uint32_t f = rd32(pos + 2);
            st[id].freq = f > 44100u ? 44100u : f;
            if (!f) st[id].active = 0;
        }
        pos += 6;
        return;
    }
    case 0x93: {                            /* start: ss aaaaaaaa mm llllllll */
        int id = rd8(pos + 1);
        if (id < MAX_STREAMS) {
            struct stream *s = &st[id];
            uint32_t a = rd32(pos + 2), l = rd32(pos + 7);
            int mode = rd8(pos + 6);
            uint32_t start = (a == 0xFFFFFFFFu) ? s->pos : a;
            uint32_t cmds;
            switch (mode & 0x0F) {
            case 1:  cmds = l; break;
            case 2:  cmds = (uint32_t)(((uint64_t)l * s->freq) / 1000u); break;
            case 3:  cmds = (bank_size > start && s->step) ? (bank_size - start) / s->step : 0u; break;
            default: cmds = s->remain; break;   /* 0: keep the length */
            }
            stream_start(s, start, cmds, (mode & 0x80) != 0);
        }
        pos += 11;
        return;
    }
    case 0x94: {                            /* stop: ss (0xFF = all) */
        int id = rd8(pos + 1);
        for (int i = 0; i < MAX_STREAMS; i++)
            if (id == 0xFF || id == i)
                st[i].active = 0;
        pos += 2;
        return;
    }
    case 0x95: {                            /* start block: ss bbbb ff */
        int id = rd8(pos + 1);
        uint32_t b = (uint32_t)rd8(pos + 2) | ((uint32_t)rd8(pos + 3) << 8);
        if (id < MAX_STREAMS && b < (uint32_t)nblk && st[id].step)
            stream_start(&st[id], blk[b].ofs, blk[b].size / st[id].step, rd8(pos + 4) & 1);
        pos += 5;
        return;
    }
    default:
        break;
    }
    /* other chips: skip by the operand size of the command range */
    if (c >= 0x30 && c <= 0x3F)      pos += 2;
    else if (c >= 0x40 && c <= 0x4E) pos += 3;
    else if (c == 0x4F)              pos += 2;  /* Game Gear stereo */
    else if (c >= 0x51 && c <= 0x5F) pos += 3;
    else if (c >= 0xA0 && c <= 0xBF) pos += 3;
    else if (c >= 0xC0 && c <= 0xDF) pos += 4;
    else if (c >= 0xE1 && c <= 0xFF) pos += 5;
    else                             pos += 1;  /* unknown single byte */
}

/*------------------------------------------------------------------------
 * PendSV: the player
 *----------------------------------------------------------------------*/
static void poll(void)
{
    while (state == ST_PLAY) {
        if ((int32_t)(pushed - SND_PLAYED) >= LEAD)
            break;
        if (SND_ST_LEVEL(SND_STATUS) > SND_FIFO_DEPTH - FIFO_RESERVE)
            break;
        if (pending) {
            wait_step();
            continue;
        }
        if (pos >= file_end) {              /* ran off the end without 0x66 */
            end_of_data();
            if (pos >= file_end) state = ST_END;
            continue;
        }
        /* the longest command (0x93) is 11 bytes; data blocks are skipped
         * without reading them */
        if (loaded < file_end && pos + 12u > loaded) {
            if (!stalled) {
                stalled = 1;
                stalls++;
            }
            break;
        }
        stalled = 0;
        step();
    }
}

void PendSV_Handler(void)
{
    poll();
}

void vgm_isr(void)
{
    static uint32_t div;
    if (state != ST_PLAY || paused)
        return;
    if ((int32_t)(pushed - SND_PLAYED) < LEAD)
        SCB_ICSR = SCB_ICSR_PENDSVSET;
    if (fading && (++div & 63u) == 0) {     /* every 8 ms */
        int32_t t = (int32_t)(SND_PLAYED - fade_start);
        uint32_t len = VGM_FADE_MS * 441u / 10u;
        uint32_t v;
        if (t <= 0)                v = 256u;
        else if ((uint32_t)t >= len) {
            v = 0u;
            state = ST_END;
        } else                     v = 256u - (uint32_t)t * 256u / len;
        SND_VOLUME = v;
    }
}

/*------------------------------------------------------------------------
 * GD3 tag (read from the card before the copy starts)
 *----------------------------------------------------------------------*/
static uint8_t  title_sjis[96];
static uint32_t title_n;
static char     title_asc[48];
static char     game_asc[48];
static int      u2s_ok;

int vgm_table_load(void)
{
    static FIL f;
    uint8_t tmp[64];
    u2s_ok = 0;
    if (f_open(&f, "/UNI2SJIS.TBL", FA_READ) != FR_OK)
        return -1;
    if (f_size(&f) != 131072u) {
        f_close(&f);
        return -2;
    }
    for (uint32_t a = 0; a < 131072u; ) {
        UINT br = 0;
        if (f_read(&f, tmp, sizeof tmp, &br) != FR_OK || br == 0) {
            f_close(&f);
            return -3;
        }
        hram_write_safe(U2S_HRAM_BASE + a, tmp, br);
        a += br;
    }
    f_close(&f);
    u2s_ok = 1;
    return 0;
}

static uint32_t u2s(uint32_t u)
{
    uint8_t b[2];
    if (u < 0x80u) return u;
    if (!u2s_ok) return 0;
    hram_read_safe(U2S_HRAM_BASE + 2u * u, b, 2);
    return ((uint32_t)b[0] << 8) | b[1];     /* big endian, 0 = none */
}

static struct { uint8_t buf[64]; UINT n, i; uint32_t left; } gr;

/* next UTF-16 code unit of the tag, -1 at its end */
static int gd3_unit(void)
{
    uint8_t c[2];
    for (int k = 0; k < 2; k++) {
        if (gr.i >= gr.n) {
            if (!gr.left) return -1;
            UINT want = gr.left > sizeof gr.buf ? sizeof gr.buf : (UINT)gr.left;
            if (f_read(&vf, gr.buf, want, &gr.n) != FR_OK || gr.n == 0) {
                gr.left = 0;
                return -1;
            }
            gr.left -= gr.n;
            gr.i = 0;
        }
        c[k] = gr.buf[gr.i++];
    }
    return c[0] | (c[1] << 8);
}

/* Reads one string. asc gets the printable ASCII part (others -> '?'),
 * sjis (may be 0) the Shift_JIS conversion. Returns the number of
 * non-ASCII characters. */
static int gd3_string(char *asc, int amax, uint8_t *sjis, uint32_t *sn, int smax)
{
    int na = 0, wide = 0;
    uint32_t ns = 0;
    for (;;) {
        int u = gd3_unit();
        if (u <= 0) break;
        if (u >= 0xD800 && u <= 0xDFFF) u = '?';        /* surrogates: not in Shift_JIS */
        if (u >= 0x80) wide++;
        if (asc && na < amax - 1)
            asc[na++] = (u >= 0x20 && u < 0x7F) ? (char)u : '?';
        if (sjis) {
            uint32_t s = u2s((uint32_t)u);
            if (!s) s = '?';
            if (s > 0xFFu) {
                if ((int)ns + 2 <= smax) { sjis[ns++] = (uint8_t)(s >> 8); sjis[ns++] = (uint8_t)s; }
            } else if ((int)ns < smax) {
                sjis[ns++] = (uint8_t)s;
            }
        }
    }
    if (asc) asc[na] = 0;
    if (sn) *sn = ns;
    return wide;
}

static void read_gd3(uint32_t ofs)
{
    uint8_t h[12];
    UINT br;
    title_n = 0;
    title_asc[0] = game_asc[0] = 0;
    if (!ofs || f_lseek(&vf, ofs) != FR_OK || f_read(&vf, h, 12, &br) != FR_OK || br != 12)
        return;
    if (h[0] != 'G' || h[1] != 'd' || h[2] != '3' || h[3] != ' ')
        return;
    gr.left = le32(h + 8);
    gr.n = gr.i = 0;

    uint8_t  jp[sizeof title_sjis];
    uint32_t jn = 0;
    gd3_string(title_asc, sizeof title_asc, title_sjis, &title_n, sizeof title_sjis);  /* track (en) */
    int wide = gd3_string(0, 0, jp, &jn, sizeof jp);                                    /* track (jp) */
    if (jn && u2s_ok && wide) {
        for (uint32_t i = 0; i < jn; i++) title_sjis[i] = jp[i];
        title_n = jn;
    }
    gd3_string(game_asc, sizeof game_asc, 0, 0, 0);                                    /* game (en) */
}

/*------------------------------------------------------------------------
 * open / load / control
 *----------------------------------------------------------------------*/
void vgm_close(void)
{
    state = ST_IDLE;                    /* PendSV and SysTick stop touching the player */
    __asm volatile ("dsb\n isb" ::: "memory");
    paused = 0;
    snd_hold();
    if (file_open) {
        f_close(&vf);
        file_open = 0;
    }
    fm_key = 0;
    dac_lvl = 0;
    for (int i = 0; i < 4; i++) psg_att[i] = 15;
}

int vgm_open(const char *path)
{
    uint8_t h[0x40];
    UINT br;

    vgm_close();
    title_n = 0;
    title_asc[0] = game_asc[0] = 0;
    if (f_open(&vf, path, FA_READ) != FR_OK)
        return VGM_ERR_OPEN;
    file_open = 1;
    if (f_read(&vf, h, sizeof h, &br) != FR_OK)
        return VGM_ERR_IO;
    if (br >= 2 && h[0] == 0x1F && h[1] == 0x8B)
        return VGM_ERR_GZIP;
    if (br < sizeof h || h[0] != 'V' || h[1] != 'g' || h[2] != 'm' || h[3] != ' ')
        return VGM_ERR_FORMAT;

    hdr_version = le32(h + 0x08);
    file_end  = le32(h + 0x04) + 4u;
    if (file_end > (uint32_t)f_size(&vf) || file_end < 0x40u)
        file_end = (uint32_t)f_size(&vf);
    if (file_end > VGM_HRAM_MAX)
        return VGM_ERR_SIZE;
    clk_psg   = le32(h + 0x0C) & 0x3FFFFFFFu;
    uint32_t gd3 = le32(h + 0x14);
    total_smp = le32(h + 0x18);
    uint32_t lp = le32(h + 0x1C);
    loop_smp  = le32(h + 0x20);
    loop_pos  = lp ? lp + 0x1Cu : 0u;
    if (loop_pos >= file_end) loop_pos = 0;
    clk_ym = 0;
    data_pos = 0x40u;
    if (hdr_version >= 0x110u)
        clk_ym = le32(h + 0x2C) & 0x3FFFFFFFu;
    else
        clk_ym = le32(h + 0x10);        /* 1.00: YM2413 clock was used for all FM chips */
    if (hdr_version >= 0x150u && le32(h + 0x34))
        data_pos = le32(h + 0x34) + 0x34u;
    /* chips this player does not have: YM2413 (1.10+), YM2151, and any
     * clock in the extended header of 1.51+ */
    other_chips = (hdr_version >= 0x110u && le32(h + 0x10)) || le32(h + 0x30) != 0;
    if (hdr_version >= 0x151u) {
        if (le32(h + 0x38)) other_chips = 1;        /* SegaPCM */
        if (data_pos > 0x40u) {                     /* 0x40.. RF5C68, YM2203, ... */
            uint8_t x[0xC0];
            uint32_t n = data_pos - 0x40u;
            if (n > sizeof x) n = sizeof x;
            if (f_read(&vf, x, n, &br) == FR_OK)
                for (uint32_t o = 0x40u; o + 4u <= 0x40u + br; o += 4u) {
                    /* fields that are not clocks: AY type/flags, volume/loop
                     * modifiers, OKIM6258 flags, extra header offset, ES5503 flags */
                    if (o == 0x78u || o == 0x7Cu || o == 0x94u || o == 0xBCu || o == 0xD4u)
                        continue;
                    if (le32(x + (o - 0x40u))) { other_chips = 1; break; }
                }
        }
    }
    if (!clk_ym && !clk_psg)
        return VGM_ERR_NOCHIP;
    if (gd3) read_gd3(gd3 + 0x14u);

    if (f_lseek(&vf, 0) != FR_OK)
        return VGM_ERR_IO;
    loaded = 0;
    load_err = 0;
    rbuf_len = pbuf_len = 0;
    /* copy the start of the file so the song can begin */
    for (int i = 0; i < 8 && vgm_load_more() > 0; i++)
        ;
    return load_err ? VGM_ERR_IO : VGM_OK;
}

int vgm_load_more(void)
{
    static uint8_t tmp[LOAD_CHUNK];
    if (!file_open || load_err)
        return load_err;
    uint32_t n = 0;
    while (loaded < file_end && n < LOAD_STEP) {
        UINT want = file_end - loaded > LOAD_CHUNK ? LOAD_CHUNK : (UINT)(file_end - loaded);
        UINT br = 0;
        if (f_read(&vf, tmp, want, &br) != FR_OK || br == 0) {
            load_err = -1;
            return -1;
        }
        hram_write_safe(loaded, tmp, br);
        irq_off();
        loaded += br;                       /* the player may read it now */
        irq_on();
        n += br;
    }
    return loaded < file_end;
}

uint32_t vgm_loaded_pct(void)
{
    return file_end ? (uint32_t)((uint64_t)loaded * 100u / file_end) : 0u;
}

void vgm_start(void)
{
    if (!file_open)
        return;
    state = ST_IDLE;
    snd_hold();
    pos = data_pos;
    pending = pushed = 0;
    loops = fading = 0;
    stalls = 0;
    stalled = 0;
    nblk = 0;
    bank_size = pcm_pos = 0;
    for (int i = 0; i < MAX_STREAMS; i++) st[i].active = st[i].valid = 0;
    fm_key = 0;
    meter_hits = 0;
    dac_lvl = dac_on = 0;
    psg_latch = 0;
    for (int i = 0; i < 4; i++) psg_att[i] = 15;
    paused = 0;
    snd_ctrl(SND_CTRL_RESET | SND_CTRL_PAUSE | SND_CTRL_MUTE, 0);   /* chips run, PLAYED = 0 */
    __asm volatile ("dsb" ::: "memory");
    state = ST_PLAY;
    SCB_ICSR = SCB_ICSR_PENDSVSET;
}

void vgm_pause(int on)
{
    if (state == ST_IDLE)
        return;
    paused = on;
    snd_ctrl(SND_CTRL_PAUSE | SND_CTRL_MUTE, on ? (SND_CTRL_PAUSE | SND_CTRL_MUTE) : 0);
}

int vgm_ended(void)
{
    return state == ST_END && (fading ? 1 : (SND_STATUS & SND_ST_DONE) != 0);
}

uint32_t vgm_position_ms(void)
{
    if (state == ST_IDLE) return 0;
    return (uint32_t)((uint64_t)SND_PLAYED * 10u / 441u);
}

uint32_t vgm_length_ms(void)
{
    uint64_t s = total_smp;
    if (loop_pos && loop_smp)
        s += (uint64_t)loop_smp * (VGM_MAX_LOOPS - 1) + VGM_FADE_MS * 441u / 10u;
    return (uint32_t)(s * 10u / 441u);
}

int vgm_loop_count(void)       { return loops > VGM_MAX_LOOPS ? VGM_MAX_LOOPS : loops; }
int vgm_has_loop(void)         { return loop_pos != 0; }
uint32_t vgm_stalls(void)      { return stalls; }
uint32_t vgm_version(void)     { return hdr_version; }
uint32_t vgm_ym2612_clock(void){ return clk_ym; }
uint32_t vgm_sn76489_clock(void){ return clk_psg; }
int vgm_other_chips(void)      { return other_chips; }
uint32_t vgm_title_len(void)   { return title_n; }
int vgm_title_byte(uint32_t k) { return k < title_n ? title_sjis[k] : 0; }
const char *vgm_title_ascii(void) { return title_asc; }
const char *vgm_game_ascii(void)  { return game_asc; }

void vgm_meter(uint8_t *lvl, uint32_t *keys, uint32_t *hits)
{
    irq_off();
    uint32_t h = meter_hits;
    meter_hits = 0;
    uint8_t d = dac_lvl;
    dac_lvl = 0;
    irq_on();
    *keys = fm_key;
    *hits = h;
    for (int i = 0; i < 6; i++) lvl[i] = 8;
    lvl[6] = dac_on ? (uint8_t)(d > 8 ? 8 : d) : 0;
    for (int i = 0; i < 4; i++) {
        int a = psg_att[i];
        lvl[7 + i] = (uint8_t)(a >= 15 ? 0 : (16 - a) / 2);
    }
}

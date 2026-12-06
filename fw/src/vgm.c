/* VGM player, see vgm.h. */
#include <string.h>
#include "vgm.h"
#include "fm.h"
#include "snd.h"
#include "hw.h"
#include "hram.h"
#include "ff.h"
#include "inflate.h"

#define LOAD_CHUNK      128u        /* bytes per f_read when copying to the HyperRAM */
#define LOAD_STEP       2048u       /* bytes copied per vgm_load_more() call */
#define BLK_YM          16          /* YM2612 PCM data blocks (type 0x00) */
#define BLK_OKI         96          /* OKIM6258 ADPCM data blocks (type 0x04), one per sample */
#define MAX_STREAMS     4           /* DAC streams (ids 0..3) */

/* time units: one VGM sample = 15625 units, one output sample = 44100 units */
#define U_VGM           15625
#define U_OUT           44100
#define U_SEC           689062500u  /* 44100 * 15625 */
#define DAC_GAIN        64          /* YM2612 DAC: (d - 128) * 64, full scale = one FM channel */
#define OKI_GAIN        16          /* OKIM6258: 12-bit signal * 16 = 16-bit full scale (4 was too quiet on HW) */
#define OKI_FIFO        8           /* ADPCM bytes written but not yet decoded */
#define SPCM_GAIN       64          /* SegaPCM: one channel at full volume = 4032 x gain/16 (16 was too quiet on HW) */
#define SPCM_ROMBLK     12          /* SegaPCM ROM data blocks */
#define SPCM_DIV        1           /* SegaPCM computed every SPCM_DIV output samples: 1 = 15.6 kHz, 2 = 7.8 kHz (less CPU) */
#define SPCM_LINE       20          /* SegaPCM ROM cache bytes per channel (HyperRAM: ~1 us per word) */
#define FADE_STEPS      96          /* 72 dB */
#define FADE_SAMPLES    (VGM_FADE_MS * PCM_RATE / 1000u)
#define CMDS_PER_SAMPLE 2000        /* runaway guard (a loop without waits) */

/* hot code runs from the SRAM: code fetch from the on-chip flash is ~3x slower
 * (measured: 10 cycles for a 2-instruction loop); keil/gw1nsr4c.sct places
 * .ramfunc in RW_IRAM1 */
#define RAMFUNC __attribute__((section(".ramfunc"), noinline))

static inline void irq_off(void) { __asm volatile ("cpsid i" ::: "memory"); }
static inline void irq_on(void)  { __asm volatile ("cpsie i" ::: "memory"); }

/*------------------------------------------------------------------------
 * song state
 *----------------------------------------------------------------------*/
enum { ST_IDLE, ST_PLAY, ST_END };

static FIL      vf;
static int      file_open;
static uint32_t file_end;           /* bytes of VGM data (EOF offset) */
static volatile uint32_t loaded;    /* bytes copied to the HyperRAM so far */
static int      load_err;

static uint32_t hdr_version, clk_ym2612, clk_ym2151, clk_psg, clk_oki, clk_spcm, spcm_intf;
static uint32_t clk_ym2608;         /* PC-8801 / PC-9801 OPNA: FM part only */
static uint32_t clk_ym2203;         /* PC-8801 OPN: FM part only */
static uint32_t total_smp, loop_smp, loop_pos, data_pos;
static int      other_chips;        /* header offset of the first chip not (fully) played, 0 = none */
static int      gz;                 /* .vgz: unpacked by inflate.c while loading */
static uint32_t gd3_ofs;            /* .vgz: GD3 tag read when the song is unpacked */
static uint8_t  ibuf[LOAD_CHUNK];   /* card reads */
static UINT     in_n, in_i;
static uint8_t  oki_flags;          /* header 0x94: [1:0] clock divider */

static volatile int state;
static uint32_t pos;                /* read position in the file */
static int32_t  wait_u;             /* time to the next command */
static int32_t  s_pos;              /* position within the output sample */
static volatile uint32_t rendered;  /* output samples since the start */
static volatile int loops;
static int      fading;
static uint32_t fade_start;         /* 'rendered' when the fade began */
static int      fade_att;
static volatile uint32_t stalls;     /* waits for the card while the song plays */
static volatile uint32_t start_waits;
static uint8_t  end_marked;         /* render() saw the end of the song */   /* before the first sample (PCM data blocks) */
static int      stalled;
static volatile uint8_t pcm_peak;   /* meter: DAC / ADPCM level 0..8 */

/* A PCM source changes its value at s_pos inside the output sample; the
 * integral gives the mean value over the sample (box filter). Values are
 * kept unscaled (DAC +-128, ADPCM +-2048) so the integral fits in 32 bits;
 * the gain is applied to the mean. */
struct pcm_src { int32_t val, acc; };
static struct pcm_src dac, adp;     /* YM2612 DAC, OKIM6258 */

static void src_set(struct pcm_src *p, int32_t v)
{
    p->acc += p->val * s_pos;
    p->val = v;
    p->acc -= v * s_pos;
}

static int32_t src_mean(struct pcm_src *p)
{
    p->acc += p->val * U_OUT;
    int32_t m = p->acc / U_OUT;
    p->acc = 0;
    return m;
}

/* PCM data banks: blocks as they appear in the file */
struct blk { uint32_t addr, ofs; };

/* The YM2612 / OKIM6258 block tables and the SegaPCM state share the RAM: a
 * song uses one or the other (SegaPCM wins if the header names both). */
static union {
    struct { struct blk ym[BLK_YM], oki[BLK_OKI]; } b;
    struct {
        uint8_t  ram[256];          /* channel registers (chip RAM 0x000-0x0FF) */
        uint32_t addr[16];          /* channel address, 16.8 bits */
        struct { uint32_t a; uint8_t n, b[SPCM_LINE]; } c[16];  /* ROM read cache per channel */
        struct { uint32_t start, len, addr; } rom[SPCM_ROMBLK];
    } sp;
} cm;
#define blk_ym cm.b.ym
#define blk_oki cm.b.oki
#define sp cm.sp
static uint8_t  sp_nrom, sp_shift, sp_bmask;
static uint32_t sp_rmask;           /* ROM size - 1 (power of two) */
static int32_t  sp_l, sp_r;         /* last SegaPCM output */
static int32_t  sp_pl, sp_pr;       /* previous SegaPCM output (interpolation) */
static uint8_t  sp_phase;
static struct bank {
    struct blk *b;
    int      n, max, cur;
    uint32_t size;
} bank[2] = { { blk_ym, 0, BLK_YM, 0, 0 }, { blk_oki, 0, BLK_OKI, 0, 0 } };
enum { BANK_YM, BANK_OKI };
static uint32_t pcm_pos;            /* 0x8n / 0xE0 pointer into the YM2612 bank */

static uint32_t blk_size(const struct bank *k, int i)
{
    return (i + 1 < k->n ? k->b[i + 1].ofs : k->size) - k->b[i].ofs;
}

enum { CHIP_YM2612, CHIP_OKI };
static struct stream {
    uint8_t  active, valid, chip, bank, port, reg, step, base, loop;
    uint32_t freq, period, pos, remain, start, len;
    int32_t  left;                  /* units to the next write */
} st[MAX_STREAMS];

/* OKIM6258 (X68000 ADPCM) */
static struct {
    uint8_t  playing, shift, data, pan, n, rd;
    uint8_t  fifo[OKI_FIFO];
    uint8_t  clkb[4];
    int16_t  signal;
    int8_t   step;
    uint16_t div;
    uint32_t clock, period;
    int32_t  left;                  /* units to the next ADPCM sample */
} oki;

/*------------------------------------------------------------------------
 * reading the song from the HyperRAM (PendSV only). A cache only counts
 * bytes that were already copied when it was filled, so it never keeps stale
 * HyperRAM contents of a part that is loaded later.
 *----------------------------------------------------------------------*/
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

/* byte ofs of a PCM data bank; 'none' outside it or when not loaded yet */
static int pcm_byte(int bk, uint32_t ofs, int none)
{
    struct bank *k = &bank[bk];
    int c = k->cur;
    if (c >= k->n || ofs - k->b[c].ofs >= blk_size(k, c)) {
        for (c = 0; c < k->n; c++)
            if (ofs - k->b[c].ofs < blk_size(k, c))
                break;
        if (c >= k->n)
            return none;
        k->cur = c;
    }
    uint32_t a = k->b[c].addr + (ofs - k->b[c].ofs);
    if (a - pbuf_addr >= pbuf_len) {
        pbuf_addr = a & ~3u;
        pbuf_len = fill(pbuf_addr, pbuf, sizeof pbuf);
        if (a - pbuf_addr >= pbuf_len)
            return none;
    }
    return pbuf[a - pbuf_addr];
}

/*------------------------------------------------------------------------
 * YM2612 DAC
 *----------------------------------------------------------------------*/
static void peak(int v)
{
    if (v < 0) v = -v;
    v >>= 4;
    if (v > 8) v = 8;
    if (v > pcm_peak) pcm_peak = (uint8_t)v;
}

static void set_dac(int d)
{
    src_set(&dac, d - 128);
    peak(d - 128);
}

static void ym2612(int port, int reg, int d)
{
    if (port == 0 && reg == 0x2A)
        set_dac(d);
    else
        fm_ym2612(port, reg, d);
}

/*------------------------------------------------------------------------
 * OKIM6258: Dialogic ADPCM, 4-bit nibbles (low first) to a 12-bit signal,
 * one nibble per clock/divider. Written bytes go through a small FIFO so a
 * byte is never decoded twice or skipped when the song's write rate and the
 * chip's sample rate differ a little (the ADPCM signal would drift); when it
 * runs empty the chip holds its output.
 *----------------------------------------------------------------------*/
static const uint16_t oki_steps[49] = {
    16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552,
};
static const int8_t oki_shift[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

static void oki_nibble(int nib)
{
    int sv = oki_steps[oki.step];
    int d = sv / 8;
    if (nib & 4) d += sv;
    if (nib & 2) d += sv / 2;
    if (nib & 1) d += sv / 4;
    int s = oki.signal + ((nib & 8) ? -d : d);
    if (s > 2047) s = 2047; else if (s < -2048) s = -2048;
    oki.signal = (int16_t)s;
    int t = oki.step + oki_shift[nib & 7];
    oki.step = (int8_t)(t < 0 ? 0 : t > 48 ? 48 : t);
}

static void oki_timing(void)
{
    oki.period = oki.clock ? (uint32_t)(((uint64_t)U_SEC * oki.div) / oki.clock) : 0u;
    if (oki.period < 1000u) oki.period = 0;     /* nonsense clock: no output */
}

static void oki_reset(void)
{
    static const uint16_t divs[4] = { 1024, 768, 512, 512 };
    oki.playing = oki.shift = oki.n = oki.rd = 0;
    oki.pan = 0;
    oki.signal = 0;
    oki.step = 0;
    oki.clock = clk_oki;
    for (int i = 0; i < 4; i++) oki.clkb[i] = (uint8_t)(clk_oki >> (8 * i));
    oki.div = divs[oki_flags & 3];
    oki_timing();
    oki.left = 0;
}

/* one ADPCM sample period */
static __attribute__((noinline)) void oki_tick(void)     /* flash */
{
    if (oki.shift == 0) {
        if (!oki.n)
            return;                     /* no data: hold */
        oki.data = oki.fifo[oki.rd];
        oki.rd = (uint8_t)((oki.rd + 1) % OKI_FIFO);
        oki.n--;
    }
    oki_nibble((oki.data >> oki.shift) & 15);
    oki.shift ^= 4;
    src_set(&adp, oki.signal);
    peak(oki.signal >> 4);
}

static void oki_write(int reg, int d)
{
    static const uint16_t divs[4] = { 1024, 768, 512, 512 };
    switch (reg) {
    case 0x00:                          /* command: [0] stop [1] play [2] record */
        if (d & 1) {
            oki.playing = 0;
            oki.n = 0;
            src_set(&adp, 0);
        } else if (d & 2) {
            if (!oki.playing) {
                oki.playing = 1;
                oki.signal = -2;
                oki.step = 0;
                oki.shift = 0;
                oki.left = (int32_t)oki.period;
            }
        } else {
            oki.playing = 0;
            src_set(&adp, 0);
        }
        break;
    case 0x01:                          /* data */
        if (oki.n >= OKI_FIFO) {        /* full: decode the oldest byte at once */
            int b = oki.fifo[oki.rd];
            oki.rd = (uint8_t)((oki.rd + 1) % OKI_FIFO);
            oki.n--;
            if (oki.playing) {
                oki_nibble(b & 15);
                oki_nibble(b >> 4);
            }
        }
        oki.fifo[(oki.rd + oki.n) % OKI_FIFO] = (uint8_t)d;
        oki.n++;
        break;
    case 0x02:                          /* pan: [0] right off, [1] left off */
        oki.pan = (uint8_t)d;
        break;
    case 0x08: case 0x09: case 0x0A: case 0x0B:     /* master clock, LSB first */
        oki.clkb[reg & 3] = (uint8_t)d;
        if (reg == 0x0B) {
            oki.clock = le32(oki.clkb);
            oki_timing();
        }
        break;
    case 0x0C:                          /* divider */
        oki.div = divs[d & 3];
        oki_timing();
        break;
    default:
        break;
    }
}

/*------------------------------------------------------------------------
 * SegaPCM (Sega System 16 / X / Y, OutRun ...): 16 channels of 8-bit PCM
 * from a sample ROM at clock / 128 (31.25 kHz at 4 MHz). The ROM is in the
 * song's data blocks (type 0x80) in the HyperRAM. The chip rate is taken as
 * 2 x 15.625 kHz; to fit the 36 MHz M3 it is thinned out (see spcm_render).
 * Registers per channel ch (r = ram + 8 * ch): r[2]/r[3] volume L/R,
 * r[4..5] loop address, r[6] end page, r[7] step, r[0x84..0x85] address,
 * r[0x86] bit 0 = off, bit 1 = no loop, upper bits = bank.
 *----------------------------------------------------------------------*/
static void spcm_reset(void)
{
    for (int i = 0; i < 256; i++) sp.ram[i] = 0xFF;     /* all channels off */
    for (int i = 0; i < 16; i++) { sp.addr[i] = 0xFFFF00u; sp.c[i].n = 0; }
    sp_nrom = 0;
    sp_rmask = 0;
    sp_shift = (uint8_t)(spcm_intf & 0xFF);
    sp_bmask = (uint8_t)(spcm_intf >> 16);
    if (!sp_bmask) sp_bmask = 0x70;
    sp_l = sp_r = 0;
}

static void spcm_rom(uint32_t addr, uint32_t size)  /* data block type 0x80 */
{
    if (size < 8 || sp_nrom >= SPCM_ROMBLK)
        return;
    uint32_t total = rd32(addr), start = rd32(addr + 4);
    if (sp_nrom && addr <= sp.rom[sp_nrom - 1].addr)  /* seen before (loop) */
        return;
    uint32_t m = 1;
    while (m < total) m <<= 1;
    if (m - 1 > sp_rmask) sp_rmask = m - 1;
    sp.rom[sp_nrom].start = start;
    sp.rom[sp_nrom].len = size - 8;
    sp.rom[sp_nrom].addr = addr + 8;
    sp_nrom++;
}

/* cache miss: SPCM_LINE bytes from the HyperRAM, word aligned where possible */
static __attribute__((noinline)) int spcm_fill(int ch, uint32_t ra)   /* flash */
{
    for (int i = 0; i < sp_nrom; i++) {
        uint32_t o = ra - sp.rom[i].start;
        if (o < sp.rom[i].len) {
            uint32_t fa = sp.rom[i].addr + o;
            uint32_t al = fa & 3u;
            if (o < al) al = 0;                 /* do not reach before the block */
            uint32_t n = sp.rom[i].len - o + al;
            if (n > SPCM_LINE) n = SPCM_LINE;
            sp.c[ch].a = ra - al;
            sp.c[ch].n = (uint8_t)fill(fa - al, sp.c[ch].b, n);
            return sp.c[ch].n > al ? sp.c[ch].b[al] : 0x80;   /* 0x80: not loaded yet */
        }
    }
    return 0x80;
}

/* SegaPCM is computed every SPCM_DIV output samples: one ROM byte is read
 * per channel, then the address advances by 2 * SPCM_DIV chip samples (the
 * chip runs at twice the output rate). The end page is checked once per call;
 * the overshoot into it (under 4 bytes) is dropped at the loop jump. */
static RAMFUNC void spcm_render(void)
{
    int32_t sl = 0, sr = 0;
    uint8_t *rg = sp.ram;
    for (int ch = 0; ch < 16; ch++, rg += 8) {
        uint32_t ctl = rg[0x86];
        if (ctl & 1)
            continue;
        uint32_t addr = sp.addr[ch];
        if ((addr >> 16) == ((rg[6] + 1u) & 0xFFu)) {      /* end page reached */
            if (ctl & 2) {                                  /* no loop: off */
                rg[0x86] = (uint8_t)(ctl | 1);
                sp.addr[ch] = addr & ~0xFFu;
                continue;
            }
            addr = ((uint32_t)rg[5] << 16) | ((uint32_t)rg[4] << 8);
        }
        int vl = rg[2] & 0x7F, vr = rg[3] & 0x7F;
        if (vl | vr) {
            uint32_t ra = (((ctl & sp_bmask) << sp_shift) + (addr >> 8)) & sp_rmask;
            uint32_t o = ra - sp.c[ch].a;
            int v = (o < sp.c[ch].n) ? sp.c[ch].b[o] : spcm_fill(ch, ra);
            v -= 0x80;
            sl += v * vl;
            sr += v * vr;
        }
        sp.addr[ch] = (addr + rg[7] * (2u * SPCM_DIV)) & 0xFFFFFFu;
    }
    sp_l = sl * SPCM_GAIN >> 6;         /* >>2, x gain/16 */
    sp_r = sr * SPCM_GAIN >> 6;
    peak((sp_l > sp_r ? sp_l : sp_r) >> 5);
}

/* register write (VGM 0xC0); the address registers go to sp.addr */
static void spcm_write(uint32_t a, int d)
{
    if ((a & 0x7FFu) >= 0x100u)
        return;
    a &= 0xFFu;
    sp.ram[a] = (uint8_t)d;
    if (a & 0x80u) {
        uint32_t ch = (a >> 3) & 15u, r = a & 7u;
        if (r == 4) sp.addr[ch] = (sp.addr[ch] & 0xFF00FFu) | ((uint32_t)d << 8);
        else if (r == 5) sp.addr[ch] = (sp.addr[ch] & 0x00FFFFu) | ((uint32_t)d << 16);
        else if (r == 6 && (d & 1)) sp.addr[ch] &= ~0xFFu;
    }
}

/*------------------------------------------------------------------------
 * YM2608 ADPCM-B (DELTA-T): 4-bit Yamaha ADPCM from the sample memory, high
 * nibble first, at delta-N / 65536 x clock / 144. The memory image is in the
 * song's data blocks (type 0x81, same layout as the SegaPCM ROM blocks), so
 * it uses the SegaPCM ROM table and channel 0 read cache (a YM2608 song has
 * no SegaPCM). The output goes to the OKIM6258 path (adp, gain, pan, fade);
 * new nibbles are decoded once per output sample (finish -> adb_tick).
 *----------------------------------------------------------------------*/
static struct {
    uint8_t  on, r[16];                /* registers 0x00-0x0F */
    int16_t  acc;
    uint16_t delta;
    uint32_t nib, rep, end, inc, ph;   /* nibble address, start nibble, last byte, Q16 nibbles per output sample */
} adb;
static int32_t fast_d, fast_a;      /* DAC / ADPCM output of the last full render() */

static __attribute__((noinline)) void adb_tick(void)    /* flash */
{
    static const uint8_t adb_step[8] = { 57, 57, 57, 57, 77, 102, 128, 153 };
    while (adb.ph >= 0x10000u) {
        adb.ph -= 0x10000u;
        uint32_t ba = adb.nib >> 1;
        if (ba > adb.end) {
            if (!(adb.r[0] & 0x10)) {    /* end, no repeat */
                adb.on = 0;
                adb.acc = 0;
                break;
            }
            adb.nib = adb.rep;
            adb.acc = 0;
            adb.delta = 127;
            ba = adb.nib >> 1;
        }
        uint32_t o = ba - sp.c[0].a;
        int b = o < sp.c[0].n ? sp.c[0].b[o] : spcm_fill(0, ba);
        int n = (adb.nib & 1) ? (b & 15) : (b >> 4);
        adb.nib++;
        int x = (adb.delta * ((n & 7) * 2 + 1)) >> 3;
        int a = adb.acc + ((n & 8) ? -x : x);
        adb.acc = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
        int dl = (adb.delta * adb_step[n & 7]) >> 6;
        adb.delta = (uint16_t)(dl < 127 ? 127 : dl > 24576 ? 24576 : dl);
    }
    int v = (adb.acc * adb.r[11]) >> 12;    /* +-2048 like the OKIM6258 */
    src_set(&adp, v);
    fast_a = v * OKI_GAIN;
    peak(v >> 2);                       /* meter x4: YM2608 ADPCM showed only 1-2 dots */
}

static void adb_write(int reg, int d)
{
    uint8_t *r = adb.r;
    r[reg] = (uint8_t)d;
    if (reg == 0x00) {                  /* [7] start [5] memory [4] repeat [0] reset */
        adb.on = 0;
        src_set(&adp, 0);
        fast_a = 0;
        if ((d & 0xA1) == 0xA0) {
            int sh = (r[1] & 3) ? 5 : 2;    /* ROM or x8 RAM: 32-byte units, x1 RAM: 4 */
            adb.nib = adb.rep = (uint32_t)(r[2] | (r[3] << 8)) << (sh + 1);
            adb.end = (((uint32_t)(r[4] | (r[5] << 8)) + 1u) << sh) - 1u;
            adb.acc = 0;
            adb.delta = 127;
            adb.ph = 0;
            adb.on = 1;
        }
    } else if (reg == 0x01) {           /* [7] L [6] R [1] x8 RAM [0] ROM */
        oki.pan = (uint8_t)(((d & 0x80) ? 0 : 2) | ((d & 0x40) ? 0 : 1));
    } else if (reg == 0x09 || reg == 0x0A) {    /* delta-N */
        adb.inc = (uint32_t)(r[9] | (r[10] << 8)) * (clk_ym2608 / 144u) / PCM_RATE;
    }
}

/*------------------------------------------------------------------------
 * DAC streams
 *----------------------------------------------------------------------*/
static __attribute__((noinline)) void stream_emit(struct stream *s)    /* flash */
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
    if (s->chip == CHIP_OKI) {
        int b = pcm_byte(BANK_OKI, s->base + s->pos, 0x88);   /* 0x88: no change */
        oki_write(s->reg, b);
    } else {
        ym2612(s->port, s->reg, pcm_byte(BANK_YM, s->base + s->pos, 0x80));
    }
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
    s->left = 0;                        /* first write right away */
    s->active = 1;
}

/*------------------------------------------------------------------------
 * one VGM command
 *----------------------------------------------------------------------*/
static void add_block(int bk, uint32_t addr, uint32_t size)
{
    struct bank *k = &bank[bk];
    if (k->n && addr <= k->b[k->n - 1].addr)    /* seen before (loop) */
        return;
    if (k->n >= k->max || !size)
        return;
    k->b[k->n].addr = addr;
    k->b[k->n].ofs = k->size;
    k->size += size;
    k->n++;
}

static void end_of_data(void)
{
    if (loop_pos && (fading || loops < VGM_MAX_LOOPS)) {
        pos = loop_pos;
        loops++;
        if (loops >= VGM_MAX_LOOPS && !fading) {
            fading = 1;
            fade_start = rendered;
        }
    } else {
        state = ST_END;
    }
}

static void wait(uint32_t n)
{
    wait_u += (int32_t)(n * U_VGM);
}

static void step(void)
{
    int c = rd8(pos);
    if (c >= 0x70 && c <= 0x7F) {           /* short wait */
        wait((uint32_t)(c & 15) + 1u);
        pos++;
        return;
    }
    if (c >= 0x80 && c <= 0x8F) {           /* YM2612 DAC from the bank + wait */
        set_dac(pcm_byte(BANK_YM, pcm_pos++, 0x80));
        wait((uint32_t)(c & 15));
        pos++;
        return;
    }
    switch (c) {
    case 0x50: fm_psg(rd8(pos + 1)); pos += 2; return;
    case 0x52: ym2612(0, rd8(pos + 1), rd8(pos + 2)); pos += 3; return;
    case 0x53: ym2612(1, rd8(pos + 1), rd8(pos + 2)); pos += 3; return;
    case 0x54: fm_ym2151(rd8(pos + 1), rd8(pos + 2)); pos += 3; return;
    /* YM2608: the FM registers are those of the YM2612 (same pitch formula,
     * clock / 144); SSG (0x00-0x0F), rhythm (0x10-0x1F) and ADPCM (port 1
     * 0x00-0x10) are ignored by fm_ym2612() */
    case 0x55: fm_ym2612(0, rd8(pos + 1), rd8(pos + 2)); pos += 3; return;   /* YM2203: ch 1-3 */
    case 0x56: fm_ym2612(0, rd8(pos + 1), rd8(pos + 2)); pos += 3; return;
    case 0x57: {
        int r = rd8(pos + 1), d = rd8(pos + 2);
        if (r < 0x10) adb_write(r, d); else fm_ym2612(1, r, d);
        pos += 3;
        return;
    }
    case 0xB7: oki_write(rd8(pos + 1) & 0x7F, rd8(pos + 2)); pos += 3; return;
    case 0x61: wait((uint32_t)rd8(pos + 1) | ((uint32_t)rd8(pos + 2) << 8)); pos += 3; return;
    case 0x62: wait(735u); pos++; return;
    case 0x63: wait(882u); pos++; return;
    case 0x66: end_of_data(); return;
    case 0x67: {                            /* 0x67 0x66 tt ssssssss data */
        int type = rd8(pos + 2);
        uint32_t size = rd32(pos + 3) & 0x7FFFFFFFu;
        if (type == 0x00)
            add_block(BANK_YM, pos + 7, size);
        else if (type == 0x04)
            add_block(BANK_OKI, pos + 7, size);
        else if ((type == 0x80 && clk_spcm) || (type == 0x81 && clk_ym2608 && !clk_spcm))
            spcm_rom(pos + 7, size);        /* SegaPCM ROM / YM2608 ADPCM memory */
        pos += 7u + size;
        return;
    }
    case 0xE0: pcm_pos = rd32(pos + 1); pos += 5; return;
    case 0xC0: {                            /* SegaPCM memory write: aaaa dd */
        uint32_t a = (uint32_t)rd8(pos + 1) | ((uint32_t)rd8(pos + 2) << 8);
        if (clk_spcm)
            spcm_write(a, rd8(pos + 3));
        pos += 4;
        return;
    }
    case 0x90: {                            /* setup: ss tt pp cc */
        int id = rd8(pos + 1);
        if (id < MAX_STREAMS) {
            struct stream *s = &st[id];
            int chip = rd8(pos + 2);        /* first chip of a type only */
            s->valid = chip == 0x02 || chip == 0x17;
            s->chip = chip == 0x17 ? CHIP_OKI : CHIP_YM2612;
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
            int b = rd8(pos + 2);
            if (b == 0x00) st[id].bank = BANK_YM;
            else if (b == 0x04) st[id].bank = BANK_OKI;
            else st[id].valid = 0;
            if (st[id].bank != (st[id].chip == CHIP_OKI ? BANK_OKI : BANK_YM))
                st[id].valid = 0;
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
            if (f > 44100u) f = 44100u;
            st[id].freq = f;
            st[id].period = f ? U_SEC / f : 0u;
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
            uint32_t bs = bank[s->bank].size;
            uint32_t cmds;
            switch (mode & 0x0F) {
            case 1:  cmds = l; break;
            case 2:  cmds = (uint32_t)(((uint64_t)l * s->freq) / 1000u); break;
            case 3:  cmds = (bs > start && s->step) ? (bs - start) / s->step : 0u; break;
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
        if (id < MAX_STREAMS && st[id].step) {
            const struct bank *k = &bank[st[id].bank];
            if (b < (uint32_t)k->n)
                stream_start(&st[id], k->b[b].ofs, blk_size(k, (int)b) / st[id].step,
                             rd8(pos + 4) & 1);
        }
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
 * renderer (PendSV, called by snd.c for every output sample)
 *----------------------------------------------------------------------*/
static int32_t g_dac_l, g_dac_r, g_adp_l, g_adp_r;  /* pan and fade gains, 256 = 1.0 */

static int32_t g_all;                               /* fade only (SegaPCM) */

static void out(int32_t *l, int32_t *r, int32_t d, int32_t a)
{
    *l = (g_dac_l * d + g_adp_l * a + g_all * sp_l) >> 8;
    *r = (g_dac_r * d + g_adp_r * a + g_all * sp_r) >> 8;
}

/* end of a sample: SegaPCM (new value every SPCM_DIV samples, linear
 * interpolation between), mix, count */
static RAMFUNC void finish(int32_t *l, int32_t *r, int32_t d, int32_t a)
{
    if (clk_spcm) {
        if (++sp_phase >= SPCM_DIV) {
            sp_phase = 0;
            int32_t l0 = sp_l, r0 = sp_r;
            spcm_render();
            sp_pl = l0;
            sp_pr = r0;
        }
        int32_t nl = sp_l, nr = sp_r;
        if (SPCM_DIV == 2 && sp_phase == 0) {   /* halfway from the previous value */
            sp_l = (sp_pl + nl) >> 1;
            sp_r = (sp_pr + nr) >> 1;
        }
        *l = (g_dac_l * d + g_adp_l * a + g_all * sp_l) >> 8;
        *r = (g_dac_r * d + g_adp_r * a + g_all * sp_r) >> 8;
        sp_l = nl;
        sp_r = nr;
    } else {
        *l = (g_dac_l * d + g_adp_l * a) >> 8;
        *r = (g_dac_r * d + g_adp_r * a) >> 8;
        if (adb.on) {                   /* YM2608 ADPCM: next value */
            adb.ph += adb.inc;
            if (adb.ph >= 0x10000u) adb_tick();
        }
    }
    rendered++;
}

/* A sample in which the song does not advance: the data is not loaded yet,
 * or the chip write queue is full (a burst of YM2151 writes, which the chip
 * takes only at its own pace). The sound goes on with the current values
 * instead of the output running dry; the song is stretched by a few ms. */
static int hold(int32_t *l, int32_t *r)
{
    out(l, r, fm_dac_on() ? dac.val * DAC_GAIN : 0, adp.val * OKI_GAIN);
    return 1;
}

static __attribute__((noinline)) int render(int32_t *l, int32_t *r)   /* flash */
{
    if (state != ST_PLAY) {
        /* end of the song: no more samples, so the ring drains and
         * vgm_ended() becomes true; note the dropout count at this point */
        if (!end_marked) {
            end_marked = 1;
            snd_underruns_mark();
        }
        return 0;
    }
    if (fading && (rendered & 255u) == 0u) {     /* every 16 ms */
        uint32_t t = rendered - fade_start;
        int att = (int)(t * FADE_STEPS / FADE_SAMPLES);
        if (att >= FADE_STEPS) {
            state = ST_END;
            *l = *r = 0;
            return 1;
        }
        if (att != fade_att) {
            if (snd_q_free() < FM_MAX_WRITES)
                return hold(l, r);
            fade_att = att;
            fm_fade(att);
        }
    }
    int32_t d, a;
    if (s_pos == 0 && wait_u >= U_OUT && !(oki.playing && oki.period) &&
        !(st[0].active | st[1].active | st[2].active | st[3].active)) {   /* MAX_STREAMS = 4 */
        /* fast path: nothing happens in this sample (no command, stream
         * write or ADPCM step), the PCM values stay as they are */
        wait_u -= U_OUT;
        d = dac.val * DAC_GAIN;
        a = adp.val * OKI_GAIN;
        goto done;
    }
    int guard = 0;
    while (s_pos < U_OUT) {
        if (snd_q_free() < FM_MAX_WRITES)
            return hold(l, r);              /* resume here when the queue drained */
        if (wait_u > 0) {                   /* time passes: up to the end of the sample,
                                               the next command, stream write or ADPCM sample */
            int32_t d = U_OUT - s_pos;
            if (wait_u < d) d = wait_u;
            for (int i = 0; i < MAX_STREAMS; i++)
                if (st[i].active && st[i].left < d) d = st[i].left;
            int oki_on = oki.playing && oki.period && (oki.n | oki.shift);   /* idle (no data): no ticks */
            if (oki_on && oki.left < d) d = oki.left;
            s_pos += d;
            wait_u -= d;
            for (int i = 0; i < MAX_STREAMS; i++) {
                struct stream *s = &st[i];
                if (!s->active) continue;
                s->left -= d;
                if (s->left <= 0) {
                    stream_emit(s);
                    s->left += (int32_t)s->period;
                }
            }
            if (oki_on && oki.playing) {
                oki.left -= d;
                if (oki.left <= 0) {
                    oki_tick();
                    oki.left += (int32_t)oki.period;
                }
            }
            continue;
        }
        if (state != ST_PLAY)
            break;
        if (pos >= file_end) {              /* ran off the end without 0x66 */
            end_of_data();
            if (pos >= file_end) state = ST_END;
            continue;
        }
        /* the longest command (0x93) is 11 bytes, a data block header with
         * the SegaPCM ROM fields 15; the block data are skipped
         * without reading them */
        if (loaded < file_end && pos + 16u > loaded) {
            if (!stalled) {
                stalled = 1;
                if (rendered) stalls++;
                else start_waits++;
            }
            return hold(l, r);              /* the song waits for the data */
        }
        stalled = 0;
        if (++guard > CMDS_PER_SAMPLE) {
            wait(1);
            continue;
        }
        step();
    }
    /* sample done: mean PCM values over the sample */
    d = src_mean(&dac) * DAC_GAIN;
    a = src_mean(&adp) * OKI_GAIN;
    if (s_pos >= U_OUT) s_pos -= U_OUT;
done:
    if (!fm_dac_on()) d = 0;
    int pan = fm_dac_pan();
    /* PCM fade in the same 0.75 dB steps as the FM / PSG fade (fm_fade):
     * 2^(-att/8); a linear ramp left the PCM loud while the FM was gone */
    static const uint8_t fade_frac[8] = { 255, 235, 215, 197, 181, 166, 152, 140 };
    int32_t g = fading ? (int32_t)(fade_frac[fade_att & 7] >> (fade_att >> 3)) : 256;
    g_dac_l = (pan & 1) ? g : 0;
    g_dac_r = (pan & 2) ? g : 0;
    g_adp_l = (oki.pan & 2) ? 0 : g;
    g_adp_r = (oki.pan & 1) ? 0 : g;
    g_all = g;
    fast_d = fm_dac_on() ? dac.val * DAC_GAIN : 0;  /* the values from now on, */
    fast_a = adp.val * OKI_GAIN;                    /* constant until the next command */
    finish(l, r, d, a);
    return 1;
}

/* Renderer entry (snd.c). Samples in which nothing happens - no command,
 * stream write, ADPCM step or fade step - take this short path in the SRAM;
 * the rest goes to render() in the flash. */
static RAMFUNC int render_fast(int32_t *l, int32_t *r)
{
    if (state == ST_PLAY && s_pos == 0 && wait_u >= U_OUT && !stalled &&
        !(fading && (rendered & 255u) == 0u)) {
        int ym = 0;
        for (int i = 0; i < MAX_STREAMS; i++)
            if (st[i].active && st[i].chip != CHIP_OKI) ym = 1;
        if (!ym) {                      /* YM2612 DAC streams need the exact timing */
            wait_u -= U_OUT;
            /* OKIM6258 streams and ADPCM steps per output sample: the chip's
             * byte FIFO absorbs the jitter */
            for (int i = 0; i < MAX_STREAMS; i++) {
                struct stream *s = &st[i];
                if (!s->active) continue;
                s->left -= U_OUT;
                while (s->left <= 0 && s->active) {
                    stream_emit(s);
                    s->left += (int32_t)s->period;
                }
            }
            if (oki.playing && oki.period && (oki.n | oki.shift)) {
                oki.left -= U_OUT;
                while (oki.left <= 0) {
                    oki_tick();
                    oki.left += (int32_t)oki.period;
                }
                fast_a = adp.val * OKI_GAIN;
            }
            finish(l, r, fast_d, fast_a);
            return 1;
        }
    }
    return render(l, r);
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

static struct { uint8_t buf[32]; UINT n, i; uint32_t left, addr; } gr;

/* GD3 bytes from the card (.vgm) or from the unpacked song (.vgz) */
static int gd3_read(uint8_t *buf, UINT want, UINT *got)
{
    if (!gz)
        return f_read(&vf, buf, want, got) == FR_OK;
    if (gr.addr >= loaded) return 0;
    if (want > loaded - gr.addr) want = (UINT)(loaded - gr.addr);
    hram_read_safe(gr.addr, buf, want);
    gr.addr += want;
    *got = want;
    return 1;
}

/* next UTF-16 code unit of the tag, -1 at its end */
static int gd3_unit(void)
{
    uint8_t c[2];
    for (int k = 0; k < 2; k++) {
        if (gr.i >= gr.n) {
            if (!gr.left) return -1;
            UINT want = gr.left > sizeof gr.buf ? sizeof gr.buf : (UINT)gr.left;
            if (!gd3_read(gr.buf, want, &gr.n) || gr.n == 0) {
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
    if (!ofs || (!gz && f_lseek(&vf, ofs) != FR_OK))
        return;
    gr.addr = ofs;
    if (!gd3_read(h, 12, &br) || br != 12)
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
    state = ST_IDLE;
    snd_stop();                         /* renderer off, chips reset */
    if (file_open) {
        f_close(&vf);
        file_open = 0;
    }
    gz = 0;
    gd3_ofs = 0;
}

/* next byte of the file, -1 = end / read error */
static int in_byte(void)
{
    if (in_i >= in_n) {
        in_i = in_n = 0;
        if (f_read(&vf, ibuf, sizeof ibuf, &in_n) != FR_OK || !in_n)
            return -1;
    }
    return ibuf[in_i++];
}

/* gzip member header (RFC 1952); 0 = OK */
static int gz_header(void)
{
    int flg;
    if (in_byte() != 0x1F || in_byte() != 0x8B || in_byte() != 8)
        return -1;
    flg = in_byte();
    for (int i = 0; i < 6; i++) in_byte();          /* mtime, xfl, os */
    if (flg & 4) {                                  /* FEXTRA */
        int n = in_byte();
        n |= in_byte() << 8;
        while (n-- > 0) in_byte();
    }
    if (flg & 8)  { int c; while ((c = in_byte()) > 0) ; }  /* FNAME */
    if (flg & 16) { int c; while ((c = in_byte()) > 0) ; }  /* FCOMMENT */
    if (flg & 2)  { in_byte(); in_byte(); }                 /* FHCRC */
    return (flg & 0xE0) ? -1 : 0;
}

int vgm_open(const char *path)
{
    uint8_t h[0x100];
    UINT br;
    uint32_t fsize;

    vgm_close();
    title_n = 0;
    title_asc[0] = game_asc[0] = 0;
    if (f_open(&vf, path, FA_READ) != FR_OK)
        return VGM_ERR_OPEN;
    file_open = 1;
    in_n = in_i = 0;
    loaded = 0;
    load_err = 0;
    rbuf_len = pbuf_len = 0;
    fsize = (uint32_t)f_size(&vf);
    if (f_read(&vf, h, sizeof h, &br) != FR_OK)
        return VGM_ERR_IO;
    if (br >= 2 && h[0] == 0x1F && h[1] == 0x8B) {
        /* .vgz: the unpacked size is in the last 4 bytes (ISIZE) */
        uint8_t t[4];
        if (fsize < 18u || f_lseek(&vf, fsize - 4u) != FR_OK ||
            f_read(&vf, t, 4, &br) != FR_OK || br != 4 || f_lseek(&vf, 0) != FR_OK)
            return VGM_ERR_IO;
        fsize = le32(t);
        if (fsize > VGM_HRAM_MAX)
            return VGM_ERR_SIZE;
        gz = 1;
        if (gz_header() != 0)
            return VGM_ERR_GZIP;
        infl_init(in_byte, VGM_HRAM_MAX);
        if (infl_run(sizeof h) < 0)
            return VGM_ERR_GZIP;
        loaded = infl_out();
        br = loaded < sizeof h ? (UINT)loaded : sizeof h;
        hram_read_safe(0, h, br);
    }
    if (br < 0x40u || h[0] != 'V' || h[1] != 'g' || h[2] != 'm' || h[3] != ' ')
        return VGM_ERR_FORMAT;

    hdr_version = le32(h + 0x08);
    file_end = le32(h + 0x04) + 4u;
    if (file_end > fsize || file_end < 0x40u)
        file_end = fsize;
    if (file_end > VGM_HRAM_MAX)
        return VGM_ERR_SIZE;
    clk_psg   = le32(h + 0x0C) & 0x3FFFFFFFu;
    uint32_t gd3 = le32(h + 0x14);
    total_smp = le32(h + 0x18);
    uint32_t lp = le32(h + 0x1C);
    loop_smp  = le32(h + 0x20);
    loop_pos  = lp ? lp + 0x1Cu : 0u;
    if (loop_pos >= file_end) loop_pos = 0;
    data_pos = 0x40u;
    other_chips = 0;
    clk_oki = 0;
    clk_spcm = spcm_intf = 0;
    clk_ym2608 = clk_ym2203 = 0;
    oki_flags = 0;
    if (hdr_version >= 0x110u) {
        clk_ym2612 = le32(h + 0x2C) & 0x3FFFFFFFu;
        clk_ym2151 = le32(h + 0x30) & 0x3FFFFFFFu;
        if (le32(h + 0x10)) other_chips = 0x10; /* YM2413 */
    } else {
        /* 1.00/1.01: one clock at 0x10 for every FM chip; YM2151 or YM2612 is
         * told by the commands, so the clock goes to both */
        clk_ym2612 = clk_ym2151 = le32(h + 0x10);
    }
    if (hdr_version >= 0x150u && le32(h + 0x34))
        data_pos = le32(h + 0x34) + 0x34u;
    if (hdr_version >= 0x151u) {
        clk_spcm = le32(h + 0x38) & 0x3FFFFFFFu;    /* SegaPCM */
        spcm_intf = le32(h + 0x3C);
        if (data_pos > 0x40u) {                     /* 0x40.. RF5C68, YM2203, ... */
            const uint8_t *x = h + 0x40;
            uint32_t end = data_pos < br ? data_pos : br;
            for (uint32_t o = 0x40u; o + 4u <= end; o += 4u) {
                /* fields that are not clocks: AY type/flags, volume/loop
                 * modifiers, OKIM6258 flags, extra header offset, ES5503 flags */
                if (o == 0x78u || o == 0x7Cu || o == 0x94u || o == 0xBCu || o == 0xD4u)
                    continue;
                if (o == 0x44u || o == 0x48u) {         /* YM2203 / YM2608: FM + SSG played, */
                    uint32_t c = le32(x + (o - 0x40u)) & 0x3FFFFFFFu;
                    if (o == 0x44u) clk_ym2203 = c; else clk_ym2608 = c;
                    if (c && o == 0x48u && !other_chips) other_chips = (int)o;  /* rhythm / ADPCM not */
                    continue;
                }
                if (o == 0x90u) {                       /* OKIM6258: played */
                    clk_oki = le32(x + 0x50) & 0x3FFFFFFFu;
                    if (o + 8u <= end) oki_flags = x[0x54];
                    continue;
                }
                if (le32(x + (o - 0x40u)) && !other_chips) other_chips = (int)o;
            }
        }
    }
    if (!clk_ym2612 && !clk_ym2151 && !clk_psg && !clk_oki && !clk_spcm && !clk_ym2608 && !clk_ym2203)
        return VGM_ERR_NOCHIP;
    if (gd3 && gz)
        gd3_ofs = gd3 + 0x14u;              /* read when unpacked */
    else if (gd3)
        read_gd3(gd3 + 0x14u);

    if (!gz) {                              /* .vgm: copy from the start */
        if (f_lseek(&vf, 0) != FR_OK)
            return VGM_ERR_IO;
        in_n = in_i = 0;
        loaded = 0;
    }
    /* copy the start of the file so the song can begin */
    for (int i = 0; i < 8 && vgm_load_more() > 0; i++)
        ;
    return load_err ? VGM_ERR_IO : VGM_OK;
}

int vgm_load_more(void)
{
    if (!file_open || load_err)
        return load_err;
    if (gz) {
        if (loaded >= file_end)
            return 0;
        int r = infl_run(loaded + LOAD_STEP);
        if (r < 0) {
            load_err = -1;
            return -1;
        }
        uint32_t o = infl_out();
        if (o > file_end) o = file_end;
        irq_off();
        loaded = o;                         /* the player may read it now */
        if (r == 0) file_end = o;           /* stream shorter than the header says */
        irq_on();
        if (loaded < file_end)
            return 1;
        if (gd3_ofs) {                      /* the tag is at the end */
            read_gd3(gd3_ofs);
            gd3_ofs = 0;
        }
        return 0;
    }
    uint8_t *tmp = ibuf;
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

/* Which FM chip a 1.00/1.01 file drives is only known from its commands:
 * look for the first 0x52/0x53 or 0x54 in the part already loaded. */
static void guess_old_chip(void)
{
    if (hdr_version >= 0x110u || !clk_ym2151)
        return;
    uint32_t p = data_pos;
    rbuf_len = 0;
    while (p + 12u <= loaded) {
        int c = rd8(p);
        if (c == 0x54) { clk_ym2612 = 0; return; }
        if (c == 0x52 || c == 0x53) { clk_ym2151 = 0; return; }
        if (c == 0x66) break;
        if (c == 0x67) { p += 7u + (rd32(p + 3) & 0x7FFFFFFFu); continue; }
        if (c >= 0x70 && c <= 0x8F) p += 1;
        else if (c == 0x61) p += 3;
        else if (c == 0x62 || c == 0x63) p += 1;
        else if (c >= 0x30 && c <= 0x4F) p += 2;
        else if (c >= 0x50 && c <= 0x5F) p += (c == 0x50) ? 2 : 3;
        else if (c >= 0xA0 && c <= 0xBF) p += 3;
        else if (c >= 0xC0 && c <= 0xDF) p += 4;
        else if (c >= 0xE0) p += 5;
        else if (c >= 0x90 && c <= 0x95) p += (c == 0x92) ? 6 : (c == 0x93) ? 11 : (c == 0x94) ? 2 : 5;
        else p += 1;
    }
    clk_ym2612 = 0;                     /* undecided: YM2151 */
}

void vgm_start(void)
{
    if (!file_open)
        return;
    state = ST_IDLE;
    snd_stop();                         /* chips reset, queue and ring empty */
    guess_old_chip();
    /* YM2608 FM = YM2612 FM (clock / 144); YM2203 FM runs at clock / 72 */
    fm_init(clk_ym2612 ? clk_ym2612 : clk_ym2608 ? clk_ym2608 : clk_ym2203 * 2u, clk_ym2151);
    pos = data_pos;
    wait_u = 0;
    s_pos = 0;
    dac.val = dac.acc = adp.val = adp.acc = 0;
    g_dac_l = g_dac_r = g_adp_l = g_adp_r = 0;
    rendered = 0;
    loops = fading = fade_att = 0;
    stalls = start_waits = 0;
    end_marked = 0;
    stalled = 0;
    for (int i = 0; i < 2; i++) bank[i].n = bank[i].cur = 0, bank[i].size = 0;
    pcm_pos = 0;
    oki_reset();
    g_all = 0;
    int rom = clk_spcm || clk_ym2608;               /* share RAM with SegaPCM / YM2608 ADPCM */
    bank[BANK_YM].max = rom ? 0 : BLK_YM;
    bank[BANK_OKI].max = rom ? 0 : BLK_OKI;
    if (rom) spcm_reset();
    memset(&adb, 0, sizeof adb);
    for (int i = 0; i < MAX_STREAMS; i++) st[i].active = st[i].valid = 0;
    rbuf_len = pbuf_len = 0;
    state = ST_PLAY;
    fast_d = fast_a = 0;
    snd_start(render_fast);
}

void vgm_pause(int on)
{
    if (state == ST_IDLE)
        return;
    snd_hold(on);
    snd_ctrl(OPM_CTRL_MUTE, on ? OPM_CTRL_MUTE : 0);
}

int vgm_ended(void)
{
    return state == ST_END && snd_idle();
}

uint32_t vgm_position_ms(void)
{
    if (state == ST_IDLE) return 0;
    return rendered * 8u / 125u;        /* 64 us per sample */
}

uint32_t vgm_length_ms(void)
{
    uint64_t s = total_smp;
    if (loop_pos && loop_smp)
        s += (uint64_t)loop_smp * (VGM_MAX_LOOPS - 1) + VGM_FADE_MS * 441u / 10u;
    return (uint32_t)(s * 10u / 441u);
}

int vgm_loop_count(void)        { return loops > VGM_MAX_LOOPS ? VGM_MAX_LOOPS : loops; }
int vgm_has_loop(void)          { return loop_pos != 0; }
uint32_t vgm_stalls(void)       { return stalls; }
uint32_t vgm_start_waits(void)  { return start_waits; }
uint32_t vgm_version(void)      { return hdr_version; }
uint32_t vgm_ym2151_clock(void) { return clk_ym2151; }
uint32_t vgm_ym2612_clock(void) { return clk_ym2612; }
uint32_t vgm_sn76489_clock(void){ return clk_psg; }
uint32_t vgm_okim6258_clock(void){ return clk_oki; }
uint32_t vgm_segapcm_clock(void) { return clk_spcm; }
uint32_t vgm_ym2608_clock(void)  { return clk_ym2608; }
uint32_t vgm_ym2203_clock(void)  { return clk_ym2203; }
int vgm_other_chips(void)       { return other_chips; }
int vgm_compressed(void)        { return gz; }
uint32_t vgm_title_len(void)    { return title_n; }
int vgm_title_byte(uint32_t k)  { return k < title_n ? title_sjis[k] : 0; }
const char *vgm_title_ascii(void) { return title_asc; }
const char *vgm_game_ascii(void)  { return game_asc; }

void vgm_meter(uint8_t *lvl, uint32_t *keys, uint32_t *hits)
{
    uint8_t pa[4];
    fm_meter(keys, hits, pa);
    for (int i = 0; i < 8; i++) lvl[i] = 8;
    lvl[8] = pcm_peak;
    pcm_peak = 0;
    for (int i = 0; i < 4; i++)
        lvl[9 + i] = (uint8_t)(pa[i] >= 15 ? 0 : (16 - pa[i]) / 2);
}

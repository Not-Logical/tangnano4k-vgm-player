/* YM2612 -> YM2151 translation, YM2151 clock correction, PSG, fade. See fm.h.
 *
 * Pitch arithmetic works in "units" of 1/64 semitone, U(x) = 768 * log2(x).
 * YM2151 at clock fo: key code (octave o, semitone s from C#, s = 8 is A)
 * and key fraction kf give
 *     64 * (12 * o + s) + kf = U(f) - [U(440) + U(fo) - U(3579545)] + 64 * 56
 * (KC = 0x4A is 440 Hz at 3.579545 MHz). YM2612 at clock fM:
 *     f = fnum * fM * 2^(block - 1) / (144 * 2^20).
 * fm_tab.h holds U(1 + i/256) for the logarithm. */
#include "fm.h"
#include "snd.h"
#include "fm_tab.h"

#define OPM_CLOCK   4000000u

static const uint8_t note_code[12] = { 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14 };
static const uint8_t code_semi[16] = { 0, 1, 2, 2, 3, 4, 5, 5, 6, 7, 8, 8, 9, 10, 11, 11 };
/* carrier slots per algorithm (bit n = slot at register offset 8 * n: M1, M2, C1, C2) */
static const uint8_t carriers[8] = { 0x8, 0x8, 0x8, 0x8, 0xC, 0xE, 0xE, 0xF };
/* YM2612 LFO frequencies 3.98 .. 72.2 Hz as YM2151 LFRQ at 4 MHz (72.2 Hz -> max 59 Hz) */
static const uint8_t lfrq_tab[8] = { 0xC1, 0xC7, 0xC9, 0xCB, 0xCD, 0xD4, 0xF9, 0xFF };
/* YM2612 FMS (0, 3.4, 6.7, 10, 14, 20, 40, 80 cents) -> YM2151 PMS with PMD = 85
 * (3.3, 6.7, 13, 33, 67 cents for PMS 1..5); AMS maps 1:1 with AMD = 63. */
static const uint8_t pms_tab[8] = { 0, 1, 2, 3, 3, 4, 4, 5 };
#define LFO_AMD     63
#define LFO_PMD     85

static int      mode_opn;           /* 1: YM2612 song */
static int32_t  k_opn;              /* pitch constant for the YM2612 */
static int32_t  d_opm;              /* transposition for a YM2151 song (0 = none) */

static uint8_t  tl_src[32];         /* TL as the song wrote it (index = reg - 0x60) */
static uint8_t  con[8];
static int      fade;

/* YM2612 state */
static uint8_t  fn_latch;           /* A4-A6 latch (one per chip) */
static uint8_t  fnum_lo[6], fnum_hi[6];
static uint8_t  lr[6];              /* YM2151 RL bits (0x40 = L, 0x80 = R) */
static uint8_t  fbcon[6];
static uint8_t  lfo_reg = 0xFF;
static int      dac_on;

/* YM2151 song state */
static uint8_t  kc_src[8], kf_src[8];

/* PSG */
static uint8_t  psg_latch_byte;     /* last 1cctdddd byte */
static uint8_t  psg_vol[4];         /* volumes as the song wrote them */
static volatile uint8_t psg_att[4];

/* meter */
static volatile uint32_t keys, hits;

/*------------------------------------------------------------------------
 * pitch
 *----------------------------------------------------------------------*/
static int32_t ulog(uint32_t x)          /* 768 * log2(x), x >= 1 */
{
    int p = 31 - __builtin_clz(x);
    uint32_t m = (p >= 16) ? (x >> (p - 16)) : (x << (16 - p));   /* 1.16 */
    uint32_t i = (m >> 8) & 0xFFu, r = m & 0xFFu;
    int32_t t = log2_tab[i] + (int32_t)(((uint32_t)(log2_tab[i + 1] - log2_tab[i]) * r) >> 8);
    return 768 * p + t;
}

static void set_pitch(int ch, int32_t n)
{
    int kc, kf;
    if (n < 0) n = 0;
    int o = n / 768;
    if (o > 7) {
        kc = 0x7E;
        kf = 63;
    } else {
        int r = n % 768;
        kc = (o << 4) | note_code[r >> 6];
        kf = r & 63;
    }
    snd_opm(0x28 + ch, kc);
    snd_opm(0x30 + ch, kf << 2);
}

static void opn_pitch(int ch)
{
    uint32_t fnum = ((uint32_t)(fnum_hi[ch] & 7) << 8) | fnum_lo[ch];
    int block = (fnum_hi[ch] >> 3) & 7;
    set_pitch(ch, fnum ? ulog(fnum) + 768 * block + k_opn : 0);
}

static void opm_pitch(int ch)
{
    int32_t n = 768 * (kc_src[ch] >> 4 & 7) + 64 * code_semi[kc_src[ch] & 15] + (kf_src[ch] >> 2);
    set_pitch(ch, n - d_opm);
}

/*------------------------------------------------------------------------
 * TL (fade on the carriers)
 *----------------------------------------------------------------------*/
static void put_tl(int idx)
{
    int ch = idx & 7, slot = idx >> 3;
    int v = tl_src[idx];
    if (fade && (carriers[con[ch]] & (1u << slot))) {
        v += fade;
        if (v > 127) v = 127;
    }
    snd_opm(0x60 + idx, v);
}

static void put_con(int ch, int value)       /* register 0x20 + ch */
{
    snd_opm(0x20 + ch, value);
    if (con[ch] != (value & 7)) {
        con[ch] = (uint8_t)(value & 7);
        if (fade)
            for (int s = 0; s < 4; s++) put_tl(s * 8 + ch);
    }
}

static void key(int value)                  /* register 0x08 */
{
    int ch = value & 7;
    snd_opm_force(0x08, value);
    if (value & 0x78) {
        keys |= 1u << ch;
        hits |= 1u << ch;
    } else {
        keys &= ~(1u << ch);
    }
}

/*------------------------------------------------------------------------
 * PSG (volumes get the fade added; 2 dB per PSG step)
 *----------------------------------------------------------------------*/
static int psg_fade_vol(int v)
{
    v += (fade * 3) >> 3;               /* 0.75 dB -> 2 dB steps */
    return v > 15 ? 15 : v;
}

void fm_psg(int d)
{
    if (d & 0x80)
        psg_latch_byte = (uint8_t)d;
    int lt = (psg_latch_byte >> 4) & 7;  /* channel * 2 + type */
    if (lt & 1) {                       /* volume: latch byte or data byte */
        int ch = lt >> 1;
        psg_vol[ch] = (uint8_t)(d & 15);
        int v = psg_fade_vol(d & 15);
        psg_att[ch] = (uint8_t)v;
        d = (d & 0xF0) | v;
        if (d & 0x80) psg_latch_byte = (uint8_t)d;
    }
    snd_psg(d);
}

/*------------------------------------------------------------------------
 * YM2203 / YM2608 SSG -> SN76489 (jt89)
 *   tone: SSG f = c/(64 TP) (c = YM2203 clock, YM2608 clock / 2), SN f =
 *   3579545/(32 N) -> N = TP * ssg_k / 4096; out of the SN range one octave up
 *   at a time. Volume: SSG ~3 dB/step, SN 2 dB/step. Hardware envelope: a fixed
 *   level. Noise: white, at the nearest of the 3 SN rates, with the loudest
 *   volume of the channels that have noise on.
 *----------------------------------------------------------------------*/
#define SSG_ENV_LEVEL   12
static uint16_t ssg_tp[3];
static uint8_t  ssg_vol[3], ssg_mix, ssg_np;
static uint32_t ssg_k, ssg_c;           /* N factor (Q12), noise clock c/64 */
static uint16_t sn_n[3];                /* last written SN values */
static uint8_t  sn_v[4], sn_noise;

static void sn_vol(int ch, int lvl)     /* lvl: SSG level 0-15, -1 = off */
{
    int a = lvl < 0 ? 15 : ((15 - lvl) * 3 + 1) >> 1;
    if (a > 15) a = 15;
    if (sn_v[ch] != a) {
        sn_v[ch] = (uint8_t)a;
        fm_psg(0x90 | (ch << 5) | a);
    }
}

static void ssg_update(void)
{
    int nl = -1;
    for (int ch = 0; ch < 3; ch++) {
        int l = (ssg_vol[ch] & 0x10) ? SSG_ENV_LEVEL : (ssg_vol[ch] & 15);
        if (!l) l = -1;
        sn_vol(ch, (ssg_mix >> ch) & 1 ? -1 : l);
        if (!((ssg_mix >> (ch + 3)) & 1) && l > nl) nl = l;
    }
    sn_vol(3, nl);
}

static void ssg_write(int reg, int d)
{
    if (reg < 6) {                      /* tone period */
        int ch = reg >> 1;
        uint32_t tp = ssg_tp[ch];
        tp = (reg & 1) ? (tp & 0xFF) | ((uint32_t)(d & 15) << 8) : (tp & 0xF00) | (uint32_t)d;
        ssg_tp[ch] = (uint16_t)tp;
        uint32_t n = ((tp ? tp : 1) * ssg_k + 2048) >> 12;
        while (n > 1023) n >>= 1;
        if (!n) n = 1;
        if (n != sn_n[ch]) {
            sn_n[ch] = (uint16_t)n;
            fm_psg(0x80 | (ch << 5) | (int)(n & 15));
            fm_psg((int)(n >> 4));
        }
    } else if (reg == 6) {              /* noise period */
        ssg_np = (uint8_t)(d & 31);
        uint32_t f = ssg_c / (ssg_np ? ssg_np : 1);     /* LFSR shift rate */
        int r = f > 4943u ? 0 : f > 2472u ? 1 : 2;      /* SN: 6991, 3496, 1748 Hz */
        if (r != sn_noise) {
            sn_noise = (uint8_t)r;
            fm_psg(0xE4 | r);
        }
    } else if (reg == 7) {
        ssg_mix = (uint8_t)d;
        ssg_update();
    } else if (reg < 11) {
        ssg_vol[reg - 8] = (uint8_t)(d & 31);
        ssg_update();
    }                                   /* 11-13 envelope, 14-15 I/O: ignored */
}

/*------------------------------------------------------------------------
 * YM2151 songs
 *----------------------------------------------------------------------*/
void fm_ym2151(int reg, int d)
{
    reg &= 0xFF;
    if (reg == 0x08) {
        key(d);
    } else if (reg >= 0x20 && reg < 0x28) {
        put_con(reg & 7, d);
    } else if (d_opm && reg >= 0x28 && reg < 0x30) {
        kc_src[reg & 7] = (uint8_t)d;
        opm_pitch(reg & 7);
    } else if (d_opm && reg >= 0x30 && reg < 0x38) {
        kf_src[reg & 7] = (uint8_t)d;
        opm_pitch(reg & 7);
    } else if (reg >= 0x60 && reg < 0x80) {
        tl_src[reg - 0x60] = (uint8_t)(d & 0x7F);
        put_tl(reg - 0x60);
    } else if (reg < 0x20) {
        snd_opm_force(reg, d);
    } else {
        snd_opm(reg, d);
    }
}

/*------------------------------------------------------------------------
 * YM2612 songs
 *----------------------------------------------------------------------*/
static void opn_lfo(int d)
{
    if (d == lfo_reg)
        return;
    lfo_reg = (uint8_t)d;
    if (d & 8) {
        snd_opm(0x18, lfrq_tab[d & 7]);
        snd_opm_force(0x19, LFO_AMD);
        snd_opm_force(0x19, 0x80 | LFO_PMD);
    } else {
        snd_opm_force(0x19, 0);
        snd_opm_force(0x19, 0x80);
    }
}

void fm_ym2612(int port, int reg, int d)
{
    reg &= 0xFF;
    d &= 0xFF;
    if (reg < 0x30) {
        if (port)
            return;
        if (reg < 0x10) {                           /* YM2203 / YM2608 SSG */
            ssg_write(reg, d);
            return;
        }
        switch (reg) {
        case 0x22: opn_lfo(d); break;
        case 0x28: {                                /* key on: slots 4-7 -> YM2151 bits 3-6 */
            int c = d & 3;
            if (c == 3) break;
            int ch = ((d >> 2) & 1) * 3 + c;
            int slots = (d >> 4) & 15;
            if (ch == 5 && dac_on) slots = 0;       /* channel 6 is the DAC */
            key((slots << 3) | ch);
            break;
        }
        case 0x2B:
            if ((d >> 7) != dac_on) {
                dac_on = d >> 7;
                if (dac_on) key(5);                 /* FM channel 6 off */
            }
            break;
        default: break;                             /* 0x2A DAC data: vgm.c; timers: ignored */
        }
        return;
    }
    int c = reg & 3;
    if (c == 3)
        return;
    int ch = port * 3 + c;
    if (reg < 0xA0) {                               /* operator registers */
        int idx = ((reg >> 2) & 3) * 8 + ch;        /* S1,S3,S2,S4 -> M1,M2,C1,C2 */
        switch (reg & 0xF0) {
        case 0x30: snd_opm(0x40 + idx, d & 0x7F); break;           /* DT1, MUL */
        case 0x40: tl_src[idx] = (uint8_t)(d & 0x7F); put_tl(idx); break;
        case 0x50: snd_opm(0x80 + idx, d & 0xDF); break;           /* KS, AR */
        case 0x60: snd_opm(0xA0 + idx, d & 0x9F); break;           /* AM, D1R */
        case 0x70: snd_opm(0xC0 + idx, d & 0x1F); break;           /* DT2 = 0, D2R */
        case 0x80: snd_opm(0xE0 + idx, d); break;                  /* D1L, RR */
        default:   break;                                          /* 0x90 SSG-EG */
        }
        return;
    }
    switch (reg & 0xFC) {
    case 0xA0: fnum_lo[ch] = (uint8_t)d; fnum_hi[ch] = fn_latch; opn_pitch(ch); break;
    case 0xA4: fn_latch = (uint8_t)(d & 0x3F); break;
    case 0xB0: fbcon[ch] = (uint8_t)(d & 0x3F); put_con(ch, lr[ch] | fbcon[ch]); break;
    case 0xB4:
        lr[ch] = (uint8_t)(((d & 0x80) ? 0x40 : 0) | ((d & 0x40) ? 0x80 : 0));
        put_con(ch, lr[ch] | fbcon[ch]);
        snd_opm(0x38 + ch, (pms_tab[d & 7] << 4) | ((d >> 4) & 3));
        break;
    default: break;                                 /* A8-AE: channel 3 special mode */
    }
}

int fm_dac_on(void)  { return dac_on; }
int fm_dac_pan(void) { return ((lr[5] & 0x40) ? 1 : 0) | ((lr[5] & 0x80) ? 2 : 0); }

/*------------------------------------------------------------------------
 * fade
 *----------------------------------------------------------------------*/
void fm_fade(int att)
{
    if (att < 0) att = 0;
    if (att > 127) att = 127;
    if (att == fade)
        return;
    fade = att;
    for (int i = 0; i < 32; i++)
        put_tl(i);
    for (int ch = 0; ch < 4; ch++) {
        int v = psg_fade_vol(psg_vol[ch]);
        psg_att[ch] = (uint8_t)v;
        snd_psg(0x90 | (ch << 5) | v);
    }
    /* restore the song's latched PSG register (a following data byte goes there) */
    if (psg_latch_byte & 0x80) {
        int d = psg_latch_byte;
        if ((d >> 4) & 1)
            d = (d & 0xF0) | psg_fade_vol(psg_vol[(d >> 5) & 3]);
        snd_psg(d);
    }
}

/*------------------------------------------------------------------------
 * song start
 *----------------------------------------------------------------------*/
void fm_init(uint32_t ym2612_clock, uint32_t ym2151_clock)
{
    int32_t ref = ulog(440) + ulog(OPM_CLOCK) - ulog(3579545u) - 64 * 56;
    mode_opn = ym2612_clock != 0;
    k_opn = mode_opn ? ulog(ym2612_clock) - ulog(144) - 768 * 21 - ref : 0;
    d_opm = 0;
    if (!mode_opn && ym2151_clock) {
        d_opm = ulog(OPM_CLOCK) - ulog(ym2151_clock);
        if (d_opm > -2 && d_opm < 2) d_opm = 0;     /* 4 MHz song: write as is */
    }
    fade = 0;
    keys = hits = 0;
    dac_on = 0;
    fn_latch = 0;
    lfo_reg = 0xFF;
    psg_latch_byte = 0;
    /* SSG: OPN-equivalent clock c = ym2612_clock / 2 */
    ssg_k = ym2612_clock ? (3579545u << 8) / (ym2612_clock >> 6) : 0;
    ssg_c = ym2612_clock >> 7;
    ssg_mix = 0; ssg_np = 0;
    for (int i = 0; i < 3; i++) { ssg_tp[i] = 0; ssg_vol[i] = 0; sn_n[i] = 0xFFFF; }
    for (int i = 0; i < 4; i++) sn_v[i] = 0xFF;
    sn_noise = 0xFF;
    for (int i = 0; i < 32; i++) tl_src[i] = 0;
    for (int i = 0; i < 8; i++) { con[i] = 0; kc_src[i] = kf_src[i] = 0; }
    for (int i = 0; i < 4; i++) { psg_vol[i] = 15; psg_att[i] = 15; }
    for (int i = 0; i < 6; i++) {
        fnum_lo[i] = fnum_hi[i] = 0;
        lr[i] = 0xC0;                               /* YM2612 after reset: L and R on */
        fbcon[i] = 0;
    }
    if (mode_opn) {
        for (int ch = 0; ch < 8; ch++)
            snd_opm_now(0x20 + ch, ch < 6 ? 0xC0 : 0x00);
        snd_opm_now(0x1B, 0x02);                    /* LFO waveform: triangle */
        snd_opm_now(0x19, 0);
        snd_opm_now(0x19, 0x80);
        snd_flush();
    }
}

void fm_meter(uint32_t *k, uint32_t *h, uint8_t *pa)
{
    __asm volatile ("cpsid i" ::: "memory");
    *k = keys;
    *h = hits;
    hits = 0;
    __asm volatile ("cpsie i" ::: "memory");
    for (int i = 0; i < 4; i++) pa[i] = psg_att[i];
}

/* Sound output, see snd.h. */
#include "snd.h"
#include "hw.h"

#define RING_SIZE   64u             /* 4.1 ms at 15.625 kHz */
#define RING_MASK   (RING_SIZE - 1u)
#define Q_SIZE      128u            /* timed chip writes (> FM_MAX_WRITES + a burst) */
#define Q_MASK      (Q_SIZE - 1u)
#define IDX_MASK    0x7FFFu         /* sample numbers are kept modulo 2^15 */

static uint32_t ring[RING_SIZE];
static volatile uint32_t ring_rd, ring_wr;  /* rd: SysTick, wr: PendSV */
static uint32_t queue[Q_SIZE];              /* (sample << 17) | command */
static volatile uint32_t q_rd, q_wr;        /* rd: SysTick, wr: PendSV / main */
static volatile uint32_t play_idx;          /* samples sent to the FPGA */
static uint32_t render_idx;                 /* sample being rendered */
static volatile int enabled;
static snd_render_fn render;
static uint32_t ctrl_bits = OPM_CTRL_PSG(16);
static uint8_t shadow[256];
static uint8_t shadow_ok[32];

/* Overload guard: when the renderer has been busy at every tick for
 * BUSY_TICKS ticks (16 ms), it pauses for YIELD_TICKS (1 ms) so the main loop
 * (keys, SD, display) still runs; the sound then breaks up instead of
 * everything else. (32/8 ticks fired at a normal 75 % load and caused
 * underruns.) */
#define BUSY_TICKS  250u
#define YIELD_TICKS 16u
static volatile uint8_t in_render, busy, yield;


static inline void irq_off(void) { __asm volatile ("cpsid i" ::: "memory"); }
static inline void irq_on(void)  { __asm volatile ("cpsie i" ::: "memory"); }

int snd_init(void)
{
    if (OPM_ID != OPM_ID_VALUE)
        return -1;
    snd_stop();
    return 0;
}

void snd_ctrl(uint32_t mask, uint32_t bits)
{
    irq_off();
    ctrl_bits = (ctrl_bits & ~mask) | (bits & mask);
    OPM_CTRL = ctrl_bits;
    irq_on();
}

static inline uint32_t ring_free(void)
{
    return (ring_rd - ring_wr - 1u) & RING_MASK;
}

/*------------------------------------------------------------------------
 * queue
 *----------------------------------------------------------------------*/
uint32_t snd_q_free(void)
{
    return (q_rd - q_wr - 1u) & Q_MASK;
}

static void q_put(uint32_t cmd)
{
    uint32_t w = q_wr;
    if (((q_rd - w - 1u) & Q_MASK) == 0u)
        return;                     /* full: the renderer checks snd_q_free() first */
    queue[w] = ((render_idx & IDX_MASK) << 17) | cmd;
    q_wr = (w + 1u) & Q_MASK;
}

void snd_opm_force(int reg, int data)
{
    reg &= 0xFF;
    data &= 0xFF;
    shadow[reg] = (uint8_t)data;
    shadow_ok[reg >> 3] |= (uint8_t)(1u << (reg & 7));
    q_put(((uint32_t)reg << 8) | (uint32_t)data);
}

void snd_opm(int reg, int data)
{
    reg &= 0xFF;
    if (reg >= 0x20 && (shadow_ok[reg >> 3] & (1u << (reg & 7))) && shadow[reg] == (uint8_t)data)
        return;
    snd_opm_force(reg, data);
}

void snd_psg(int data)
{
    q_put(OPM_PSG | ((uint32_t)data & 0xFFu));
}

int snd_opm_shadow(int reg)
{
    return shadow[reg & 0xFF];
}

/*------------------------------------------------------------------------
 * direct writes (renderer off)
 *----------------------------------------------------------------------*/
static void fifo_put(uint32_t cmd)
{
    while (OPM_STATUS & OPM_ST_FULL)
        ;
    OPM_FIFO = cmd;
}

void snd_opm_now(int reg, int data)
{
    reg &= 0xFF;
    shadow[reg] = (uint8_t)data;
    shadow_ok[reg >> 3] |= (uint8_t)(1u << (reg & 7));
    fifo_put(((uint32_t)reg << 8) | ((uint32_t)data & 0xFFu));
}

void snd_psg_now(int data)
{
    fifo_put(OPM_PSG | ((uint32_t)data & 0xFFu));
}

void snd_flush(void)
{
    while (!(OPM_STATUS & OPM_ST_DONE))
        ;
}

/*------------------------------------------------------------------------
 * control
 *----------------------------------------------------------------------*/
void snd_stop(void)
{
    enabled = 0;
    __asm volatile ("dsb\n isb" ::: "memory");   /* a pending PendSV runs before we go on */
    irq_off();
    ring_rd = ring_wr = 0;
    q_rd = q_wr = 0;
    play_idx = render_idx = 0;
    irq_on();
    /* reset of both chips (IC), at least 64 phiM cycles (stretched by the FPGA) */
    snd_ctrl(OPM_CTRL_IC, OPM_CTRL_IC);
    for (volatile int i = 0; i < 100; i++)
        ;
    snd_ctrl(OPM_CTRL_IC, 0);
    while (OPM_STATUS & OPM_ST_RESET)
        ;
    for (int i = 0; i < 32; i++)
        shadow_ok[i] = 0;
}

void snd_start(snd_render_fn fn)
{
    render = fn;
    __asm volatile ("dsb" ::: "memory");
    enabled = 1;
    SCB_ICSR = SCB_ICSR_PENDSVSET;
}

void snd_hold(int on)
{
    enabled = !on;
    __asm volatile ("dsb\n isb" ::: "memory");
    if (!on)
        SCB_ICSR = SCB_ICSR_PENDSVSET;
}

int snd_idle(void)
{
    return ring_rd == ring_wr && q_rd == q_wr && (OPM_STATUS & OPM_ST_DONE);
}

static uint32_t ur_last, ur_mark;

uint32_t snd_underruns(void)
{
    uint32_t now = (PCM_STATUS >> 8) & 0xFFu;
    uint32_t d = (now - ur_last) & 0xFFu;
    ur_last = now;
    return d;
}

void snd_underruns_mark(void)
{
    ur_mark = (PCM_STATUS >> 8) & 0xFFu;
}

uint32_t snd_underruns_marked(void)
{
    return (ur_mark - ur_last) & 0xFFu;
}

/*------------------------------------------------------------------------
 * PendSV: render while the ring has room
 *----------------------------------------------------------------------*/
__attribute__((section(".ramfunc"), noinline))     /* SRAM: flash fetch is slow */
void PendSV_Handler(void)
{
    in_render = 1;
    while (enabled && ring_free() && !yield) {
        int32_t l, r;
        if (!render(&l, &r))
            break;                      /* end of the song: let the ring drain */
        if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
        if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
        uint32_t w = ring_wr;
        ring[w] = ((uint32_t)r << 16) | ((uint32_t)l & 0xFFFFu);
        ring_wr = (w + 1u) & RING_MASK;
        render_idx++;
    }
    in_render = 0;
}

/*------------------------------------------------------------------------
 * SysTick: PCM to the FPGA, then the writes that are due
 *----------------------------------------------------------------------*/
void snd_isr(void)
{
    uint32_t rd = ring_rd, wr = ring_wr;
    if (rd != wr) {
        uint32_t lvl = PCM_STATUS & 7u;
        uint32_t p = play_idx;
        while (lvl < PCM_FIFO_DEPTH && rd != wr) {
            PCM_DATA = ring[rd];
            rd = (rd + 1u) & RING_MASK;
            lvl++;
            p++;
        }
        ring_rd = rd;
        play_idx = p;
    }
    /* writes stamped with a sample up to the one now going out (due <= play_idx).
     * '<=' matters: when the renderer is blocked by a full queue on sample k,
     * the ring drains until play_idx = k, so its writes are released. */
    uint32_t qr = q_rd;
    while (qr != q_wr && !(OPM_STATUS & OPM_ST_FULL)) {
        uint32_t e = queue[qr];
        uint32_t d = ((e >> 17) - play_idx) & IDX_MASK;
        if (d != 0u && d < 0x4000u)
            break;                      /* not yet */
        OPM_FIFO = e & 0x1FFFFu;
        qr = (qr + 1u) & Q_MASK;
    }
    q_rd = qr;
    if (in_render) {                    /* SysTick interrupted the renderer */
        if (++busy >= BUSY_TICKS) {
            busy = 0;
            yield = YIELD_TICKS;
        }
    } else {
        busy = 0;
    }
    if (yield) {
        yield--;
        return;
    }
    if (enabled && ring_free() >= 16u)
        SCB_ICSR = SCB_ICSR_PENDSVSET;
}

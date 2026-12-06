#include "timer.h"
#include "hw.h"
#include "encoder.h"
#include "vgm.h"

/* SysTick runs at 8 kHz (125 us per tick): it samples the rotary encoder,
 * pends the VGM player (PendSV) when the sound FIFO needs data and derives
 * the millisecond counter. */
#define TICK_HZ         8000u
#define TICK_US         (1000000u / TICK_HZ)        /* 125 */
#define TICK_CYCLES     (SYSCLK_HZ / TICK_HZ)       /* 4500 */

static volatile uint32_t ms_ticks;
static volatile uint32_t sys_ticks;
static uint32_t us_acc;
static int dwt_ok;

void SysTick_Handler(void)
{
    sys_ticks++;
    us_acc += TICK_US;
    if (us_acc >= 1000u) {
        us_acc -= 1000u;
        ms_ticks++;
    }
    vgm_isr();
    enc_isr(SND_STATUS);
}

void timer_init(void)
{
    /* PendSV (VGM player) lowest, SysTick highest */
    SCB_SHPR3 = (SCB_SHPR3 & 0x0000FFFFu) | (0x00u << 24) | (0xFFu << 16);
    SYST_RVR = TICK_CYCLES - 1u;
    SYST_CVR = 0;
    SYST_CSR = 7;       /* core clock, interrupt, enable */

    /* DWT cycle counter, if the core has one */
    DEMCR |= 1u << 24;                  /* TRCENA */
    if (!(DWT_CTRL & (1u << 25))) {     /* NOCYCCNT == 0 */
        DWT_CYCCNT = 0;
        DWT_CTRL |= 1u;
        uint32_t c = DWT_CYCCNT;
        delay_cycles(10);
        dwt_ok = DWT_CYCCNT != c;
    }
}

uint32_t millis(void)
{
    return ms_ticks;
}

void delay_ms(uint32_t ms)
{
    uint32_t t0 = ms_ticks;
    while ((uint32_t)(ms_ticks - t0) < ms)
        ;
}

void delay_cycles(uint32_t n)
{
    while (n--)
        __asm volatile ("nop");
}

uint32_t cycles_now(void)
{
    if (dwt_ok)
        return DWT_CYCCNT;
    uint32_t t, v;
    do {
        t = sys_ticks;
        v = SYST_CVR;
    } while (t != sys_ticks || v == 0u);    /* v == 0: reload may be pending */
    return t * TICK_CYCLES + (TICK_CYCLES - 1u - v);
}

int cycles_source_dwt(void)
{
    return dwt_ok;
}

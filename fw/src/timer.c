#include "timer.h"
#include "hw.h"
#include "encoder.h"
#include "snd.h"

/* SysTick runs at the PCM rate (15.625 kHz = 36 MHz / 2304, 64 us per tick):
 * it feeds the FPGA PCM FIFO, releases the timed OPM/PSG writes, samples the
 * rotary encoder and derives the millisecond counter. */
#define TICK_US         64u
#define TICK_CYCLES     (SYSCLK_HZ / PCM_RATE)      /* 2304 */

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
    snd_isr();
    enc_isr(OPM_STATUS);
}

void timer_init(void)
{
    /* PendSV (VGM renderer) lowest, SysTick highest */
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

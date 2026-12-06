#ifndef TIMER_H
#define TIMER_H

#include <stdint.h>

void     timer_init(void);          /* SysTick at 15.625 kHz (PCM rate), ms counter derived */
uint32_t millis(void);
void     delay_ms(uint32_t ms);
void     delay_cycles(uint32_t n);  /* rough busy loop, ~4 CPU cycles per count */
uint32_t cycles_now(void);          /* CPU cycle counter (DWT, else SysTick based) */
int      cycles_source_dwt(void);   /* 1 if cycles_now() uses DWT_CYCCNT */

#endif

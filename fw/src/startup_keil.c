/* Vector table and reset handler for Arm Compiler 6 (Keil MDK).
 * __main (C library) performs scatter-loading (.data copy / .bss clear) and
 * then calls main(). The stack comes from the ARM_LIB_STACK region in
 * keil/gw1nsr4c.sct. (src/startup.c + link.ld are the GCC equivalents.) */
#include <stdint.h>

extern void __main(void);
extern uint32_t Image$$ARM_LIB_STACK$$ZI$$Limit;

void Reset_Handler(void);
void SysTick_Handler(void);
void PendSV_Handler(void);

void Reset_Handler(void)
{
    __main();
    for (;;)
        ;
}

static void Default_Handler(void)
{
    for (;;)
        ;
}

typedef void (*vector_t)(void);

__attribute__((section("RESET"), used))
const vector_t __Vectors[16] = {
    (vector_t)&Image$$ARM_LIB_STACK$$ZI$$Limit,
    Reset_Handler,
    Default_Handler,    /* NMI */
    Default_Handler,    /* HardFault */
    Default_Handler,    /* MemManage */
    Default_Handler,    /* BusFault */
    Default_Handler,    /* UsageFault */
    0, 0, 0, 0,
    Default_Handler,    /* SVCall */
    Default_Handler,    /* DebugMon */
    0,
    PendSV_Handler,     /* PendSV: PCM rendering (src/pcm.c) */
    SysTick_Handler,    /* SysTick */
};

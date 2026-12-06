#ifndef ENCODER_H
#define ENCODER_H

#include <stdint.h>

/* Rotary encoder on the external switch inputs SW1 (A) and SW2 (B), common
 * pin to GND (the FPGA pins have pull-ups, so the rest position reads 1,1).
 * Decoded in the SysTick interrupt (every 64 us) with a quadrature state
 * table: contact bounce between two neighbouring states cancels out. */

void    enc_isr(uint32_t status);   /* called from SysTick_Handler */
int32_t enc_read(void);                 /* detents since the last call, + = clockwise */

#endif

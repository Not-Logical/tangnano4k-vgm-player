/* Rotary encoder decoder, see encoder.h. */
#include "encoder.h"
#include "hw.h"

/* 1: one detent = one full quadrature cycle (EC11 and most 20-detent parts).
 * 2: one detent = half a cycle (rests at both 0,0 and 1,1). */
#ifndef ENC_DETENT_HALF
#define ENC_DETENT_HALF 0
#endif
/* Swap the direction if turning clockwise goes to the previous song. */
#ifndef ENC_REVERSE
#define ENC_REVERSE 0
#endif

#define ENC_A   OPM_ST_SW(0)    /* SW1, pin 13 */
#define ENC_B   OPM_ST_SW(1)    /* SW2, pin 16 */

/* index = (previous AB << 2) | current AB, value = quarter step (0 = none/invalid) */
static const int8_t qtab[16] = {
     0, -1, +1,  0,
    +1,  0,  0, -1,
    -1,  0,  0, +1,
     0, +1, -1,  0,
};

static uint8_t prev_ab = 3;
static int8_t  quarter;
static volatile int32_t detents;

void enc_isr(uint32_t st)
{
    /* status bits are 1 = pressed (pin low); convert back to pin levels */
    uint32_t ab = ((st & ENC_A) ? 0u : 2u) | ((st & ENC_B) ? 0u : 1u);
    if (ab == prev_ab)
        return;
    quarter += qtab[(prev_ab << 2) | ab];
    prev_ab = (uint8_t)ab;

    int rest = (ab == 3u) || (ENC_DETENT_HALF && ab == 0u);
    if (rest) {
        int need = ENC_DETENT_HALF ? 2 : 3;     /* tolerate one missed quarter */
        if (quarter >= need)       detents += ENC_REVERSE ? -1 : 1;
        else if (quarter <= -need) detents += ENC_REVERSE ? 1 : -1;
        quarter = 0;
    }
}

int32_t enc_read(void)
{
    __asm volatile ("cpsid i" ::: "memory");
    int32_t d = detents;
    detents = 0;
    __asm volatile ("cpsie i" ::: "memory");
    return d;
}

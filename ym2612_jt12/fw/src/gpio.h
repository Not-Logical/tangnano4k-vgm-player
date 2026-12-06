#ifndef GPIO_H
#define GPIO_H

#include <stdint.h>
#include "hw.h"

/* CMSDK AHB GPIO masked access: a write to LB_MASKED[mask] / UB_MASKED[mask]
 * changes only the bits set in mask, in a single bus write (no read-modify-write).
 * Write data uses bits [7:0] for the lower byte and [15:8] for the upper byte. */
#define GPIO0_LB_MASKED(m)  REG32(GPIO0_BASE + 0x400u + (((m) & 0xFFu) << 2))
#define GPIO0_UB_MASKED(m)  REG32(GPIO0_BASE + 0x800u + ((((m) >> 8) & 0xFFu) << 2))

static inline void gpio_write(uint32_t mask, uint32_t val)
{
    if (mask & 0x00FFu)
        GPIO0_LB_MASKED(mask) = val;
    if (mask & 0xFF00u)
        GPIO0_UB_MASKED(mask) = val;
}

static inline uint32_t gpio_read(void)
{
    return GPIO0_DATA;
}

#endif

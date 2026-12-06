#ifndef FONT6X8_H
#define FONT6X8_H

#include <stdint.h>

/* ASCII 0x20..0x7F, 6 columns per glyph, LSB = top pixel. */
extern const uint8_t font6x8[96][6];

#endif

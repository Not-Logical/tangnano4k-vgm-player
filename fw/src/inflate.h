#ifndef INFLATE_H
#define INFLATE_H

#include <stdint.h>

/* Small resumable inflate (RFC 1951) for .vgz songs. The output goes
 * straight to the HyperRAM from address 0; back-references are read back
 * from there, so no 32 KB window is needed in the 8 KB SRAM. The decoder
 * stops between symbols, so a song can be unpacked a piece at a time while
 * it already plays. RAM: about 0.8 KB, plus ~0.5 KB of stack while a block
 * header is read. */

void     infl_init(int (*in)(void), uint32_t max_out);  /* in(): next input byte, -1 = error */
int      infl_run(uint32_t until);  /* unpack until infl_out() >= until: 1 = more to come,
                                       0 = end of the stream, -1 = bad data / read error */
uint32_t infl_out(void);            /* bytes in the HyperRAM */

#endif

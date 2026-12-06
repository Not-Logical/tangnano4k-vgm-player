#ifndef FM_H
#define FM_H

#include <stdint.h>

/* Chip layer of the VGM player, on top of snd.c (YM2151 + SN76489 + PCM).
 *
 * YM2151 songs: writes go to the IKAOPM as they are; if the song's clock is
 * not 4 MHz (the IKAOPM's clock), key codes are transposed to keep the pitch.
 *
 * YM2612 songs: every write is translated to the YM2151 (6 of its 8
 * channels). Both chips have the same operator structure and algorithms;
 * the translation maps the operator registers, turns F-number/block into
 * key code/key fraction, converts pan, LFO frequency and sensitivities.
 * Not translated: SSG-EG, channel 3 special mode (per-operator frequency),
 * timers / CSM. The YM2151 runs at 62.5 kHz against the YM2612's 53.3 kHz,
 * so envelopes run about 17 % faster. The DAC (channel 6) is played by the
 * PCM path in vgm.c; fm_dac_*() report its state.
 *
 * Fade-out: fm_fade() adds attenuation to the carrier TLs and PSG volumes. */

#define FM_MAX_WRITES   48      /* queue entries an fm_* call may need (fm_fade: 36) */

void fm_init(uint32_t ym2612_clock, uint32_t ym2151_clock);   /* after snd_stop(), renderer off */

void fm_ym2612(int port, int reg, int data);
void fm_ym2151(int reg, int data);
void fm_psg(int data);
void fm_fade(int att);          /* 0 = off .. 127, in 0.75 dB steps */

int  fm_dac_on(void);           /* YM2612 DAC enabled (register 0x2B) */
int  fm_dac_pan(void);          /* bit 0 = left, bit 1 = right */

/* level meter: key-on bits of the 8 YM2151 channels, key-ons since the last
 * call, PSG attenuation 0..15 of tone 1-3 and noise */
void fm_meter(uint32_t *keys, uint32_t *hits, uint8_t *psg_att);

#endif

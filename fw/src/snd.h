#ifndef SND_H
#define SND_H

#include <stdint.h>

/* Sound output: YM2151 (IKAOPM) + SN76489 (jt89) through the FPGA write FIFO,
 * PCM (15.625 kHz stereo) through the FPGA PCM FIFO.
 *
 * A renderer function (the VGM player) runs in the PendSV handler and makes
 * one PCM sample per call. Chip writes it issues meanwhile are not sent at
 * once: they go into a RAM queue stamped with the number of the PCM sample
 * being rendered, and the SysTick handler sends them when that sample goes
 * out to the FPGA. So FM, PSG and PCM stay in step although the renderer
 * works up to 8 ms (the PCM ring) ahead of the DAC. */


/* returns 1 when it produced a sample (*l, *r), 0 when it must wait (queue full) */
typedef int (*snd_render_fn)(int32_t *l, int32_t *r);

int  snd_init(void);                    /* 0 if the FPGA bridge (OPM2) answers */
void snd_ctrl(uint32_t mask, uint32_t bits);   /* OPM_CTRL bits (LED, mute, attenuation, PSG gain) */

void snd_start(snd_render_fn fn);       /* renderer on (the queue must be empty) */
void snd_stop(void);                    /* renderer off, queue and ring dropped, chips reset */
void snd_hold(int on);                  /* pause: renderer off, ring and queue kept */
int  snd_idle(void);                    /* ring and queue empty, FPGA FIFO done */
void     snd_underruns_mark(void);      /* remember the counter (end of a song) */
uint32_t snd_underruns_marked(void);    /* underruns from the last snd_underruns() to the mark */
uint32_t snd_underruns(void);           /* FPGA PCM FIFO underruns since the last call (mod 256) */

/* from the renderer (PendSV) */
uint32_t snd_q_free(void);
void snd_opm(int reg, int data);        /* skipped if unchanged (regs >= 0x20) */
void snd_opm_force(int reg, int data);
void snd_psg(int data);
int  snd_opm_shadow(int reg);           /* last value queued */

/* direct writes while the renderer is off (wait for FIFO space) */
void snd_opm_now(int reg, int data);
void snd_psg_now(int data);
void snd_flush(void);                   /* wait until the FPGA has sent everything */

void snd_isr(void);                     /* SysTick, at PCM_RATE */

#endif

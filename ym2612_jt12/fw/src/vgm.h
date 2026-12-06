#ifndef VGM_H
#define VGM_H

#include <stdint.h>

/* VGM player for the FPGA YM2612 (jt12) + SN76489 (jt89).
 *
 * vgm_open() reads the header and the GD3 tag and starts copying the file to
 * the HyperRAM (address 0); vgm_load_more(), called from the main loop,
 * continues the copy while the song already plays. The player runs in the
 * PendSV handler: it turns the VGM commands into the FPGA's timed command
 * stream (register writes + waits in 1/44100 s), keeping about 0.1 s queued.
 * The FPGA replays the stream with exact timing, so interrupt latency on the
 * M3 does not affect the music. If the player catches up with the copy, the
 * music simply waits for the data.
 *
 * Supported: YM2612 (0x52/0x53), SN76489 (0x50), waits, YM2612 PCM data
 * blocks (0x67 type 0x00) with 0x8n and 0xE0, DAC stream control (0x90-0x95)
 * for the YM2612. Commands of other chips are skipped. Loops: the loop is
 * played VGM_MAX_LOOPS times, then the song fades out over VGM_FADE_MS.
 * Only uncompressed .vgm files: .vgz (gzip) must be unpacked first
 * (tools/unvgz.js). */

#define VGM_MAX_LOOPS   2
#define VGM_FADE_MS     5000u

enum vgm_err {
    VGM_OK = 0,
    VGM_ERR_OPEN,       /* f_open failed */
    VGM_ERR_IO,         /* read error on the card */
    VGM_ERR_FORMAT,     /* not a VGM file */
    VGM_ERR_GZIP,       /* .vgz: gzip-compressed */
    VGM_ERR_SIZE,       /* larger than VGM_HRAM_MAX */
    VGM_ERR_NOCHIP,     /* uses neither the YM2612 nor the SN76489 */
};

int  vgm_init(void);                    /* checks the FPGA bridge; 0 = OK */
int  vgm_table_load(void);              /* /UNI2SJIS.TBL -> HyperRAM; 0 = OK (Japanese GD3 titles) */

int  vgm_open(const char *path);        /* returns enum vgm_err; the song does not play yet */
void vgm_start(void);                   /* reset the chips and start playing */
void vgm_close(void);                   /* stop at once: chips reset, queue dropped */
int  vgm_load_more(void);               /* main loop: 1 = still loading, 0 = done, < 0 = read error */
uint32_t vgm_loaded_pct(void);
void vgm_pause(int on);                 /* freezes the stream time and mutes */

int  vgm_ended(void);                   /* end of data (or fade-out) reached and everything played */
uint32_t vgm_position_ms(void);         /* stream time played */
uint32_t vgm_length_ms(void);           /* expected length incl. loops and fade (0 = unknown) */
int  vgm_loop_count(void);              /* loops completed */
int  vgm_has_loop(void);
uint32_t vgm_stalls(void);              /* times the player waited for the card */

/* header information */
uint32_t vgm_version(void);             /* BCD, e.g. 0x171 */
uint32_t vgm_ym2612_clock(void);
uint32_t vgm_sn76489_clock(void);
int  vgm_other_chips(void);             /* 1 if the header names chips this player lacks */

/* GD3 tag */
uint32_t vgm_title_len(void);           /* Shift_JIS title (Japanese if available), 0 = none */
int  vgm_title_byte(uint32_t k);
const char *vgm_title_ascii(void);      /* English title, printable ASCII */
const char *vgm_game_ascii(void);       /* English game name */

/* level meter: 11 slots (FM 1-6, DAC, PSG 1-3, noise), 0..8; FM slots
 * report key-on hits since the previous call in *hits (bit per slot) */
#define VGM_METER_SLOTS 11
void vgm_meter(uint8_t *lvl, uint32_t *keys, uint32_t *hits);

void vgm_isr(void);                     /* SysTick: pends the player, steps the fade */

/* sound bridge control bits shared with main.c (LED, attenuation, PSG gain) */
void snd_ctrl(uint32_t mask, uint32_t bits);

#endif

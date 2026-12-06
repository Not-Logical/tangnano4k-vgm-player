#ifndef VGM_H
#define VGM_H

#include <stdint.h>

/* VGM player for the FPGA YM2151 (IKAOPM) + SN76489 (jt89) + PCM.
 *
 * Plays YM2151 songs (X68000, arcade; with the X68000's OKIM6258 ADPCM) and
 * YM2612 + SN76489 songs (Mega Drive / Genesis): the YM2612 is translated to
 * the YM2151 (fm.c); its DAC and the OKIM6258 (decoded here) go to the PCM
 * path. vgm_open() reads the header and the GD3 tag and
 * starts copying the file to the HyperRAM; vgm_load_more(), called from the
 * main loop, continues the copy while the song already plays (if the player
 * catches up, the music waits for the data).
 *
 * The player is the PCM renderer of snd.c (PendSV): for every 15.625 kHz
 * output sample it runs the VGM commands that fall into that sample. Time is
 * counted in units of 1/(44100 * 15625) s, so VGM waits and PCM samples are
 * both whole numbers. The DAC value is averaged over each output sample.
 *
 * Supported commands: YM2612 (0x52/0x53), YM2151 (0x54), SN76489 (0x50),
 * OKIM6258 (0xB7), SegaPCM (0xC0, ROM blocks 0x80), YM2203 / YM2608 FM (0x55-0x57), waits, PCM data blocks (0x67 type 0x00 YM2612, 0x04
 * OKIM6258) with 0x8n / 0xE0, DAC stream control 0x90-0x95 for the YM2612
 * and the OKIM6258. Other chips are skipped. Loops: the loop
 * is played VGM_MAX_LOOPS times, then the song fades out over VGM_FADE_MS.
 * .vgz files are unpacked while loading (inflate.c); their GD3 tag is at
 * the end, so the title is only there when vgm_load_more() returned 0. */

#define VGM_MAX_LOOPS   2
#define VGM_FADE_MS     5000u

enum vgm_err {
    VGM_OK = 0,
    VGM_ERR_OPEN,       /* f_open failed */
    VGM_ERR_IO,         /* read error on the card */
    VGM_ERR_FORMAT,     /* not a VGM file */
    VGM_ERR_GZIP,       /* .vgz: broken gzip / deflate data */
    VGM_ERR_SIZE,       /* larger than VGM_HRAM_MAX */
    VGM_ERR_NOCHIP,     /* uses none of YM2151 / YM2612 / SN76489 / OKIM6258 / SegaPCM */
};

int  vgm_table_load(void);              /* /UNI2SJIS.TBL -> HyperRAM; 0 = OK (Japanese GD3 titles) */

int  vgm_open(const char *path);        /* returns enum vgm_err; the song does not play yet */
void vgm_start(void);                   /* reset the chips and start playing */
void vgm_close(void);                   /* stop at once */
int  vgm_load_more(void);               /* main loop: 1 = still loading, 0 = done, < 0 = read error */
uint32_t vgm_loaded_pct(void);
void vgm_pause(int on);

int  vgm_ended(void);                   /* end of data (or fade-out) reached and everything played */
uint32_t vgm_position_ms(void);
uint32_t vgm_length_ms(void);           /* expected length incl. loops and fade */
int  vgm_loop_count(void);
int  vgm_has_loop(void);
uint32_t vgm_stalls(void);              /* times the player waited for the card during the song */
uint32_t vgm_start_waits(void);         /* waits before the first sample (PCM data at the file start) */

/* header information */
uint32_t vgm_version(void);             /* BCD, e.g. 0x171 */
uint32_t vgm_ym2151_clock(void);
uint32_t vgm_ym2612_clock(void);
uint32_t vgm_sn76489_clock(void);
uint32_t vgm_okim6258_clock(void);
uint32_t vgm_segapcm_clock(void);
uint32_t vgm_ym2608_clock(void);
uint32_t vgm_ym2203_clock(void);        /* FM + SSG (on the SN76489) played */        /* FM + SSG played, rhythm / ADPCM not */
int  vgm_other_chips(void);             /* header offset of the first chip this player lacks, 0 = none */
int  vgm_compressed(void);              /* 1 = .vgz */

/* GD3 tag */
uint32_t vgm_title_len(void);           /* Shift_JIS title (Japanese if available), 0 = none */
int  vgm_title_byte(uint32_t k);
const char *vgm_title_ascii(void);
const char *vgm_game_ascii(void);

/* level meter: 13 slots (FM 1-8, PCM = YM2612 DAC / ADPCM, PSG tone 1-3, noise),
 * 0..8; FM slots report key-on hits since the previous call in *hits */
#define VGM_METER_SLOTS 13
void vgm_meter(uint8_t *lvl, uint32_t *keys, uint32_t *hits);

#endif

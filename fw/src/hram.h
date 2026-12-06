#ifndef HRAM_H
#define HRAM_H

/* In-package 64 Mbit (8 MB) HyperRAM of the GW1NSR-4C, through the FPGA
 * controller fpga/rtl/hram_ctrl.v (4 bytes per bus access, ~1 us each).
 *
 * The address register is shared with the VGM player, which reads the song
 * from the PendSV handler: while a song plays the main loop must use the
 * _safe variants (interrupts off for the transfer; keep them short). */

#include <stdint.h>

#define HRAM_SIZE   (8u * 1024u * 1024u)

/* Memory map: the playing VGM file from address 0, tables at the top. */
/* 16-pixel Shift_JIS font (FONT16.FNT, 286864 bytes) */
#define FONT_HRAM_MAX   (512u * 1024u)
#define FONT_HRAM_BASE  (HRAM_SIZE - FONT_HRAM_MAX)
/* Unicode -> Shift_JIS table (UNI2SJIS.TBL, 65536 x 2 bytes) for GD3 titles */
#define U2S_HRAM_MAX    (128u * 1024u)
#define U2S_HRAM_BASE   (FONT_HRAM_BASE - U2S_HRAM_MAX)
/* item list of the folder on the selection screen (main.c) */
#define DIR_HRAM_MAX    (64u * 1024u)
#define DIR_HRAM_BASE   (U2S_HRAM_BASE - DIR_HRAM_MAX)
/* the VGM file may use everything below DIR_HRAM_BASE (7.3 MB) */
#define VGM_HRAM_MAX    DIR_HRAM_BASE

int  hram_init(void);           /* reset + write latency calibration; 0 = OK */
void hram_read(uint32_t addr, void *buf, uint32_t len);
void hram_write(uint32_t addr, const void *buf, uint32_t len);
uint32_t hram_test(uint32_t len);   /* pattern test of the first len bytes; returns errors */
void hram_read_safe(uint32_t addr, void *buf, uint32_t len);
void hram_write_safe(uint32_t addr, const void *buf, uint32_t len);

#endif

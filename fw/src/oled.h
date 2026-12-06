#ifndef OLED_H
#define OLED_H

#include <stdint.h>

/* SH1106 128x64 OLED over I2C, text mode without a frame buffer:
 * 8 text rows (one per 8-pixel page) x 21 columns of a 6x8 font. */
#define OLED_COLS   21
#define OLED_ROWS   8

int  oled_init(void);                                   /* 0 = display ACKed */
void oled_clear(void);
void oled_puts(int col, int row, const char *s);        /* clipped at the right edge */
void oled_puts_inv(int col, int row, const char *s);    /* inverted (cursor/selection) */
void oled_clear_row(int row);                           /* = oled_line(row, "") */
/* Whole text row in one transfer (no blank phase, so no flicker), padded
 * with blanks; skipped when the row already shows the same text. */
void oled_line(int row, const char *s);
void oled_contrast(uint8_t level);
void oled_power(int on);
int  oled_present(void);                                /* 1 if found at init and still answering */
void oled_draw_cols(int x, int row, const uint8_t *cols, int n);  /* raw columns, LSB = top */
/* one 128-column row, shared scratch for whoever draws raw rows (main loop only) */
extern uint8_t oled_rowbuf[128];

#endif

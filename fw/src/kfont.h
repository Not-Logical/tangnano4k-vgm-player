#ifndef KFONT_H
#define KFONT_H

/* Shift_JIS text on the OLED with a 16-pixel font (Shinonome). The font
 * file FONT16.FNT (made by tools/gen_font16.js) is copied from the card root
 * to the HyperRAM at boot; glyphs are fetched from there when drawing.
 * Full-width characters are 16 px wide, half-width (ASCII, kana) 8 px; one
 * line of text covers two OLED rows (pages). */

#include <stdint.h>

#define KFONT_VIEW_PX   126     /* not 128: an SSD1306 wraps columns past 127 (OLED_COL_OFFSET 2) to the left edge */

int  kfont_load(void (*progress)(uint32_t pct));  /* 0 = font loaded, -1 = no file, < -1 = bad file;
                                                    progress (may be 0) gets 0..100 % while copying */
int  kfont_ok(void);

/* Width in pixels of text[0..len) (read through get). */
uint32_t kfont_width(uint32_t len, int (*get)(uint32_t));

/* Draws the 128-pixel window of text[0..len) that starts at pixel x0 on
 * OLED rows row and row + 1 (the rest of the window is cleared). */
void kfont_draw(int row, uint32_t x0, uint32_t len, int (*get)(uint32_t));

#endif

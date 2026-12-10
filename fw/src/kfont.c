/* 16-pixel Shift_JIS font from the HyperRAM, see kfont.h. */
#include "kfont.h"
#include "hram.h"
#include "oled.h"
#include "ff.h"

#define FNT_SIZE        286864u
#define FNT_FULL_OFS    16u
#define FNT_HALF_OFS    (16u + 94u * 94u * 32u)

static int loaded;

int kfont_load(void (*progress)(uint32_t pct))
{
    static FIL f;
    uint8_t tmp[64];
    uint32_t a = 0, shown = 101u;

    loaded = 0;
    if (f_open(&f, "/FONT16.FNT", FA_READ) != FR_OK)
        return -1;
    if ((uint32_t)f_size(&f) != FNT_SIZE || FNT_SIZE > FONT_HRAM_MAX) {
        f_close(&f);
        return -2;
    }
    while (a < FNT_SIZE) {
        UINT br = 0;
        if (f_read(&f, tmp, sizeof tmp, &br) != FR_OK || br == 0) {
            f_close(&f);
            return -3;
        }
        if (a == 0 && (tmp[0] != 'K' || tmp[1] != 'F' || tmp[2] != '1' || tmp[3] != '6')) {
            f_close(&f);
            return -2;
        }
        hram_write_safe(FONT_HRAM_BASE + a, tmp, br);
        a += br;
        if (progress) {
            uint32_t pct = a * 100u / FNT_SIZE;     /* a <= 286864: no overflow */
            if (pct != shown) {
                shown = pct;
                progress(pct);
            }
        }
    }
    f_close(&f);
    loaded = 1;
    return 0;
}

int kfont_ok(void)
{
    return loaded;
}

static int is_lead(int c)
{
    return (c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC);
}

static int is_half(int c)
{
    return (c >= 0x20 && c <= 0x7E) || (c >= 0xA1 && c <= 0xDF);
}

/* Glyph of the character at k: returns its width (0 = skipped), the bytes
 * it takes and the HyperRAM address of its upper-page columns. */
static int glyph_at(uint32_t k, uint32_t len, int (*get)(uint32_t), int *bytes, uint32_t *addr)
{
    int c = get(k);
    *bytes = 1;
    *addr = 0;
    if (is_lead(c) && k + 1 < len) {
        int c1 = c, c2 = get(k + 1);
        *bytes = 2;
        if (c1 >= 0xE0)
            c1 -= 0x40;
        uint32_t r = (uint32_t)(c1 - 0x81) * 2u, t;
        if (c2 >= 0x9F) {
            r += 1u;
            t = (uint32_t)(c2 - 0x9F);
        } else {
            t = (uint32_t)(c2 - 0x40);
            if (c2 >= 0x80) t--;
        }
        if (r < 94u && t < 94u && c2 >= 0x40)
            *addr = FONT_HRAM_BASE + FNT_FULL_OFS + (r * 94u + t) * 32u;
        return 16;                  /* unknown codes stay blank */
    }
    if (c == '\t')
        c = ' ';
    if (!is_half(c))
        return 0;                   /* control codes and stray bytes */
    *addr = FONT_HRAM_BASE + FNT_HALF_OFS + (uint32_t)c * 16u;
    return 8;
}

uint32_t kfont_width(uint32_t len, int (*get)(uint32_t))
{
    uint32_t x = 0, k = 0, a;
    int b;
    while (k < len) {
        x += (uint32_t)glyph_at(k, len, get, &b, &a);
        k += (uint32_t)b;
    }
    return x;
}

void kfont_draw(int row, uint32_t x0, uint32_t len, int (*get)(uint32_t))
{
    uint8_t *line = oled_rowbuf;   /* 128 bytes, KFONT_VIEW_PX used */
    uint8_t g[16];

    for (uint32_t page = 0; page < 2; page++) {
        uint32_t x = 0, k = 0, a;
        int b;
        for (int i = 0; i < KFONT_VIEW_PX; i++)
            line[i] = 0;
        while (k < len && x < x0 + KFONT_VIEW_PX) {
            int w = glyph_at(k, len, get, &b, &a);
            k += (uint32_t)b;
            if (w && a && x + (uint32_t)w > x0) {
                hram_read_safe(a + page * (uint32_t)w, g, (uint32_t)w);   /* one page */
                for (int i = 0; i < w; i++) {
                    int32_t px = (int32_t)(x + (uint32_t)i) - (int32_t)x0;
                    if (px >= 0 && px < KFONT_VIEW_PX)
                        line[px] = g[i];
                }
            }
            x += (uint32_t)w;
        }
        oled_draw_cols(0, row + (int)page, line, KFONT_VIEW_PX);
    }
}

/* Tang Nano 4K VGM player.
 *
 * Plays *.VGM / *.VGZ files from the microSD card on the FPGA sound chips:
 * YM2151 (IKAOPM) + SN76489 (jt89) + PCM. YM2151 songs (X68000, arcade) play
 * natively; YM2612 + SN76489 songs (Mega Drive / Genesis) are translated to
 * the YM2151, with the YM2612 DAC on the PCM path (fm.c, vgm.c).
 * Songs live in the root
 * directory and in first-level sub-folders; the play list is the folder of
 * the playing song. A song is copied to the in-package HyperRAM while it
 * already plays (vgm.c).
 *
 * Keys (on-board keys work without any external switch):
 *   S1        : play the current song again from the beginning
 *   S2        : next song (in the playing folder)
 *         SW3 : pause / resume
 *         SW4 : play the selected song / open the selected folder
 *         SW5 : back to the root folder
 *   rotary encoder on SW1 (A) / SW2 (B): move the selection. The playing
 *   song keeps playing; the display shows the selection ("SEL") and returns
 *   to the playing song after BROWSE_TIMEOUT_MS without input.
 *   OLED: SH1106 128x64 (1.3 inch module)
 *
 * OLED (21 x 8 characters), playing:     selecting:
 *   0  VGM 003/120     PLAY              SEL 003/012
 *   1  /playing folder                   /shown folder
 *   2  file name                         item name ("name/" = folder)
 *   3  title (GD3), 16-px Shift_JIS font -
 *      (2 rows, scrolls sideways; ASCII only without FONT16.FNT/UNI2SJIS.TBL)
 *   5  L1/2      01:23/03:10             (same)
 *   6  game name / messages              key help
 *   7  level meter: FM 1-8 | PCM | PSG 1-3, noise (same on both screens)
 */
#include <stdint.h>
#include "hw.h"
#include "timer.h"
#include "uart.h"
#include "oled.h"
#include "sd.h"
#include "vgm.h"
#include "snd.h"
#include "hram.h"
#include "encoder.h"
#include "i2c.h"
#include "kfont.h"
#include "ff.h"

#define KEY_S1      (1u << 0)
#define KEY_S2      (1u << 1)
#define KEY_SW1     (1u << 2)     /* encoder A */
#define KEY_SW2     (1u << 3)     /* encoder B */
#define KEY_SW3     (1u << 4)
#define KEY_SW4     (1u << 5)
#define KEY_SW5     (1u << 6)     /* pin 17 */

#define ATTEN       1           /* output attenuation (>> n) */
#define PSG_GAIN    16          /* SN76489 level against the YM2151, 16 = 1.0 */
#define SSG_GAIN    24          /* YM2203 / YM2608 SSG songs (on the SN76489), max 31 */

static FATFS fs;
static int   num_songs;         /* *.VGM in play_dir */
static int   cur_song;
static int   playing;
static int   paused;
static int   loading;           /* the song is still being copied to the HyperRAM */
static int   meter_drawn;       /* 0: redraw the level meter at the next update */

#define BROWSE_TIMEOUT_MS 8000u
static int      browsing;         /* showing the selection instead of the playing song */
static uint32_t browse_ms;

static char  play_dir[13];      /* 8.3 name of the playing folder, "" = root */
static char  play_dir_name[OLED_COLS + 1];
static char  view_dir[13];      /* folder shown on the selection screen */
static char  view_dir_name[OLED_COLS + 1];
static int   num_items, sel_item;

static char  song_path[26];     /* "DIR/FILE.VGM" from 8.3 names */
static char  song_name[OLED_COLS * 2 + 1];

#define LOAD_MS     10u         /* card copy time per main loop pass */
static uint32_t load_t0;        /* millis() when the song was opened */
#define END_WAIT_MS 300u        /* after a song without a loop, before the next one */
static int      end_wait;
static uint32_t end_ms;
static uint32_t shown_sec;

/*------------------------------------------------------------------------
 * small string helpers (no printf: keeps the image small)
 *----------------------------------------------------------------------*/
static char *put_str(char *d, const char *s)
{
    while (*s) *d++ = *s++;
    *d = 0;
    return d;
}

static char *put_dec(char *d, uint32_t v, int width)
{
    char t[10];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n < width) t[n++] = '0';
    while (n) *d++ = t[--n];
    *d = 0;
    return d;
}

static void copy_str(char *d, const char *s, int max)
{
    int i = 0;
    while (s[i] && i < max) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static int same_str(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Writes s over two OLED rows (the rest blank). */
static void oled_puts2(int row, const char *s)
{
    char line[OLED_COLS + 1];
    for (int r = 0; r < 2; r++) {
        int n = 0;
        while (*s && n < OLED_COLS) line[n++] = *s++;
        line[n] = 0;
        oled_line(row + r, line);
    }
}

static void show_msg(const char *s)
{
    oled_line(6, s);
    uart_puts(s);
    uart_puts("\n");
}

/*------------------------------------------------------------------------
 * folders and songs. Paths are built from 8.3 names, which always open
 * whatever the long names contain.
 *----------------------------------------------------------------------*/
static int is_song(const FILINFO *f)
{
    const char *n = f->altname[0] ? f->altname : f->fname;
    if (f->fattrib & (AM_DIR | AM_HID | AM_SYS))
        return 0;
    while (*n && *n != '.') n++;
    return n[0] == '.' && (n[1] | 0x20) == 'v' && (n[2] | 0x20) == 'g' &&
           ((n[3] | 0x20) == 'm' || (n[3] | 0x20) == 'z') && n[4] == 0;
}

static int is_subdir(const FILINFO *f)
{
    return (f->fattrib & AM_DIR) && !(f->fattrib & (AM_HID | AM_SYS)) && f->fname[0] != '.';
}

static void copy_sfn(char *dst, const FILINFO *f)
{
    copy_str(dst, f->altname[0] ? f->altname : f->fname, 12);
}

static DIR     wdir;            /* walk() and set_view_dir(), never nested */
static FILINFO wfno;
static FILINFO item;            /* entry found by walk() */

/* Walks the items of folder dir in directory order: sub-folders (only when
 * with_dirs) and songs. Stops at item number stop_item or at song number
 * stop_song (-1 = never) and copies that entry to item. *items and *songs
 * receive the counts before the stop point, or the totals. Returns 1 if it
 * stopped. */
static int walk(const char *dir, int with_dirs, int stop_item, int stop_song,
                int *items, int *songs)
{
    char path[14];
    int ni = 0, ns = 0, found = 0;
    path[0] = '/';
    copy_str(path + 1, dir, 12);
    if (f_opendir(&wdir, path) == FR_OK) {
        while (f_readdir(&wdir, &wfno) == FR_OK && wfno.fname[0]) {
            int m = is_song(&wfno);
            if (!m && !(with_dirs && is_subdir(&wfno)))
                continue;
            if (ni == stop_item || (m && ns == stop_song)) {
                item = wfno;
                found = 1;
                break;
            }
            ni++;
            if (m) ns++;
        }
        f_closedir(&wdir);
    }
    if (items) *items = ni;
    if (songs) *songs = ns;
    return found;
}

static int count_songs(const char *dir)
{
    int ns;
    walk(dir, 0, -1, -1, 0, &ns);
    return ns;
}

static void set_play_dir(const char *dir, const char *name)
{
    copy_str(play_dir, dir, 12);
    copy_str(play_dir_name, name, OLED_COLS);
    num_songs = count_songs(play_dir);
}

/* The root shows sub-folders and songs, a sub-folder only songs. */
static int view_with_dirs(void)
{
    return view_dir[0] == 0;
}

/* Items of the selection screen, cached in the HyperRAM when the folder is
 * opened (one record per item, in walk() order), so moving the selection
 * never reads the card. */
#define REC_DIR     1u
#define REC_SONG    2u
#define REC_NAME    47
typedef struct {
    uint8_t  flags;             /* REC_DIR / REC_SONG */
    uint8_t  pad;
    uint16_t song_idx;          /* songs before this item */
    char     sfn[13];           /* 8.3 name */
    char     name[REC_NAME];    /* long name, clipped */
} view_rec_t;                   /* 64 bytes */
#define REC_MAX     ((int)(DIR_HRAM_MAX / sizeof(view_rec_t)))

static int view_get(int idx, view_rec_t *r)
{
    if (idx < 0 || idx >= num_items)
        return 0;
    hram_read_safe(DIR_HRAM_BASE + (uint32_t)idx * sizeof *r, r, sizeof *r);
    return 1;
}

/* Index of song number ns in the list, -1 if not found. */
static int view_find_song(int ns)
{
    view_rec_t r;
    for (int k = 0; k < num_items; k++) {
        hram_read_safe(DIR_HRAM_BASE + (uint32_t)k * sizeof r, &r, 4);   /* flags, song_idx */
        if ((r.flags & REC_SONG) && r.song_idx == ns)
            return k;
    }
    return -1;
}

static void set_view_dir(const char *dir, const char *name)
{
    char path[14];
    view_rec_t r;
    int with_dirs, ni = 0, ns = 0;

    copy_str(view_dir, dir, 12);
    copy_str(view_dir_name, name, OLED_COLS);
    with_dirs = view_with_dirs();
    path[0] = '/';
    copy_str(path + 1, view_dir, 12);
    if (f_opendir(&wdir, path) == FR_OK) {
        while (ni < REC_MAX && f_readdir(&wdir, &wfno) == FR_OK && wfno.fname[0]) {
            int m = is_song(&wfno);
            if (!m && !(with_dirs && is_subdir(&wfno)))
                continue;
            r.flags = m ? REC_SONG : REC_DIR;
            r.pad = 0;
            r.song_idx = (uint16_t)ns;
            copy_sfn(r.sfn, &wfno);
            copy_str(r.name, wfno.fname, REC_NAME - 1);
            hram_write_safe(DIR_HRAM_BASE + (uint32_t)ni * sizeof r, &r, sizeof r);
            ni++;
            if (m) ns++;
        }
        f_closedir(&wdir);
    }
    num_items = ni;
    sel_item = 0;
}

/* Song idx of the playing folder -> song_path / song_name. */
static int load_song(int idx)
{
    if (!walk(play_dir, 0, -1, idx, 0, 0))
        return 0;
    int i = 0;
    for (const char *p = play_dir; *p; p++) song_path[i++] = *p;
    if (i) song_path[i++] = '/';
    copy_sfn(song_path + i, &item);
    copy_str(song_name, item.fname, (int)sizeof song_name - 1);
    return 1;
}

/*------------------------------------------------------------------------
 * display
 *----------------------------------------------------------------------*/
static void show_header(void)
{
    char line[OLED_COLS + 1];
    char *p = put_str(line, "VGM ");
    p = put_dec(p, (uint32_t)(num_songs ? cur_song + 1 : 0), 3);
    p = put_str(p, "/");
    p = put_dec(p, (uint32_t)num_songs, 3);
    while (p < line + 16) *p++ = ' ';
    put_str(p, playing ? "PLAY" : paused ? "PAUSE" : "STOP");
    oled_line(0, line);
}

static char *put_time(char *p, uint32_t sec)
{
    if (sec > 99u * 60u + 59u) sec = 99u * 60u + 59u;
    p = put_dec(p, sec / 60u, 2);
    p = put_str(p, ":");
    return put_dec(p, sec % 60u, 2);
}

static void show_status(int force)
{
    int active = playing || paused;
    uint32_t sec = active ? vgm_position_ms() / 1000u : 0u;
    if (!force && sec == shown_sec)
        return;
    shown_sec = sec;

    char line[OLED_COLS + 1];
    char *p = line;
    if (active && vgm_has_loop()) {
        p = put_str(p, "L");
        p = put_dec(p, (uint32_t)vgm_loop_count(), 1);
        p = put_str(p, "/");
        p = put_dec(p, VGM_MAX_LOOPS, 1);
    }
    while (p < line + 10) *p++ = ' ';
    p = put_time(p, sec);
    if (active && vgm_length_ms()) {
        p = put_str(p, "/");
        put_time(p, vgm_length_ms() / 1000u);
    }
    oled_line(5, line);
}

static void show_folder(const char *name)
{
    char line[OLED_COLS + 2];
    char *p = put_str(line, "/");
    copy_str(p, name, OLED_COLS - 1);
    oled_line(1, line);
}

static void show_song(void)
{
    show_header();
    show_folder(play_dir_name);
    oled_line(2, num_songs ? song_name : "no *.VGM on the card");
    oled_puts2(3, "");
    oled_clear_row(6);
    meter_drawn = 0;
}

static void show_game(void)
{
    oled_line(6, vgm_game_ascii());
}

static void set_led(void)
{
    snd_ctrl(OPM_CTRL_LED, playing ? OPM_CTRL_LED : 0u);
}

/* Title on rows 3-4: Shift_JIS with the 16-px font when FONT16.FNT was
 * loaded (a title wider than the screen scrolls sideways), else its ASCII
 * part on two text rows. */
#define TITLE_STEP_PX    4
#define TITLE_STEP_MS    100u
#define TITLE_HOLD_MS    2000u      /* pause at both ends */
static uint32_t title_w, title_x, title_ms;

static void show_title(int reset)
{
    if (!kfont_ok() || !vgm_title_len()) {
        if (reset)
            oled_puts2(3, vgm_title_ascii());
        return;
    }
    if (reset) {
        title_w = kfont_width(vgm_title_len(), vgm_title_byte);
        title_x = 0;
        title_ms = millis();
        kfont_draw(3, 0, vgm_title_len(), vgm_title_byte);
        return;
    }
    if (title_w <= KFONT_VIEW_PX)
        return;
    uint32_t end = title_w - KFONT_VIEW_PX;
    uint32_t wait = (title_x == 0 || title_x == end) ? TITLE_HOLD_MS : TITLE_STEP_MS;
    if ((uint32_t)(millis() - title_ms) < wait)
        return;
    title_ms = millis();
    if (title_x == end)
        title_x = 0;
    else if ((title_x += TITLE_STEP_PX) > end)
        title_x = end;
    kfont_draw(3, title_x, vgm_title_len(), vgm_title_byte);
}

/* Bottom row: FM 1-8, PCM, PSG tone 1-3 and noise. An FM key-on jumps to
 * the top, a held key sinks to half, a released one to 0; PCM and PSG show
 * their current level. The bottom pixel row is always lit so the slots stay
 * visible. */
#define METER_MS    60u
static const uint8_t meter_x[VGM_METER_SLOTS] = { 0, 8, 16, 24, 32, 40, 48, 56, 68, 80, 89, 98, 107 };
static uint8_t  meter_lvl[VGM_METER_SLOTS];
static uint32_t meter_ms;

static void meter_update(void)
{
    static uint8_t div;
    uint8_t now[VGM_METER_SLOTS];
    uint32_t keys, hits;
    int changed = !meter_drawn;

    if ((uint32_t)(millis() - meter_ms) < METER_MS)
        return;
    meter_ms = millis();
    if (playing) {
        vgm_meter(now, &keys, &hits);
        div++;
        for (int i = 0; i < VGM_METER_SLOTS; i++) {
            uint8_t v = meter_lvl[i];
            if (i < 8) {
                if (hits & (1u << i))
                    v = now[i];
                else if (keys & (1u << i)) {
                    if (v > (now[i] + 1) / 2 && (div & 3) == 0)
                        v--;                /* held: slow fall to half */
                } else if (v)
                    v--;                    /* released: fall to 0 */
            } else if (now[i] >= v) {
                v = now[i];
            } else {
                v--;                        /* level dropped: fall gently */
            }
            if (v != meter_lvl[i]) {
                meter_lvl[i] = v;
                changed = 1;
            }
        }
    } else if (!paused) {                   /* stopped: empty meter */
        for (int i = 0; i < VGM_METER_SLOTS; i++) {
            if (meter_lvl[i]) changed = 1;
            meter_lvl[i] = 0;
        }
    }
    if (!changed)
        return;
    for (int x = 0; x < 128; x++) oled_rowbuf[x] = 0;
    for (int i = 0; i < VGM_METER_SLOTS; i++) {
        uint8_t m = (uint8_t)((0xFF00u >> meter_lvl[i]) | 0x80u);   /* bar grows up from bit 7 */
        for (int x = 0; x < 7; x++) oled_rowbuf[meter_x[i] + x] = m;
    }
    oled_draw_cols(0, 7, oled_rowbuf, 126);     /* 126: see KFONT_VIEW_PX */
    meter_drawn = 1;
}

/*------------------------------------------------------------------------
 * transport
 *----------------------------------------------------------------------*/
static void stop(void)
{
    vgm_close();
    playing = paused = loading = 0;
    set_led();
    show_header();
    show_status(1);
}

/* Silences the chips at once. Done first on every song change: directory
 * scans and screen updates take a while and the old song must not hang. */
static void silence(void)
{
    playing = paused = loading = 0;
    end_wait = 0;
    vgm_close();
}

static void toggle_pause(void)
{
    if (!paused) {
        if (!playing)
            return;
        vgm_pause(1);
        playing = 0;
        paused = 1;
        uart_puts("  pause\n");
    } else {
        vgm_pause(0);
        paused = 0;
        playing = 1;
        end_ms = millis();          /* paused during the end wait: wait again */
        uart_puts("  resume\n");
    }
    set_led();
    show_header();
    show_status(1);
}

static void log_clock(const char *name, uint32_t hz)
{
    uart_puts(name);
    uart_putdec((int32_t)hz);
    uart_puts(" Hz");
}

/* Plays cur_song of the playing folder from the beginning. */
static void start(void)
{
    static const char *const err_name[] = {
        "", "open error", "SD read error", "not a VGM file", "VGZ: bad data",
        "file too large", "no supported chip",
    };
    silence();
    browsing = 0;
    if (!num_songs || !load_song(cur_song)) {
        show_song();
        return;
    }
    show_song();

    uart_puts("\n[");
    uart_putdec(cur_song + 1);
    uart_puts("/");
    uart_putdec(num_songs);
    uart_puts("] ");
    uart_puts(song_name);
    uart_puts("  (");
    uart_puts(song_path);
    uart_puts(")\n");

    uint32_t t0 = millis();
    load_t0 = t0;
    int r = vgm_open(song_path);
    if (r != VGM_OK) {
        if (r == VGM_ERR_NOCHIP) {          /* tell which chip the song wants */
            uart_puts("  version ");
            uart_puthex(vgm_version(), 3);
            uart_puts(", chip clock at header 0x");
            uart_puthex((uint32_t)vgm_other_chips(), 2);
            uart_puts("\n");
        }
        vgm_close();
        show_msg(err_name[r]);
        set_led();
        show_header();
        return;
    }

    uart_puts("  version ");
    uart_puthex(vgm_version(), 3);
    log_clock("  YM2151 ", vgm_ym2151_clock());
    log_clock("  YM2612 ", vgm_ym2612_clock());
    log_clock("  SN76489 ", vgm_sn76489_clock());
    log_clock("  OKIM6258 ", vgm_okim6258_clock());
    log_clock("  SegaPCM ", vgm_segapcm_clock());
    log_clock("  YM2608 ", vgm_ym2608_clock());
    log_clock("  YM2203 ", vgm_ym2203_clock());
    uart_puts(vgm_other_chips() ? "  (+ chips not emulated)\n" : "\n");
    uart_puts("  title: ");
    uart_puts(vgm_title_ascii());
    uart_puts("\n  game:  ");
    uart_puts(vgm_game_ascii());
    uart_puts("\n  length ");
    uart_putdec((int32_t)(vgm_length_ms() / 1000u));
    uart_puts(" s, loop ");
    uart_puts(vgm_has_loop() ? "yes" : "no");
    uart_puts(", open ");
    uart_putdec((int32_t)(millis() - t0));
    uart_puts(" ms\n");

    show_title(1);
    show_game();
    playing = 1;
    loading = 1;
    snd_ctrl(OPM_CTRL_PSG(31), OPM_CTRL_PSG((vgm_ym2203_clock() | vgm_ym2608_clock()) ? SSG_GAIN : PSG_GAIN));
    vgm_start();                            /* the player runs in PendSV from now on */
    /* count from here: the PCM FIFO is empty while vgm_start() resets and
     * sets up the chips, which is not a dropout */
    snd_underruns();
    set_led();
    show_header();
    show_status(1);
}

static void step_song(int d)
{
    if (!num_songs)
        return;
    int was_playing = playing;
    if (was_playing)
        silence();
    cur_song = ((cur_song + d) % num_songs + num_songs) % num_songs;
    if (was_playing) {
        start();
    } else {
        load_song(cur_song);
        show_song();
        show_status(1);
    }
}

/* Copies the next part of the song; shows the progress while it lasts. */
static void load_step(void)
{
    static uint32_t shown_pct = 101u;
    if (!loading)
        return;
    /* copy for up to LOAD_MS per main loop pass; keys are polled between */
    int r;
    uint32_t t0 = millis();
    do {
        r = vgm_load_more();
    } while (r > 0 && (uint32_t)(millis() - t0) < LOAD_MS);
    if (r < 0) {
        uart_puts("  SD read error while loading\n");
        stop();
        show_msg("SD read error");
        return;
    }
    if (r == 0) {
        loading = 0;
        shown_pct = 101u;
        uart_puts("  loaded in ");
        uart_putdec((int32_t)(millis() - load_t0));
        uart_puts(" ms, waits at the start ");
        uart_putdec((int32_t)vgm_start_waits());
        uart_puts(", during the song ");     /* > 0: audible pauses */
        uart_putdec((int32_t)vgm_stalls());
        uart_puts("\n");
        if (!browsing) {
            if (vgm_compressed())
                show_title(1);          /* .vgz: the GD3 tag is only read now */
            show_game();
        }
        return;
    }
    uint32_t pct = vgm_loaded_pct();
    if (pct != shown_pct && !browsing) {
        char line[OLED_COLS + 1];
        shown_pct = pct;
        char *p = put_str(line, "loading ");
        p = put_dec(p, pct, 1);
        put_str(p, "%");
        oled_line(6, line);
    }
}

/*------------------------------------------------------------------------
 * selection screen (folders / songs)
 *----------------------------------------------------------------------*/
static void show_browse(void)
{
    char line[OLED_COLS * 2 + 2];
    view_rec_t r;
    int ok = view_get(sel_item, &r);
    int is_dir = ok && (r.flags & REC_DIR);

    char *p = put_str(line, "SEL ");
    p = put_dec(p, (uint32_t)(num_items ? sel_item + 1 : 0), 3);
    p = put_str(p, "/");
    put_dec(p, (uint32_t)num_items, 3);
    oled_line(0, line);
    show_folder(view_dir_name);

    if (ok) {
        p = line;
        copy_str(p, r.name, OLED_COLS * 2 - 1);
        if (is_dir) {
            while (*p) p++;
            put_str(p, "/");
        }
        oled_line(2, line);      /* clipped at the right edge */
    } else {
        oled_line(2, "(empty)");
    }
    oled_puts2(3, "");

    p = put_str(line, !ok ? "" : is_dir ? "SW4:open" : "SW4:play");
    if (view_dir[0])
        put_str(p, ok ? "  SW5:root" : "SW5:root");
    oled_line(6, line);
    show_status(1);
}

/* Enters selection mode; in the playing folder the playing song is selected. */
static void begin_browse(void)
{
    if (browsing)
        return;
    browsing = 1;
    if (same_str(view_dir, play_dir) && num_songs) {
        int k = view_find_song(cur_song);
        if (k >= 0)
            sel_item = k;
    }
}

/* Back to the playing song's screen. */
static void end_browse(void)
{
    if (!browsing)
        return;
    browsing = 0;
    /* forget the browsing: the next turn starts at the playing song again */
    if (!same_str(view_dir, play_dir))
        set_view_dir(play_dir, play_dir_name);
    load_song(cur_song);
    show_song();
    if (playing || paused) {
        show_title(1);
        show_game();
    }
    show_status(1);
}

static void touch_browse(void)
{
    browse_ms = millis();
    show_browse();
}

/* Encoder: moves the selection. */
static void browse(int d)
{
    if (d == 0)
        return;
    begin_browse();
    if (num_items)
        sel_item = ((sel_item + d) % num_items + num_items) % num_items;
    touch_browse();
}

/* SW4 on a folder: open it. */
static void open_folder(void)
{
    char sfn[13], name[OLED_COLS + 1];
    view_rec_t r;
    if (!browsing) {                /* first press only shows the selection */
        begin_browse();
        touch_browse();
        return;
    }
    if (view_get(sel_item, &r) && (r.flags & REC_DIR)) {
        copy_str(sfn, r.sfn, 12);
        copy_str(name, r.name, OLED_COLS);
        set_view_dir(sfn, name);
        uart_puts("open ");
        uart_puts(name);
        uart_puts("\n");
    }
    touch_browse();
}

/* SW5: back to the root, with the folder we came from selected. */
static void folder_up(void)
{
    char from[13];
    begin_browse();
    if (view_dir[0]) {
        copy_str(from, view_dir, 12);
        set_view_dir("", "");
        view_rec_t r;
        for (int k = 0; view_get(k, &r); k++) {
            if ((r.flags & REC_DIR) && same_str(r.sfn, from)) {
                sel_item = k;
                break;
            }
        }
    }
    touch_browse();
}

/* SW4: play the selected song (or open the selected folder). */
static void play_selected(void)
{
    view_rec_t r;
    if (!browsing) {                /* first press only shows the selection */
        begin_browse();
        touch_browse();
        return;
    }
    if (!view_get(sel_item, &r))
        return;
    if (r.flags & REC_DIR) {
        open_folder();
        return;
    }
    silence();
    if (!same_str(view_dir, play_dir))
        set_play_dir(view_dir, view_dir_name);
    cur_song = r.song_idx;          /* songs before the selected item */
    start();
}

/*------------------------------------------------------------------------
 * keys: debounced press events
 *----------------------------------------------------------------------*/
static uint32_t key_events(void)
{
    static uint32_t stable, last, t_last;
    uint32_t now = millis();
    if ((uint32_t)(now - t_last) < 10u)
        return 0;
    t_last = now;
    uint32_t k = ((OPM_STATUS & OPM_ST_KEYS_MASK) >> 8) & ~(KEY_SW1 | KEY_SW2);
    uint32_t ev = 0;
    if (k == last) {
        ev = k & ~stable;
        stable = k;
    }
    last = k;
    return ev;
}

/* Splash screen: "  loading font  NN%" on row 6. Only the 4 characters of
 * the number are sent, so the 100 updates cost little transfer time. */
static void font_progress(uint32_t pct)
{
    char s[5];
    char *p = s;
    if (pct < 100u) *p++ = ' ';
    if (pct < 10u)  *p++ = ' ';
    p = put_dec(p, pct, 1);
    put_str(p, "%");
    oled_puts(15, 6, s);
}

/* Lists the folders on the UART and picks the first folder with songs
 * (the root if it has any) as the playing folder. Returns the total. */
static int find_songs(void)
{
    char sfn[13], name[OLED_COLS + 1];
    int total, dirs = 0;
    set_play_dir("", "");
    total = num_songs;
    uart_puts("  /: ");
    uart_putdec(num_songs);
    uart_puts("\n");
    for (int k = 0; ; k++) {
        int dummy;
        if (!walk("", 1, k, -1, &dummy, 0))
            break;
        if (!(item.fattrib & AM_DIR))
            continue;
        copy_sfn(sfn, &item);
        copy_str(name, item.fname, OLED_COLS);
        int n = count_songs(sfn);
        uart_puts("  ");
        uart_puts(name);
        uart_puts(": ");
        uart_putdec(n);
        uart_puts("\n");
        dirs++;
        total += n;
        if (n && !num_songs)
            set_play_dir(sfn, name);
    }
    uart_puts("songs: ");
    uart_putdec(total);
    uart_puts(" in ");
    uart_putdec(dirs);
    uart_puts(" folder(s)\n");
    return total;
}

/* Boot sound through the FIFO, SN76489, mixer and I2S: "pi-po", 2 kHz then
 * 1 kHz for 0.2 s each on PSG tone 1 (renderer off, direct writes). */
static void boot_sound(void)
{
    /* tone period N = 3579545 / (32 * f) */
    snd_ctrl(OPM_CTRL_MUTE, 0);
    snd_psg_now(0x80 | (56 & 15)); snd_psg_now(56 >> 4);       /* tone 1 = 2 kHz */
    snd_psg_now(0x90 | 2);                                      /* volume -4 dB */
    uint32_t t0 = millis();
    while ((uint32_t)(millis() - t0) < 200u) ;
    snd_psg_now(0x80 | (112 & 15)); snd_psg_now(112 >> 4);     /* 1 kHz */
    while ((uint32_t)(millis() - t0) < 400u) ;
    snd_psg_now(0x90 | 15);                                     /* off */
    snd_flush();
    uart_puts("boot sound done\n");
    vgm_close();
}

int main(void)
{
    timer_init();
    uart_init(115200);
    uart_puts("\nTang Nano 4K VGM player\n");

    /* some modules answer only some time after power-up: retry ~0.5 s */
    int oe;
    for (int t = 0; (oe = oled_init()) != 0 && t < 20; t++)
        delay_ms(25);
    if (oe != 0) {
        /* diagnostics: line levels with both released, then a bus scan */
        uint32_t l = i2c_lines();
        uart_puts(oe == -2 ? "OLED: init command not ACKed. idle SCL=" : "OLED: no ACK at 0x3C/0x3D. idle SCL=");
        uart_putdec((int32_t)(l & 1u));
        uart_puts(" SDA=");
        uart_putdec((int32_t)((l >> 1) & 1u));
        uart_puts(" (both must be 1)\nI2C scan:");
        int found = 0;
        for (uint32_t a = 0x08u; a < 0x78u; a++)
            if (i2c_probe((uint8_t)a) == 0) {
                uart_puts(" ");
                uart_puthex(a, 2);
                found++;
            }
        uart_puts(found ? "\n" : " none\n");
    }
    /* splash screen until the first song screen replaces it */
    oled_line(0, "");
    oled_line(1, "     VGM Player");
    oled_line(2, "   YM2151+PSG+PCM");
    oled_line(3, "");
    oled_line(4, "    Please wait.");
    oled_line(5, "");
    oled_line(6, "");
    oled_line(7, "");

    if (snd_init() != 0) {
        show_msg("sound bridge missing");
        for (;;) ;
    }
    snd_ctrl(OPM_CTRL_ATT(7) | OPM_CTRL_PSG(31), OPM_CTRL_ATT(ATTEN) | OPM_CTRL_PSG(PSG_GAIN));
    boot_sound();

    oled_line(6, "  checking HyperRAM");
    if (hram_init() >= 0) {
        uint32_t e = hram_test(64u * 1024u);
        uart_puts("HRAM: 64 KB test, errors ");
        uart_putdec((int32_t)e);
        uart_puts("\n");
    }

    int total = 0;
    num_songs = 0;
    oled_line(6, "  reading SD card");
    if (sd_init() == SD_NONE) {
        show_msg("no SD card");
    } else if (f_mount(&fs, "", 1) != FR_OK) {
        show_msg("FAT mount error");
    } else {
        total = find_songs();
        oled_line(6, "  loading font");
        int fr = kfont_load(font_progress);
        uart_puts(fr == 0 ? "font: FONT16.FNT loaded\n" : fr == -1 ? "font: no FONT16.FNT (ASCII titles)\n" : "font: FONT16.FNT broken\n");
        fr = vgm_table_load();
        uart_puts(fr == 0 ? "UNI2SJIS.TBL loaded (Japanese titles)\n" : fr == -1 ? "no UNI2SJIS.TBL (English titles)\n" : "UNI2SJIS.TBL broken\n");
    }
    set_view_dir(play_dir, play_dir_name);

    cur_song = 0;
    if (num_songs) {
        start();                            /* play the first song right away */
    } else {
        show_song();
        if (sd_type() != SD_NONE)
            show_msg(total ? "no songs" : "no *.VGM found");
        show_status(1);
    }

    for (;;) {
        load_step();
        if (playing) {
            if (vgm_ended()) {
                if (!end_wait) {
                    end_wait = 1;
                    end_ms = millis();
                    uart_puts("  end, PCM underruns ");     /* > 0: the M3 was too slow */
                    uart_putdec((int32_t)snd_underruns_marked());
                    uart_puts("\n");
                }
                /* a song without a loop gets a short pause before the next */
                if (vgm_has_loop() || (uint32_t)(millis() - end_ms) >= END_WAIT_MS) {
                    int b = browsing, sel = sel_item;
                    step_song(+1);          /* auto advance in the playing folder */
                    if (b) {                /* keep the selection on screen */
                        browsing = 1;
                        sel_item = sel;
                        touch_browse();
                    }
                }
            }
            show_status(0);
        }

        if ((playing || paused) && !browsing)
            show_title(0);          /* scrolls long titles */
        meter_update();

        browse((int)enc_read());
        if (browsing && (uint32_t)(millis() - browse_ms) >= BROWSE_TIMEOUT_MS)
            end_browse();

        uint32_t ev = key_events();
        if (ev & KEY_S1) {                  /* current song again from the top */
            silence();
            end_browse();
            start();
        }
        if (ev & KEY_S2) {                  /* next song */
            int was = playing || paused;    /* a paused song also advances */
            silence();
            end_browse();
            playing = was;          /* step_song() restarts only if it was playing */
            step_song(+1);
        }
        if (ev & KEY_SW3)                   /* pause / resume */
            toggle_pause();
        if (ev & KEY_SW4)                   /* play the selected song / open the folder */
            play_selected();
        if (ev & KEY_SW5)                   /* back to the root folder */
            folder_up();
    }
}

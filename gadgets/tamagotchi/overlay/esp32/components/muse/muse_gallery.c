/*
 * Media: the GIFs and JPEGs in Media/ on the card, one at a time and as big as
 * the round screen takes them. Swipe left and right between them (right on the
 * first goes back to the apps); tap to change what's behind them.
 *
 * GIFs play with LVGL's copy of AnimatedGIF, but the frames are put together
 * here rather than by lv_gif: lv_gif clears a transparent pixel of a frame
 * that only paints part of the picture (disposal "leave it"), which punches
 * holes in what the frames before it drew, and it fills "restore to the
 * background" with the GIF's background colour instead of clearing it. Here,
 * as in a browser:
 *   - a frame's transparent pixels leave what's under them alone;
 *   - "restore to background" clears its area to see-through;
 *   - "restore to previous" puts back what was there before it drew;
 *   - every loop starts from a clear picture.
 * Frames are drawn straight into the picture at screen size (each GIF pixel
 * filling the screen pixels it covers), RGB565 plus an alpha plane, so the
 * screen only blends it 1:1 and only the part that changed is redrawn.
 */
#include "muse_gallery.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "buddy_sd.h"
#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_mem.h"
#include "muse_np.h"
#include "src/libs/gif/AnimatedGIF.h"
#include "src/misc/cache/instance/lv_image_cache.h"

static const char *TAG = "muse_gallery";

#define DIR_NAME "Media"
#define MAX_ITEMS 64
#define NAME_MAX_LEN 64
#define FIT 360                    /* the picture's longest side on screen */
#define MAX_UPSCALE 3
#define MAX_FILE (6 * 1024 * 1024)
#define CAPTION_US (2500 * 1000)

enum { BG_GLOW, BG_BLACK, BG_CHECKER, BG_COUNT };
static const char *const BG_NAMES[BG_COUNT] = { "Glow", "Black", "Checkerboard" };

static lv_obj_t *s_page, *s_back, *s_img, *s_name, *s_count, *s_msg, *s_msg2;
static char (*s_items)[NAME_MAX_LEN];
static int s_n, s_cur;
static int s_bg = BG_GLOW;          /* kept while the gadget is on */
static int64_t s_caption_until;
static buddy_sd_state_t s_sd = BUDDY_SD_NONE;

/* What's showing. */
static uint8_t *s_data;             /* the GIF file, read whole (AnimatedGIF reads from RAM) */
static size_t s_len;
static lv_draw_buf_t *s_buf;        /* the picture, RGB565A8 at screen size */
static lv_image_dsc_t s_still;      /* a JPEG's, RGB565 */
static uint16_t *s_still_px;
static GIFIMAGE *s_gif;
static lv_timer_t *s_timer;

/* Laying a GIF out at screen size: source column x covers screen columns
 * s_xs[x] .. s_xs[x + 1] - 1, and rows likewise. */
static int s_sw, s_sh, s_dw, s_dh;
static uint16_t *s_xs, *s_ys;
static uint16_t *s_rgb;             /* the picture's colour plane */
static uint8_t *s_alpha;            /* and its alpha plane */
static int s_rgb_stride;            /* in pixels */

/* Frame by frame. */
static uint16_t s_pal[256];
static bool s_frame_started;
static struct { int x, y, w, h, disposal; bool valid; } s_prev, s_this;
static uint8_t *s_saved;            /* "restore to previous": what was under it (RGB then A) */
static bool s_restart;              /* the last frame was the last: start the next loop clear */
static int s_fails;

/* ---------------------------------------------------------------- the picture */

static void map_rect(int x, int y, int w, int h, lv_area_t *out)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > s_sw) w = s_sw - x;
    if (y + h > s_sh) h = s_sh - y;
    if (w <= 0 || h <= 0) {
        out->x1 = out->y1 = 0;
        out->x2 = out->y2 = -1;
        return;
    }
    out->x1 = s_xs[x];
    out->x2 = s_xs[x + w] - 1;
    out->y1 = s_ys[y];
    out->y2 = s_ys[y + h] - 1;
}

static bool area_empty(const lv_area_t *a)
{
    return a->x2 < a->x1 || a->y2 < a->y1;
}

static void join(lv_area_t *a, const lv_area_t *b)
{
    if (area_empty(b)) return;
    if (area_empty(a)) {
        *a = *b;
        return;
    }
    if (b->x1 < a->x1) a->x1 = b->x1;
    if (b->y1 < a->y1) a->y1 = b->y1;
    if (b->x2 > a->x2) a->x2 = b->x2;
    if (b->y2 > a->y2) a->y2 = b->y2;
}

static void clear_area(const lv_area_t *a)
{
    if (area_empty(a)) return;
    int w = a->x2 - a->x1 + 1;
    for (int y = a->y1; y <= a->y2; y++) memset(s_alpha + (size_t)y * s_dw + a->x1, 0, (size_t)w);
}

static size_t area_bytes(const lv_area_t *a)
{
    return area_empty(a) ? 0 : (size_t)(a->x2 - a->x1 + 1) * (a->y2 - a->y1 + 1) * 3;
}

static void save_area(const lv_area_t *a)
{
    heap_caps_free(s_saved);
    s_saved = NULL;
    size_t n = area_bytes(a);
    if (!n || !(s_saved = heap_caps_malloc(n, MUSE_BIG_CAPS))) return;
    int w = a->x2 - a->x1 + 1;
    uint8_t *p = s_saved;
    for (int y = a->y1; y <= a->y2; y++, p += w * 3) {
        memcpy(p, s_rgb + (size_t)y * s_rgb_stride + a->x1, (size_t)w * 2);
        memcpy(p + w * 2, s_alpha + (size_t)y * s_dw + a->x1, (size_t)w);
    }
}

static void restore_area(const lv_area_t *a)
{
    if (!s_saved || area_empty(a)) return;
    int w = a->x2 - a->x1 + 1;
    const uint8_t *p = s_saved;
    for (int y = a->y1; y <= a->y2; y++, p += w * 3) {
        memcpy(s_rgb + (size_t)y * s_rgb_stride + a->x1, p, (size_t)w * 2);
        memcpy(s_alpha + (size_t)y * s_dw + a->x1, p + w * 2, (size_t)w);
    }
}

static void invalidate(const lv_area_t *a)
{
    if (!s_img || area_empty(a)) return;
    lv_area_t c, r;
    lv_obj_get_coords(s_img, &c);
    r.x1 = c.x1 + a->x1;
    r.y1 = c.y1 + a->y1;
    r.x2 = c.x1 + a->x2;
    r.y2 = c.y1 + a->y2;
    lv_obj_invalidate_area(s_img, &r);
}

/* One line of a frame from AnimatedGIF, as palette indices. */
static void draw_line(GIFDRAW *d)
{
    if (!s_frame_started) {
        /* First line of this frame: its palette, where it goes and how it
         * goes away, and what it covers if that has to come back. */
        s_frame_started = true;
        const uint8_t *pal = d->pPalette24;
        for (int i = 0; i < 256; i++) {
            int r = pal[i * 3], g = pal[i * 3 + 1], b = pal[i * 3 + 2];
            s_pal[i] = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
        }
        s_this.x = d->iX;
        s_this.y = d->iY;
        s_this.w = d->iWidth;
        s_this.h = d->iHeight;
        s_this.disposal = d->ucDisposalMethod;
        s_this.valid = true;
        if (s_this.disposal == 3) {
            lv_area_t a;
            map_rect(s_this.x, s_this.y, s_this.w, s_this.h, &a);
            save_area(&a);
        }
    }
    int sy = d->iY + d->y;
    if (sy < 0 || sy >= s_sh) return;
    int y0 = s_ys[sy], y1 = s_ys[sy + 1];
    if (y0 >= y1) return;   /* scaled away */
    int sx = d->iX, n = d->iWidth;
    if (sx < 0 || sx >= s_sw) return;
    if (sx + n > s_sw) n = s_sw - sx;
    uint16_t *rgb = s_rgb + (size_t)y0 * s_rgb_stride;
    uint8_t *a = s_alpha + (size_t)y0 * s_dw;
    const uint8_t *px = d->pPixels;
    bool clear = d->ucHasTransparency;
    uint8_t t = d->ucTransparent;
    for (int i = 0; i < n; i++) {
        uint8_t p = px[i];
        if (clear && p == t) continue;   /* leaves what's under it */
        uint16_t c = s_pal[p];
        for (int x = s_xs[sx + i], e = s_xs[sx + i + 1]; x < e; x++) {
            rgb[x] = c;
            a[x] = 0xff;
        }
    }
    /* The other screen rows this GIF row covers are the same. */
    int xa = s_xs[sx], xb = s_xs[sx + n];
    for (int y = y0 + 1; y < y1; y++) {
        memcpy(s_rgb + (size_t)y * s_rgb_stride + xa, rgb + xa, (size_t)(xb - xa) * 2);
        memcpy(s_alpha + (size_t)y * s_dw + xa, a + xa, (size_t)(xb - xa));
    }
}

static void next_frame(lv_timer_t *t)
{
    if (!s_gif || !s_buf) return;
    lv_area_t dirty = { 0, 0, -1, -1 }, a;

    /* The frame before goes as it asked to. */
    if (s_restart) {
        memset(s_alpha, 0, (size_t)s_dw * s_dh);
        dirty = (lv_area_t){ 0, 0, s_dw - 1, s_dh - 1 };
        s_restart = false;
    } else if (s_prev.valid && (s_prev.disposal == 2 || s_prev.disposal == 3)) {
        map_rect(s_prev.x, s_prev.y, s_prev.w, s_prev.h, &a);
        if (s_prev.disposal == 2) clear_area(&a);
        else restore_area(&a);
        dirty = a;
    }

    s_frame_started = false;
    s_this.valid = false;
    int delay = 0;
    int more = GIF_playFrame(s_gif, &delay, NULL);
    if (!s_this.valid) {
        /* Nothing drawn: past the last frame (bytes after it), or one it
         * can't read. Start the next loop from the top. */
        GIF_reset(s_gif);
        s_restart = true;
        s_prev.valid = false;
        if (++s_fails >= 3) {
            ESP_LOGW(TAG, "stopped: error %d", GIF_getLastError(s_gif));
            lv_timer_pause(t);
        } else {
            lv_timer_set_period(t, 20);
        }
        invalidate(&dirty);
        return;
    }
    s_fails = 0;
    map_rect(s_this.x, s_this.y, s_this.w, s_this.h, &a);
    join(&dirty, &a);
    s_prev = s_this;
    if (!more) {
        s_restart = true;
        s_prev.valid = false;
    }
    /* As browsers do: a delay of 0 or 10 ms means "as the GIF intended", 100. */
    if (delay <= 10) delay = 100;
    lv_timer_set_period(t, (uint32_t)delay);

    lv_draw_buf_flush_cache(s_buf, NULL);
    lv_image_cache_drop(s_buf);
    invalidate(&dirty);
}

/* ---------------------------------------------------------------- loading */

static void unload(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_img) lv_image_set_src(s_img, NULL);
    if (s_gif) {
        GIF_close(s_gif);
        heap_caps_free(s_gif);
        s_gif = NULL;
    }
    if (s_buf) {
        lv_draw_buf_destroy(s_buf);
        s_buf = NULL;
    }
    heap_caps_free(s_data);
    heap_caps_free(s_still_px);
    heap_caps_free(s_xs);
    heap_caps_free(s_ys);
    heap_caps_free(s_saved);
    s_data = NULL;
    s_still_px = NULL;
    s_xs = s_ys = NULL;
    s_saved = NULL;
    s_len = 0;
    s_prev.valid = s_this.valid = false;
}

static bool ends_with(const char *s, const char *ext)
{
    size_t n = strlen(s), e = strlen(ext);
    return n > e && !strcasecmp(s + n - e, ext);
}

static bool is_gif(const char *s) { return ends_with(s, ".gif"); }
static bool is_jpeg(const char *s) { return ends_with(s, ".jpg") || ends_with(s, ".jpeg"); }

static uint8_t *read_file(const char *path, size_t *len, const char **why)
{
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        *why = "Can't open it";
        return NULL;
    }
    struct stat st;
    long n = (fstat(fileno(f), &st) == 0) ? (long)st.st_size : -1;
    if (n <= 0) {
        fclose(f);
        *why = "It's empty";
        return NULL;
    }
    if (n > MAX_FILE) {
        fclose(f);
        *why = "Too big (over 6 MB)";
        return NULL;
    }
    uint8_t *p = heap_caps_malloc((size_t)n, MUSE_BIG_CAPS);
    if (!p) {
        fclose(f);
        *why = "Not enough memory";
        return NULL;
    }
    size_t got = fread(p, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        heap_caps_free(p);
        *why = "Couldn't read it";
        return NULL;
    }
    *len = (size_t)n;
    return p;
}

static void layout(int sw, int sh)
{
    /* The longest side to FIT, never more than MAX_UPSCALE times. */
    int big = sw > sh ? sw : sh;
    int target = FIT;
    if (big * MAX_UPSCALE < target) target = big * MAX_UPSCALE;
    s_sw = sw;
    s_sh = sh;
    s_dw = (sw * target + big / 2) / big;
    s_dh = (sh * target + big / 2) / big;
    if (s_dw < 1) s_dw = 1;
    if (s_dh < 1) s_dh = 1;
}

static bool make_tables(void)
{
    s_xs = heap_caps_malloc((size_t)(s_sw + 1) * sizeof(uint16_t), MUSE_BIG_CAPS);
    s_ys = heap_caps_malloc((size_t)(s_sh + 1) * sizeof(uint16_t), MUSE_BIG_CAPS);
    if (!s_xs || !s_ys) return false;
    for (int x = 0; x <= s_sw; x++) s_xs[x] = (uint16_t)((x * s_dw + s_sw / 2) / s_sw);
    for (int y = 0; y <= s_sh; y++) s_ys[y] = (uint16_t)((y * s_dh + s_sh / 2) / s_sh);
    s_xs[s_sw] = (uint16_t)s_dw;
    s_ys[s_sh] = (uint16_t)s_dh;
    return true;
}

static const char *load_gif(const char *path)
{
    const char *why = NULL;
    s_data = read_file(path, &s_len, &why);
    if (!s_data) return why;
    s_gif = heap_caps_calloc(1, sizeof(GIFIMAGE), MUSE_BIG_CAPS);
    if (!s_gif) return "Not enough memory";
    GIF_begin(s_gif, GIF_PALETTE_RGB888);
    if (!GIF_openRAM(s_gif, s_data, (int)s_len, draw_line)) {
        return GIF_getLastError(s_gif) == GIF_TOO_WIDE ? "Too wide to play (over 480 px)" : "Not a GIF it can play";
    }
    int w = GIF_getCanvasWidth(s_gif), h = GIF_getCanvasHeight(s_gif);
    if (w <= 0 || h <= 0) return "Not a GIF it can play";
    layout(w, h);
    if (!make_tables()) return "Not enough memory";
    s_buf = lv_draw_buf_create((uint32_t)s_dw, (uint32_t)s_dh, LV_COLOR_FORMAT_RGB565A8, LV_STRIDE_AUTO);
    if (!s_buf) return "Not enough memory";
    s_rgb = (uint16_t *)s_buf->data;
    s_rgb_stride = (int)(s_buf->header.stride / 2);
    s_alpha = s_buf->data + (size_t)s_buf->header.stride * s_dh;
    memset(s_alpha, 0, (size_t)s_dw * s_dh);   /* starts see-through */
    s_restart = false;
    s_fails = 0;
    lv_image_set_src(s_img, s_buf);
    s_timer = lv_timer_create(next_frame, 100, NULL);
    next_frame(s_timer);
    ESP_LOGI(TAG, "%s: %dx%d shown at %dx%d", path, w, h, s_dw, s_dh);
    return NULL;
}

static const char *load_jpeg(const char *path)
{
    const char *why = NULL;
    size_t len;
    uint8_t *jpg = read_file(path, &len, &why);
    if (!jpg) return why;
    muse_np_art_t art;
    bool ok = muse_np_decode(jpg, len, FIT, &art);
    heap_caps_free(jpg);
    if (!ok) return "Not a JPEG it can show";
    s_still_px = art.px;
    memset(&s_still, 0, sizeof(s_still));
    s_still.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_still.header.cf = LV_COLOR_FORMAT_RGB565;
    s_still.header.w = (uint32_t)art.w;
    s_still.header.h = (uint32_t)art.h;
    s_still.header.stride = (uint32_t)art.w * 2;
    s_still.data = (const uint8_t *)art.px;
    s_still.data_size = (uint32_t)art.w * art.h * 2;
    lv_image_set_src(s_img, &s_still);
    return NULL;
}

/* ---------------------------------------------------------------- the page */

static void show_caption(void)
{
    s_caption_until = esp_timer_get_time() + CAPTION_US;
    lv_obj_remove_flag(s_name, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flag(s_count, LV_OBJ_FLAG_HIDDEN, s_n < 2);
}

static void message(const char *title, const char *detail)
{
    lv_label_set_text(s_msg, title);
    lv_label_set_text(s_msg2, detail ? detail : "");
    lv_obj_remove_flag(s_msg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flag(s_msg2, LV_OBJ_FLAG_HIDDEN, !detail);
}

static void show(int i)
{
    unload();
    lv_obj_add_flag(s_msg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_msg2, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_name, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_count, LV_OBJ_FLAG_HIDDEN);
    if (s_sd != BUDDY_SD_READY) {
        message(s_sd == BUDDY_SD_BAD ? "Card unreadable" : "No card", s_sd == BUDDY_SD_BAD ? "Format it as FAT32" : "Insert a microSD card");
        return;
    }
    if (s_n == 0) {
        message("No media", "Put GIFs or JPEGs in\nMedia on the card");
        return;
    }
    if (i < 0) i = 0;
    if (i >= s_n) i = s_n - 1;
    s_cur = i;
    char path[160];
    snprintf(path, sizeof(path), "%s/" DIR_NAME "/%s", buddy_sd_root(), s_items[i]);
    const char *why = is_gif(s_items[i]) ? load_gif(path) : load_jpeg(path);
    if (why) {
        ESP_LOGW(TAG, "%s: %s", path, why);
        unload();
        message(why, NULL);
    }

    /* The name without its extension (no spaces in names sent over Wi-Fi),
     * and where it is in the list. */
    char name[NAME_MAX_LEN];
    snprintf(name, sizeof(name), "%s", s_items[i]);
    char *dot = strrchr(name, '.');
    if (dot && dot != name) *dot = '\0';
    for (char *c = name; *c; c++) if (*c == '-' || *c == '_') *c = ' ';   /* Scuba-Cat: Scuba Cat */
    lv_label_set_text(s_name, name);
    lv_label_set_text_fmt(s_count, "%d of %d", i + 1, s_n);
    show_caption();
}

static int by_name(const void *a, const void *b)
{
    return strcasecmp((const char *)a, (const char *)b);
}

static void scan(void)
{
    s_n = 0;
    if (!s_items || s_sd != BUDDY_SD_READY) return;
    char dir[96];
    snprintf(dir, sizeof(dir), "%s/" DIR_NAME, buddy_sd_root());
    DIR *d = opendir(dir);
    if (!d) {
        mkdir(dir, 0775);   /* so it's there to put things in */
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) && s_n < MAX_ITEMS) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= NAME_MAX_LEN) continue;
        if (!is_gif(e->d_name) && !is_jpeg(e->d_name)) continue;
        snprintf(s_items[s_n++], NAME_MAX_LEN, "%s", e->d_name);
    }
    closedir(d);
    qsort(s_items, (size_t)s_n, NAME_MAX_LEN, by_name);
}

static void paint_backdrop(void)
{
    static uint16_t checker_px[32 * 32];
    static lv_image_dsc_t checker;
    if (!checker.data) {
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 32; x++) {
                bool light = ((x / 16) ^ (y / 16)) & 1;
                checker_px[y * 32 + x] = light ? 0x4a69 : 0x2945;   /* #4c4c4c, #2a2a2a */
            }
        }
        checker.header.magic = LV_IMAGE_HEADER_MAGIC;
        checker.header.cf = LV_COLOR_FORMAT_RGB565;
        checker.header.w = checker.header.h = 32;
        checker.header.stride = 64;
        checker.data = (const uint8_t *)checker_px;
        checker.data_size = sizeof(checker_px);
    }
    lv_obj_set_style_bg_image_src(s_back, s_bg == BG_CHECKER ? &checker : NULL, 0);
    lv_obj_set_style_bg_image_tiled(s_back, s_bg == BG_CHECKER, 0);
    if (s_bg == BG_GLOW) {
        uint32_t c = bui_accent();
        uint32_t top = ((c >> 16 & 255) * 70 / 100) << 16 | ((c >> 8 & 255) * 70 / 100) << 8 | (c & 255) * 70 / 100;
        lv_obj_set_style_bg_color(s_back, lv_color_hex(top), 0);
        lv_obj_set_style_bg_grad_color(s_back, lv_color_hex(0x0a0a0c), 0);
        lv_obj_set_style_bg_grad_dir(s_back, LV_GRAD_DIR_VER, 0);
    } else {
        lv_obj_set_style_bg_color(s_back, lv_color_black(), 0);
        lv_obj_set_style_bg_grad_dir(s_back, LV_GRAD_DIR_NONE, 0);
    }
}

static void on_tap(lv_event_t *e)
{
    (void)e;
    /* Not the lift of a swipe: nothing scrolls here, so LVGL clicks after one
     * too, and every swipe to the next picture changed the backdrop. */
    lv_indev_t *in = lv_indev_active();
    if (in && (lv_indev_get_gesture_dir(in) != LV_DIR_NONE || lv_indev_get_press_moved(in))) return;
    s_bg = (s_bg + 1) % BG_COUNT;
    paint_backdrop();
    if (s_n > 0 && s_sd == BUDDY_SD_READY) {
        lv_label_set_text(s_count, BG_NAMES[s_bg]);
        show_caption();
        lv_obj_remove_flag(s_count, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_gesture(lv_event_t *e)
{
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
    if (d == LV_DIR_LEFT && s_cur + 1 < s_n) {
        lv_event_stop_bubbling(e);
        show(s_cur + 1);
    } else if (d == LV_DIR_RIGHT && s_cur > 0) {
        lv_event_stop_bubbling(e);
        show(s_cur - 1);
    } else if (d == LV_DIR_RIGHT) {
        /* On the first, back to the apps, as in every other app. */
        lv_indev_wait_release(lv_indev_active());
        lv_event_stop_bubbling(e);
        bui_nav_pop();
    }
}

void muse_gallery_build(lv_obj_t *page)
{
    s_page = page;
    lv_obj_add_flag(lv_obj_get_child(page, 0), LV_OBJ_FLAG_HIDDEN);   /* no title: the picture is it */
    if (!s_items) s_items = heap_caps_calloc(MAX_ITEMS, NAME_MAX_LEN, MUSE_BIG_CAPS);

    s_back = lv_obj_create(page);
    lv_obj_remove_style_all(s_back);
    lv_obj_set_size(s_back, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_back, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_style_bg_opa(s_back, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_back, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_back, on_tap, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_back, on_gesture, LV_EVENT_GESTURE, NULL);
    paint_backdrop();

    s_img = lv_image_create(s_back);
    lv_obj_center(s_img);
    lv_obj_remove_flag(s_img, LV_OBJ_FLAG_CLICKABLE);

    s_name = bui_text(s_back, BUI_HEADLINE, 0xffffff, "");
    lv_obj_set_width(s_name, 240);
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(s_name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_name, LV_ALIGN_BOTTOM_MID, 0, -58);
    s_count = bui_text(s_back, BUI_FOOTNOTE, 0xc7c7cc, "");
    lv_obj_align(s_count, LV_ALIGN_BOTTOM_MID, 0, -36);
    for (lv_obj_t *o = s_name; o; o = o == s_name ? s_count : NULL) {
        lv_obj_set_style_text_opa(o, LV_OPA_COVER, 0);
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }

    s_msg = bui_text(s_back, BUI_HEADLINE, 0xffffff, "");
    lv_obj_align(s_msg, LV_ALIGN_CENTER, 0, -14);
    s_msg2 = bui_text(s_back, BUI_FOOTNOTE, 0xaeaeb2, "");
    lv_obj_set_style_text_align(s_msg2, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_msg2, LV_ALIGN_CENTER, 0, 22);
    lv_obj_add_flag(s_msg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_msg2, LV_OBJ_FLAG_HIDDEN);

    s_sd = buddy_sd_state();
    scan();
    show(0);
}

void muse_gallery_tick(void)
{
    if (!s_page) return;
    buddy_sd_state_t sd = buddy_sd_state();
    if (sd != s_sd) {
        s_sd = sd;
        scan();
        show(0);
    }
    if (s_caption_until && esp_timer_get_time() > s_caption_until) {
        s_caption_until = 0;
        lv_obj_add_flag(s_name, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_count, LV_OBJ_FLAG_HIDDEN);
    }
}

void muse_gallery_close(void)
{
    unload();
    heap_caps_free(s_items);
    s_items = NULL;
    s_n = s_cur = 0;
    s_caption_until = 0;
    s_page = s_back = s_img = s_name = s_count = s_msg = s_msg2 = NULL;
}

/*
 * The charging screen: the round screen filled with water up to the battery's
 * level, two layers of waves drifting slowly across its surface, and the
 * level in big light numerals that stay put. Green, amber below 20 %, red
 * below 10 %. It comes up when you plug in (and after a while idle on the
 * face while it charges); a touch, unplugging, talking or sleep ends it.
 *
 * It's drawn straight to the panel (muse_board->draw_frame), LVGL's drawing
 * off meanwhile, as page swipes are (muse_scroll.c): a first whole frame, then
 * each step only the rows round the moving surface, about 40 of 466, so it
 * stays smooth for a few ms a frame.
 */
#include "muse_charge_view.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_board.h"
#include "muse_state.h"

static const char *TAG = "muse_charge";

#define FRAME_MS 33
#define TEXT_W 300
#define TEXT_H 112
#define SUB_H 30
#define TEXT_Y 118         /* the numerals' box top */
#define SUB_Y (TEXT_Y + TEXT_H + 2)
#define AMP_FRONT 11.0f    /* px each side of the level */
#define AMP_BACK 9.0f
#define BACK_RISE 7.0f     /* the back wave sits a little higher */

static bool s_on;
static lv_timer_t *s_timer;
static lv_obj_t *s_catch;          /* swallows the touch that ends it */
static int s_w, s_h;
static float s_level, s_target;    /* surface height, px from the bottom */
static int s_pct = -1;
static bool s_charging;
static int64_t s_t0;
static int s_band_lo, s_band_hi;   /* rows sent last frame */
static uint8_t *s_text, *s_sub;    /* A8: the numerals, the word under them */
static bool s_text_dirty;
static float s_t;
static int s_style = MUSE_CHARGE_WAVES;
/* This frame's surfaces, one height a column (worked out once a frame, not a pixel). */
EXT_RAM_BSS_ATTR static float s_fy[512];
EXT_RAM_BSS_ATTR static float s_by[512];

/* ---- text into A8 ---- */

static void glyphs(uint8_t *dst, int w, int h, const lv_font_t *font, const char *str)
{
    memset(dst, 0, (size_t)w * h);
    /* Width first, to centre it. */
    int total = 0;
    for (const char *p = str; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(font, &g, (uint32_t)(unsigned char)*p, (uint32_t)(unsigned char)p[1])) total += g.adv_w;
    }
    lv_draw_buf_t *buf = lv_draw_buf_create(128, 128, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
    if (!buf) return;
    int pen = (w - total) / 2;
    int top = (h - (int)lv_font_get_line_height(font)) / 2;
    for (const char *p = str; *p; p++) {
        lv_font_glyph_dsc_t g;
        if (!lv_font_get_glyph_dsc(font, &g, (uint32_t)(unsigned char)*p, (uint32_t)(unsigned char)p[1])) continue;
        /* It hands back the draw buffer it decoded the glyph into (A8): plain
         * fonts' rows at the A8 stride, compressed ones' packed. */
        const lv_draw_buf_t *out = g.box_w && g.box_h ? lv_font_get_glyph_bitmap(&g, buf) : NULL;
        const uint8_t *bm = out ? out->data : NULL;
        if (bm && g.box_w <= 128 && g.box_h <= 128) {
            const lv_font_fmt_txt_dsc_t *fd = font->dsc;
            int stride = fd && fd->bitmap_format == LV_FONT_FMT_TXT_PLAIN
                             ? (int)lv_draw_buf_width_to_stride(g.box_w, LV_COLOR_FORMAT_A8)
                             : g.box_w;
            int gx = pen + g.ofs_x, gy = top + (int)font->line_height - font->base_line - g.box_h - g.ofs_y;
            for (int y = 0; y < g.box_h; y++) {
                int ty = gy + y;
                if (ty < 0 || ty >= h) continue;
                for (int x = 0; x < g.box_w; x++) {
                    int tx = gx + x;
                    if (tx >= 0 && tx < w && bm[y * stride + x] > dst[ty * w + tx]) dst[ty * w + tx] = bm[y * stride + x];
                }
            }
        }
        pen += g.adv_w;
    }
    lv_draw_buf_destroy(buf);
}

static void make_text(void)
{
    char b[16];
    snprintf(b, sizeof(b), "%d%%", s_pct < 0 ? 0 : s_pct);
    glyphs(s_text, TEXT_W, TEXT_H, bui_numerals_font(), b);
    glyphs(s_sub, TEXT_W, SUB_H, bui_font(BUI_SUBHEADLINE), s_charging ? (s_pct >= 99 ? "Charged" : "Charging") : "On battery");
    s_text_dirty = false;
}

/* ---- the picture ---- */

static inline float front_y(float x, float t)
{
    return (float)s_h - s_level + AMP_FRONT * 0.62f * sinf(x * 0.0273f + t * 0.9f) + AMP_FRONT * 0.38f * sinf(x * 0.0524f - t * 1.3f);
}

static inline float back_y(float x, float t)
{
    return (float)s_h - s_level - BACK_RISE + AMP_BACK * 0.6f * sinf(x * 0.0349f - t * 0.7f + 1.0f) +
           AMP_BACK * 0.4f * sinf(x * 0.0698f + t * 1.1f);
}

static inline uint16_t rgb(int r, int g, int b) { return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3); }

static inline uint16_t mix(uint16_t a, uint16_t b, int k)   /* k: 0..256 of b */
{
    int r = ((a >> 11) * (256 - k) + (b >> 11) * k) >> 8;
    int g = (((a >> 5) & 63) * (256 - k) + ((b >> 5) & 63) * k) >> 8;
    int bl = ((a & 31) * (256 - k) + (b & 31) * k) >> 8;
    return (uint16_t)(r << 11 | g << 5 | bl);
}

/* The water's colour at a depth below its surface, by the level. */
static void palette(int pct, int *r, int *g, int *b)
{
    if (pct < 10) { *r = 255; *g = 69; *b = 58; }
    else if (pct < 20) { *r = 255; *g = 159; *b = 10; }
    else { *r = 48; *g = 209; *b = 88; }
}

static void fill(uint8_t *dst, int stride, int row, int rows, void *arg)
{
    int y0 = *(int *)arg;
    int pr, pg, pb;
    palette(s_pct, &pr, &pg, &pb);
    uint16_t surf = rgb(pr, pg, pb);
    uint16_t deep = rgb(pr * 62 / 100, pg * 62 / 100, pb * 62 / 100);   /* a gentle fall, not a plunge */
    uint16_t backc = rgb(pr * 45 / 100, pg * 45 / 100, pb * 45 / 100);
    uint16_t ink = rgb(pr * 14 / 100, pg * 14 / 100, pb * 14 / 100);
    for (int i = 0; i < rows; i++) {
        int y = y0 + row + i;
        uint16_t *out = (uint16_t *)(dst + (size_t)i * stride);
        bool in_text = y >= TEXT_Y && y < TEXT_Y + TEXT_H, in_sub = y >= SUB_Y && y < SUB_Y + SUB_H;
        const uint8_t *trow = in_text ? s_text + (y - TEXT_Y) * TEXT_W : in_sub ? s_sub + (y - SUB_Y) * TEXT_W : NULL;
        int tx0 = (s_w - TEXT_W) / 2;
        for (int x = 0; x < s_w; x++) {
            float fy = s_fy[x], by = s_by[x];
            float yy = (float)y + 0.5f;
            uint16_t c = 0;
            /* The back wave, dim, where it shows above the front one. */
            float kb = yy - by + 0.5f;
            if (kb > 0) c = mix(0, backc, kb >= 1 ? 256 : (int)(kb * 256));
            float kf = yy - fy + 0.5f;
            bool wet = kf > 0.5f;
            if (kf > 0) {
                /* Darker toward the bottom of the screen: by the row, not the depth
                 * below the surface, so rows the surface has left never change. */
                int k = y * 256 / s_h;
                uint16_t water = mix(surf, deep, k);
                c = kf >= 1 ? water : mix(c, water, (int)(kf * 256));
            }
            if (trow) {
                int tx = x - tx0;
                /* White over the dark; under the water, cut out of it in deep green. */
                if (tx >= 0 && tx < TEXT_W && trow[tx]) c = mix(c, wet ? ink : 0xffff, trow[tx] + (trow[tx] >> 7));
            }
            out[x] = (uint16_t)(c >> 8 | c << 8);   /* the panel's byte order */
        }
    }
}

static void surfaces(void)
{
    for (int x = 0; x < s_w && x < 512; x++) {
        s_fy[x] = front_y((float)x, s_t);
        s_by[x] = back_y((float)x, s_t);
    }
}

/* ---- the glow bar ---- */

#define BAR_W 300
#define BAR_H 34
#define BAR_Y 300          /* its middle */
#define GLOW 22            /* how far the glow reaches out from it */

static void fill_bar(uint8_t *dst, int stride, int row, int rows, void *arg)
{
    int y0 = *(int *)arg;
    int pr, pg, pb;
    palette(s_pct, &pr, &pg, &pb);
    float breathe = 0.85f + 0.15f * sinf(s_t * 2.1f);
    int lvl = s_pct < 0 ? 0 : s_pct > 100 ? 100 : s_pct;
    float x0 = (float)(s_w - BAR_W) / 2, r = BAR_H / 2.0f;
    float fill_end = x0 + r * 2 + (BAR_W - r * 2) * lvl / 100.0f;   /* the filled capsule's right end */
    float shine = x0 + fmodf(s_t * 120.0f, (float)BAR_W + 160) - 80;   /* a slow shimmer along it */
    uint16_t track = rgb(38, 38, 42);
    for (int i = 0; i < rows; i++) {
        int y = y0 + row + i;
        uint16_t *out = (uint16_t *)(dst + (size_t)i * stride);
        bool in_text = y >= TEXT_Y && y < TEXT_Y + TEXT_H, in_sub = y >= SUB_Y && y < SUB_Y + SUB_H;
        const uint8_t *trow = in_text ? s_text + (y - TEXT_Y) * TEXT_W : in_sub ? s_sub + (y - SUB_Y) * TEXT_W : NULL;
        int tx0 = (s_w - TEXT_W) / 2;
        float dy = fabsf((float)y + 0.5f - BAR_Y);
        for (int x = 0; x < s_w; x++) {
            uint16_t c = 0;
            float px = (float)x + 0.5f;
            if (dy < r + GLOW && px > x0 - GLOW && px < x0 + BAR_W + GLOW) {
                /* Distance to the whole track and to the filled part (capsules). */
                float cx_t = px < x0 + r ? x0 + r : px > x0 + BAR_W - r ? x0 + BAR_W - r : px;
                float dt = sqrtf((px - cx_t) * (px - cx_t) + dy * dy) - r;
                float cx_f = px < x0 + r ? x0 + r : px > fill_end - r ? fill_end - r : px;
                float df = lvl > 0 ? sqrtf((px - cx_f) * (px - cx_f) + dy * dy) - r : 1e9f;
                if (dt < 0.5f) c = mix(0, track, dt <= -0.5f ? 256 : (int)((0.5f - dt) * 256));
                if (df < 0.5f) {
                    /* The fill: bright, a whiter core, the shimmer passing. */
                    float core = 1 - fminf(dy / r, 1.0f);
                    float sh = expf(-(px - shine) * (px - shine) / 900.0f);
                    float w = 0.18f * core * core + 0.35f * sh;
                    int R = pr + (int)((255 - pr) * w), G = pg + (int)((255 - pg) * w), B = pb + (int)((255 - pb) * w);
                    uint16_t f = rgb(R, G, B);
                    c = df <= -0.5f ? f : mix(c, f, (int)((0.5f - df) * 256));
                } else if (df < GLOW) {
                    /* The glow round it, falling off softly. */
                    float g = 1 - df / GLOW;
                    g = g * g * 0.55f * breathe;
                    c = mix(c, rgb(pr, pg, pb), (int)(g * 256));
                }
            }
            if (trow) {
                int tx = x - tx0;
                if (tx >= 0 && tx < TEXT_W && trow[tx]) c = mix(c, 0xffff, trow[tx] + (trow[tx] >> 7));
            }
            out[x] = (uint16_t)(c >> 8 | c << 8);
        }
    }
}

static void send_rows(int y1, int y2)
{
    if (y1 < 0) y1 = 0;
    if (y2 > s_h) y2 = s_h;
    if (y2 <= y1) return;
    static int y0;
    y0 = y1;
    muse_board->draw_frame(0, y1, s_w, y2, 8, s_style == MUSE_CHARGE_BAR ? fill_bar : fill, &y0);
}

static void on_frame(lv_timer_t *t)
{
    (void)t;
    if (!s_on) return;
    int64_t now = esp_timer_get_time();
    s_t = (float)(now - s_t0) / 1e6f;
    if (s_style == MUSE_CHARGE_BAR) {
        /* Only the bar and its glow move. */
        if (s_text_dirty) {
            make_text();
            send_rows(TEXT_Y, SUB_Y + SUB_H);
        }
        send_rows(BAR_Y - BAR_H / 2 - GLOW, BAR_Y + BAR_H / 2 + GLOW + 1);
        return;
    }
    /* The level eases to where it should be (a rise on showing). */
    s_level += (s_target - s_level) * 0.08f;
    if (fabsf(s_target - s_level) < 0.3f) s_level = s_target;
    surfaces();
    float top = (float)s_h - s_level - BACK_RISE - AMP_BACK - 2, bot = (float)s_h - s_level + AMP_FRONT + 2;
    int lo = (int)floorf(top), hi = (int)ceilf(bot) + 1;
    if (s_text_dirty) {
        make_text();
        send_rows(TEXT_Y, SUB_Y + SUB_H);
    }
    /* This frame's band and last frame's (what it leaves behind). */
    int a = lo < s_band_lo ? lo : s_band_lo, b = hi > s_band_hi ? hi : s_band_hi;
    if (b - a > 160) {
        send_rows(lo, hi);   /* moved a long way: both, apart */
        send_rows(s_band_lo, s_band_hi);
    } else {
        send_rows(a, b);
    }
    s_band_lo = lo;
    s_band_hi = hi;
}

static void on_touch(lv_event_t *e)
{
    (void)e;
    muse_state_poke();   /* it's been touched: not idle, so it stays down a while */
    muse_charge_view_hide();
}

void muse_charge_view_set(int pct, bool charging)
{
    if (pct != s_pct || charging != s_charging) {
        s_pct = pct;
        s_charging = charging;
        s_text_dirty = true;
        s_target = (float)s_h * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100.0f;
    }
}

bool muse_charge_view_showing(void) { return s_on; }

bool muse_charge_view_show(int style, int pct, bool charging)
{
    if (s_on) return true;
    s_style = style;
    if (!muse_board->draw_frame) return false;
    lv_display_t *d = lv_display_get_default();
    s_w = lv_display_get_horizontal_resolution(d);
    s_h = lv_display_get_vertical_resolution(d);
    if (!s_text) s_text = heap_caps_malloc(TEXT_W * TEXT_H, MALLOC_CAP_SPIRAM);
    if (!s_sub) s_sub = heap_caps_malloc(TEXT_W * SUB_H, MALLOC_CAP_SPIRAM);
    if (!s_text || !s_sub) return false;
    s_pct = -2;
    muse_charge_view_set(pct, charging);
    make_text();
    s_level = 0;   /* rises to it */
    s_t0 = esp_timer_get_time();
    s_t = 0;
    s_on = true;
    /* A touch anywhere ends it, and goes no further. */
    s_catch = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_catch);
    lv_obj_set_size(s_catch, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_catch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_catch, on_touch, LV_EVENT_PRESSED, NULL);
    lv_refr_now(d);   /* what LVGL had pending goes now, not over the first frame */
    lv_display_enable_invalidation(d, false);
    surfaces();
    send_rows(0, s_h);   /* the whole of it once */
    s_band_lo = s_h - 4;
    s_band_hi = s_h;
    if (!s_timer) s_timer = lv_timer_create(on_frame, FRAME_MS, NULL);
    else lv_timer_resume(s_timer);
    ESP_LOGI(TAG, "charging screen at %d%%", pct);
    return true;
}

void muse_charge_view_hide(void)
{
    if (!s_on) return;
    s_on = false;
    if (s_timer) lv_timer_pause(s_timer);
    if (s_catch) {
        lv_obj_delete_async(s_catch);
        s_catch = NULL;
    }
    lv_display_t *d = lv_display_get_default();
    lv_display_enable_invalidation(d, true);
    lv_obj_invalidate(lv_screen_active());   /* LVGL's again */
    ESP_LOGI(TAG, "charging screen off");
}

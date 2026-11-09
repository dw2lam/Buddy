/*
 * Weather, the way the iPhone's app shows it: the sky itself is the
 * background, alive with the weather (drifting cloud, falling rain or snow,
 * twinkling stars, a breathing sun, the odd flash of lightning), tinted for
 * day, night and the hour round sunrise and sunset. Over it, where you are,
 * the temperature in big light numerals, the next hours and the next days.
 *
 * The data is core/buddy_weather (Open-Meteo, no key), located by GPS when
 * there's a fix and by the network address when not, so there's nothing to
 * set up. It refreshes every half hour while the screen is on.
 */
#include "muse_weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buddy_gps.h"
#include "buddy_ui.h"
#include "buddy_weather.h"
#include "esp_heap_caps.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "esp_random.h"
#include "muse_ui.h"
#include "muse_wifi.h"

/* ---- the data ---- */

static bool gps_location(double *lat, double *lon)
{
    buddy_gps_status_t g;
    buddy_gps_status(&g);
    if (!g.fix.valid) return false;
    *lat = g.fix.lat;
    *lon = g.fix.lon;
    return true;
}

static bool online(void) { return muse_wifi_connected(); }

void muse_weather_start(void)
{
    buddy_weather_start(&(buddy_weather_config_t){
        .location = gps_location,
        .online = online,
        .paused = muse_ui_dark,
        .cache_path = "/sdcard/weather.json",
        .stack_in_psram = true,
    });
}

/* ---- the sky ---- */

typedef enum { SKY_CLEAR, SKY_PARTLY, SKY_CLOUDY, SKY_FOG, SKY_RAIN, SKY_SNOW, SKY_STORM } sky_kind_t;

typedef struct {
    sky_kind_t kind;
    bool day, dusk;
    buddy_weather_intensity_t heavy;
} scene_t;

static sky_kind_t kind_of(buddy_weather_icon_t i)
{
    switch (i) {
    case BUDDY_WEATHER_ICON_SUN:
    case BUDDY_WEATHER_ICON_MOON: return SKY_CLEAR;
    case BUDDY_WEATHER_ICON_PARTLY: return SKY_PARTLY;
    case BUDDY_WEATHER_ICON_CLOUD: return SKY_CLOUDY;
    case BUDDY_WEATHER_ICON_FOG: return SKY_FOG;
    case BUDDY_WEATHER_ICON_DRIZZLE:
    case BUDDY_WEATHER_ICON_RAIN: return SKY_RAIN;
    case BUDDY_WEATHER_ICON_SNOW: return SKY_SNOW;
    case BUDDY_WEATHER_ICON_STORM: return SKY_STORM;
    }
    return SKY_CLEAR;
}

/* Top and bottom of the sky. */
static void sky_colors(const scene_t *s, uint32_t *top, uint32_t *bottom)
{
    static const uint32_t DAY[][2] = {
        [SKY_CLEAR] = { 0x2b6cc4, 0x6bb3ef }, [SKY_PARTLY] = { 0x3a72bd, 0x8fb4da },
        [SKY_CLOUDY] = { 0x5a6f87, 0x93a5b8 }, [SKY_FOG] = { 0x7a838b, 0xa8afb5 },
        [SKY_RAIN] = { 0x3e4c5b, 0x6a7987 },   [SKY_SNOW] = { 0x7d91a6, 0xb6c4d2 },
        [SKY_STORM] = { 0x23282f, 0x464e59 },
    };
    static const uint32_t NIGHT[][2] = {
        [SKY_CLEAR] = { 0x040a1c, 0x1b2a4c }, [SKY_PARTLY] = { 0x0a1124, 0x26324c },
        [SKY_CLOUDY] = { 0x151b24, 0x2e3946 }, [SKY_FOG] = { 0x22262a, 0x3b4045 },
        [SKY_RAIN] = { 0x10151b, 0x29323c },   [SKY_SNOW] = { 0x1c2532, 0x394656 },
        [SKY_STORM] = { 0x0d1014, 0x262b33 },
    };
    if (s->dusk && (s->kind == SKY_CLEAR || s->kind == SKY_PARTLY)) {
        *top = 0x34509a;   /* the hour round sunrise and sunset */
        *bottom = 0xe9995b;
        return;
    }
    const uint32_t *c = s->day ? DAY[s->kind] : NIGHT[s->kind];
    *top = c[0];
    *bottom = c[1];
}

/* ---- the artwork: soft sprites on the card (scripts/gen_weather_art.py) ---- */

#define ART_DIR "/sdcard/buddy/weather/"

typedef struct {
    const char *name;
    lv_image_dsc_t dsc;
    uint8_t *buf;
} art_t;

static art_t s_art[] = {
    { .name = "cloud0" }, { .name = "cloud1" }, { .name = "cloud2" }, { .name = "cloud3" }, { .name = "sun" }, { .name = "moon" }, { .name = "star" }, { .name = "flake" },
    { .name = "drop" }, { .name = "fog" }, { .name = "bolt" },
    { .name = "i_sun" }, { .name = "i_moon" }, { .name = "i_partly_day" }, { .name = "i_partly_night" }, { .name = "i_cloud" }, { .name = "i_fog" },
    { .name = "i_drizzle" }, { .name = "i_rain" }, { .name = "i_snow" }, { .name = "i_storm" },
};
#define ART_COUNT (int)(sizeof(s_art) / sizeof(s_art[0]))

/* A file is "BIMG", width, height (u16), colour format, 3 spare, then the
 * RGB565 plane and the alpha plane: LVGL's RGB565A8 as it is. */
static const lv_image_dsc_t *art(const char *name)
{
    for (int i = 0; i < ART_COUNT; i++) {
        art_t *a = &s_art[i];
        if (strcmp(a->name, name)) continue;
        if (a->buf) return &a->dsc;
        char path[64];
        snprintf(path, sizeof(path), ART_DIR "%s.bimg", name);
        FILE *f = fopen(path, "rb");
        if (!f) return NULL;
        uint8_t h[12];
        if (fread(h, 1, 12, f) != 12 || memcmp(h, "BIMG", 4) || h[8] != LV_COLOR_FORMAT_RGB565A8) {
            fclose(f);
            return NULL;
        }
        uint32_t w = h[4] | h[5] << 8, ht = h[6] | h[7] << 8, size = w * ht * 3;
        a->buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
        if (!a->buf || fread(a->buf, 1, size, f) != size) {
            heap_caps_free(a->buf);
            a->buf = NULL;
            fclose(f);
            return NULL;
        }
        fclose(f);
        a->dsc = (lv_image_dsc_t){
            .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8, .w = w, .h = ht, .stride = w * 2 },
            .data_size = size,
            .data = a->buf,
        };
        return &a->dsc;
    }
    return NULL;
}

static uint16_t *s_sky_px;
static lv_image_dsc_t s_sky_dsc;

/* Once the page (and every image showing these) is gone. */
static void art_free(void)
{
    for (int i = 0; i < ART_COUNT; i++) {
        if (!s_art[i].buf || !strncmp(s_art[i].name, "i_", 2)) continue;   /* icons stay: the face uses them */
        lv_image_cache_drop(&s_art[i].dsc);
        heap_caps_free(s_art[i].buf);
        s_art[i].buf = NULL;
    }
    if (s_sky_px) {
        lv_image_cache_drop(&s_sky_dsc);
        heap_caps_free(s_sky_px);
        s_sky_px = NULL;
    }
}

static lv_obj_t *blob(lv_obj_t *parent, int w, int h, uint32_t color, lv_opa_t opa)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    return o;
}

static int rnd(int lo, int hi) { return lo + (int)(esp_random() % (uint32_t)(hi - lo + 1)); }

static lv_obj_t *sprite(lv_obj_t *parent, const char *name)
{
    const lv_image_dsc_t *d = art(name);
    if (!d) return NULL;
    lv_obj_t *o = lv_image_create(parent);
    lv_image_set_src(o, d);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void tint(lv_obj_t *o, uint32_t color, lv_opa_t opa)
{
    if (!o) return;
    lv_obj_set_style_image_recolor(o, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(o, opa, 0);
}

/* A loop: the value runs 0..span forever; each sprite adds its own phase,
 * kept in its user data, so a crowd of them is spread out from the start. */
static void loop_x(void *obj, int32_t v)
{
    int32_t span = (int32_t)(intptr_t)lv_obj_get_user_data(obj) >> 16;
    int32_t phase = (int32_t)(intptr_t)lv_obj_get_user_data(obj) & 0xffff;
    lv_obj_set_style_translate_x(obj, (v + phase) % span - lv_obj_get_width(obj), 0);
}

static void loop_fall(void *obj, int32_t v)
{
    int32_t span = (int32_t)(intptr_t)lv_obj_get_user_data(obj) >> 16;
    int32_t phase = (int32_t)(intptr_t)lv_obj_get_user_data(obj) & 0xffff;
    lv_obj_set_style_translate_y(obj, (v + phase) % span - 60, 0);
}

static void loop_rain(void *obj, int32_t v)
{
    loop_fall(obj, v);
    lv_obj_set_style_translate_x(obj, lv_obj_get_style_translate_y(obj, 0) / 7, 0);   /* slanting in the wind */
}

static void set_opa(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }
static void set_tx(void *obj, int32_t v) { lv_obj_set_style_translate_x(obj, v, 0); }

static void run(lv_obj_t *o, lv_anim_exec_xcb_t cb, int32_t from, int32_t to, uint32_t ms, bool reverse,
                lv_anim_path_cb_t path)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    if (reverse) lv_anim_set_reverse_duration(&a, ms);
    lv_anim_set_path_cb(&a, path ? path : lv_anim_path_linear);
    lv_anim_start(&a);
}

static void looping(lv_obj_t *o, lv_anim_exec_xcb_t cb, int span, uint32_t ms)
{
    lv_obj_set_user_data(o, (void *)(intptr_t)((span << 16) | rnd(0, span - 1)));
    run(o, cb, 0, span, ms, false, NULL);
}

/* The sky itself: a vertical gradient, dithered so it doesn't band in 16-bit
 * colour, with a soft brightening where the sun or moon is. */

static void paint_sky(lv_obj_t *img, uint32_t top, uint32_t bottom, int glow_x, int glow_y, uint32_t glow, int glow_r)
{
    const int N = 466;
    if (!s_sky_px) s_sky_px = heap_caps_malloc(N * N * 2, MALLOC_CAP_SPIRAM);
    if (!s_sky_px) return;
    static const int8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    float tr = (top >> 16 & 255), tg = (top >> 8 & 255), tb = (top & 255);
    float br = (bottom >> 16 & 255), bg = (bottom >> 8 & 255), bb = (bottom & 255);
    float gr = (glow >> 16 & 255), gg = (glow >> 8 & 255), gb = (glow & 255);
    for (int y = 0; y < N; y++) {
        float t = (float)y / (N - 1);
        float r0 = tr + (br - tr) * t, g0 = tg + (bg - tg) * t, b0 = tb + (bb - tb) * t;
        for (int x = 0; x < N; x++) {
            float r = r0, g = g0, b = b0;
            if (glow_r > 0) {
                float dx = (float)(x - glow_x), dy = (float)(y - glow_y);
                float k = (dx * dx + dy * dy) / (float)(glow_r * glow_r);
                if (k < 1) {
                    k = (1 - k) * (1 - k) * 0.5f;
                    r += (gr - r) * k;
                    g += (gg - g) * k;
                    b += (gb - b) * k;
                }
            }
            float d = (BAYER[y & 3][x & 3] + 0.5f) / 16.0f;
            int R = (int)(r / 255.0f * 31 + d), G = (int)(g / 255.0f * 63 + d), B = (int)(b / 255.0f * 31 + d);
            s_sky_px[y * N + x] = (uint16_t)((LV_MIN(R, 31) << 11) | (LV_MIN(G, 63) << 5) | LV_MIN(B, 31));
        }
    }
    s_sky_dsc = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = N, .h = N, .stride = N * 2 },
        .data_size = N * N * 2,
        .data = (const uint8_t *)s_sky_px,
    };
    lv_image_set_src(img, &s_sky_dsc);
    lv_image_cache_drop(&s_sky_dsc);
}

static void clouds(lv_obj_t *sky, int n, int y0, int y1, uint32_t color, lv_opa_t tint_opa, lv_opa_t opa, int slow)
{
    for (int i = 0; i < n; i++) {
        char name[8];
        snprintf(name, sizeof(name), "cloud%d", rnd(0, 3));
        lv_obj_t *c = sprite(sky, name);
        if (!c) return;
        lv_obj_set_pos(c, 0, y0 + (y1 - y0) * i / LV_MAX(n - 1, 1) + rnd(-12, 12));
        lv_obj_set_style_opa(c, opa, 0);
        tint(c, color, tint_opa);
        /* Nearer ones (lower) drift faster: a little parallax. */
        looping(c, loop_x, 466 + lv_obj_get_width(c) + 40, (uint32_t)(slow * 1000 + rnd(0, 20000)));
    }
}

static void stars(lv_obj_t *sky, int n)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *st = sprite(sky, "star");
        if (!st) return;
        lv_obj_set_pos(st, rnd(40, 420), rnd(30, 250));
        run(st, set_opa, rnd(40, 120), 255, (uint32_t)rnd(1400, 3600), true, lv_anim_path_ease_in_out);
    }
}

static void rain(lv_obj_t *sky, int n, bool heavy)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = sprite(sky, "drop");
        if (!d) return;
        lv_obj_set_pos(d, rnd(-60, 450), 0);
        lv_obj_set_style_opa(d, (lv_opa_t)rnd(120, 255), 0);
        looping(d, loop_rain, 600, (uint32_t)(heavy ? rnd(380, 520) : rnd(560, 780)));
    }
}

static void snow(lv_obj_t *sky, int n)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *f = sprite(sky, "flake");
        if (!f) return;
        lv_obj_set_pos(f, rnd(10, 450), 0);
        lv_obj_set_style_opa(f, (lv_opa_t)rnd(140, 255), 0);
        looping(f, loop_fall, 600, (uint32_t)rnd(5500, 9500));
        int sway = rnd(6, 16);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, f);
        lv_anim_set_exec_cb(&a, set_tx);
        lv_anim_set_values(&a, -sway, sway);
        lv_anim_set_duration(&a, (uint32_t)rnd(1500, 2600));
        lv_anim_set_reverse_duration(&a, (uint32_t)rnd(1500, 2600));
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
}

static void fog(lv_obj_t *sky, bool day)
{
    for (int i = 0; i < 4; i++) {
        lv_obj_t *band = sprite(sky, "fog");
        if (!band) return;
        lv_obj_set_pos(band, 0, 70 + i * 85 + rnd(-10, 10));
        lv_obj_set_style_opa(band, (lv_opa_t)rnd(150, 230), 0);
        if (!day) tint(band, 0x8a9096, LV_OPA_60);
        looping(band, loop_x, 466 + 560, (uint32_t)rnd(35000, 60000));
    }
}

/* Lightning: now and then the sky flashes twice, a bolt in the first. */
static lv_obj_t *s_flash, *s_bolt;
static void flash_exec(void *obj, int32_t v)
{
    (void)obj;
    int o = v < 40 ? 140 : v < 70 ? 0 : v < 100 ? 100 : 0;
    lv_obj_set_style_bg_opa(s_flash, (lv_opa_t)o, 0);
    if (s_bolt) {
        if (v == 0) lv_obj_set_x(s_bolt, rnd(60, 300));
        lv_obj_set_style_opa(s_bolt, v < 60 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void lightning(lv_obj_t *sky)
{
    s_bolt = sprite(sky, "bolt");
    if (s_bolt) lv_obj_set_pos(s_bolt, 180, 40);
    s_flash = lv_obj_create(sky);
    lv_obj_remove_style_all(s_flash);
    lv_obj_remove_flag(s_flash, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_flash, 466, 466);
    lv_obj_set_style_bg_color(s_flash, lv_color_hex(0xe8eeff), 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_flash);
    lv_anim_set_exec_cb(&a, flash_exec);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_duration(&a, 7000);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&a, (uint32_t)rnd(1500, 5000));
    lv_anim_start(&a);
}

static void build_sky(lv_obj_t *sky, const scene_t *s)
{
    lv_obj_clean(sky);
    s_flash = s_bolt = NULL;
    uint32_t top, bottom;
    sky_colors(s, &top, &bottom);
    lv_obj_t *bg = lv_image_create(sky);
    lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    bool lit = s->kind == SKY_CLEAR || s->kind == SKY_PARTLY;
    if (lit && s->day) paint_sky(bg, top, bottom, 345, 130, s->dusk ? 0xffb070 : 0xa9d4ff, 230);
    else if (lit) paint_sky(bg, top, bottom, 350, 130, 0x2a3a66, 170);
    else paint_sky(bg, top, bottom, 0, 0, 0, 0);

    /* Grey for rain, slate for storms, moonlit blue-grey by night. */
    uint32_t cc = 0xffffff;
    lv_opa_t ct = 0;
    if (!s->day) { cc = 0x3a4458; ct = LV_OPA_60; }
    if (s->kind == SKY_RAIN || s->kind == SKY_SNOW) { cc = s->day ? 0x7d8896 : 0x3a4250; ct = s->day ? LV_OPA_40 : LV_OPA_60; }
    if (s->kind == SKY_STORM) { cc = 0x2c323c; ct = LV_OPA_70; }
    int drops = s->heavy == BUDDY_WEATHER_HEAVY ? 46 : s->heavy == BUDDY_WEATHER_MODERATE ? 32 : 20;

    if (lit) {
        if (s->day) {
            lv_obj_t *sn = sprite(sky, "sun");
            if (sn) {
                lv_obj_set_pos(sn, 345 - 130, 130 - 130);
                if (s->dusk) tint(sn, 0xff8a3c, LV_OPA_40);
                run(sn, set_opa, 205, 255, 2800, true, lv_anim_path_ease_in_out);   /* it breathes */
            }
        } else {
            stars(sky, s->kind == SKY_CLEAR ? 30 : 16);
            lv_obj_t *m = sprite(sky, "moon");
            if (m) lv_obj_set_pos(m, 350 - 65, 130 - 65);
        }
    }
    switch (s->kind) {
    case SKY_CLEAR: break;
    case SKY_PARTLY: clouds(sky, 2, 120, 200, cc, ct, s->day ? LV_OPA_COVER : LV_OPA_70, 55); break;
    case SKY_CLOUDY: clouds(sky, 3, -10, 170, cc, ct ? ct : LV_OPA_20, s->day ? LV_OPA_COVER : LV_OPA_70, 50); break;
    case SKY_FOG: fog(sky, s->day); break;
    case SKY_RAIN:
        clouds(sky, 3, -20, 160, cc, ct, LV_OPA_COVER, 45);
        rain(sky, drops, s->heavy == BUDDY_WEATHER_HEAVY);
        break;
    case SKY_SNOW:
        clouds(sky, 3, -20, 160, cc, ct, LV_OPA_COVER, 60);
        snow(sky, s->heavy == BUDDY_WEATHER_HEAVY ? 60 : 40);
        break;
    case SKY_STORM:
        clouds(sky, 3, -30, 150, cc, ct, LV_OPA_COVER, 40);
        rain(sky, 46, true);
        lightning(sky);
        break;
    }
}

/* ---- small condition icons, in colour, for the hours and days ---- */

static lv_obj_t *mini_icon(lv_obj_t *parent, buddy_weather_icon_t icon, bool day)
{
    static const char *const NAMES[] = {
        [BUDDY_WEATHER_ICON_SUN] = "i_sun",   [BUDDY_WEATHER_ICON_MOON] = "i_moon",
        [BUDDY_WEATHER_ICON_PARTLY] = NULL,   [BUDDY_WEATHER_ICON_CLOUD] = "i_cloud",
        [BUDDY_WEATHER_ICON_FOG] = "i_fog",   [BUDDY_WEATHER_ICON_DRIZZLE] = "i_drizzle",
        [BUDDY_WEATHER_ICON_RAIN] = "i_rain", [BUDDY_WEATHER_ICON_SNOW] = "i_snow",
        [BUDDY_WEATHER_ICON_STORM] = "i_storm",
    };
    const char *n = icon == BUDDY_WEATHER_ICON_PARTLY ? (day ? "i_partly_day" : "i_partly_night") : NAMES[icon];
    lv_obj_t *o = sprite(parent, n);
    if (!o) {
        /* No artwork on the card: keep the row's spacing. */
        o = lv_obj_create(parent);
        lv_obj_remove_style_all(o);
        lv_obj_set_size(o, 40, 40);
    }
    return o;
}

/* ---- the page ---- */

static void on_sky_deleted(lv_event_t *e);

static lv_obj_t *s_page, *s_sky, *s_body;
static scene_t s_scene;
static int64_t s_shown_observed = -1, s_shown_fetched = -2;
static bool s_shown_empty;

static lv_obj_t *text(lv_obj_t *parent, bui_text_style_t style, lv_opa_t opa, const char *s)
{
    lv_obj_t *l = bui_text(parent, style, 0xffffff, s);
    lv_obj_set_style_text_opa(l, opa, 0);
    return l;
}

static lv_obj_t *glass(lv_obj_t *parent, int w)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(c, w, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(c, 22, 0);
    lv_obj_set_style_bg_color(c, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_20, 0);
    lv_obj_set_style_pad_all(c, 14, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c, 8, 0);
    return c;
}

static void degrees(char *b, size_t n, float t) { snprintf(b, n, "%d\xC2\xB0", (int)lroundf(t)); }

static void clock_name(char *b, size_t n, int hour)
{
    int h = hour % 12 ? hour % 12 : 12;
    snprintf(b, n, "%d%s", h, hour < 12 ? "AM" : "PM");
}

static void build_body(const buddy_weather_t *w)
{
    lv_obj_clean(s_body);
    char b[48], b2[64];

    lv_obj_t *top = lv_obj_create(s_body);
    lv_obj_remove_style_all(top);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(top, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(top, 0, 0);
    lv_obj_t *place = text(top, BUI_TITLE, LV_OPA_COVER, w->place[0] ? w->place : w->from_gps ? "Here" : "My Location");
    lv_obj_set_style_pad_bottom(place, 6, 0);
    lv_obj_t *t = lv_label_create(top);
    degrees(b, sizeof(b), w->temp);
    lv_label_set_text(t, b);
    lv_obj_set_style_text_font(t, bui_numerals_font(), 0);
    lv_obj_set_style_text_color(t, lv_color_white(), 0);
    lv_obj_set_style_pad_left(t, 24, 0);   /* the degree sign hangs; centre the digits */
    text(top, BUI_BODY, LV_OPA_80, buddy_weather_code_name(w->code));
    if (w->n_days) {
        degrees(b, sizeof(b), w->days[0].max);
        degrees(b2, sizeof(b2), w->days[0].min);
        char hl[160];
        snprintf(hl, sizeof(hl), "H:%s  L:%s", b, b2);
        text(top, BUI_BODY, LV_OPA_COVER, hl);
    }

    /* The next hours. */
    if (w->n_hours) {
        lv_obj_t *card = glass(s_body, 330);
        lv_obj_t *row = lv_obj_create(card);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, 14, 0);
        lv_obj_set_scroll_dir(row, LV_DIR_HOR);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);
        for (int i = 0; i < w->n_hours; i++) {
            const buddy_weather_hour_t *h = &w->hours[i];
            lv_obj_t *col = lv_obj_create(row);
            lv_obj_remove_style_all(col);
            lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(col, 46, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(col, 6, 0);
            if (i == 0) snprintf(b, sizeof(b), "Now");
            else clock_name(b, sizeof(b), h->hour);
            text(col, BUI_FOOTNOTE, LV_OPA_COVER, b);
            mini_icon(col, buddy_weather_code_icon(h->code, h->is_day), h->is_day);
            degrees(b, sizeof(b), h->temp);
            text(col, BUI_HEADLINE, LV_OPA_COVER, b);
        }
    }

    /* The next days, each with its range against the week's. */
    if (w->n_days) {
        lv_obj_t *card = glass(s_body, 330);
        text(card, BUI_CAPTION, LV_OPA_60, "5-DAY FORECAST");
        float lo = w->days[0].min, hi = w->days[0].max;
        for (int i = 1; i < w->n_days; i++) {
            lo = fminf(lo, w->days[i].min);
            hi = fmaxf(hi, w->days[i].max);
        }
        float span = fmaxf(hi - lo, 1);
        static const char *const WDAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
        for (int i = 0; i < w->n_days; i++) {
            const buddy_weather_day_t *d = &w->days[i];
            lv_obj_t *row = lv_obj_create(card);
            lv_obj_remove_style_all(row);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(row, lv_pct(100), 44);
            lv_obj_t *n = text(row, BUI_HEADLINE, LV_OPA_COVER, i == 0 ? "Today" : WDAY[d->wday % 7]);
            lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
            lv_obj_t *ic = mini_icon(row, buddy_weather_code_icon(d->code, true), true);
            if (lv_obj_check_type(ic, &lv_image_class)) lv_image_set_scale(ic, 192);   /* 30 px in a list */
            lv_obj_align(ic, LV_ALIGN_LEFT_MID, 70, d->precip_prob >= 20 ? -8 : 0);
            if (d->precip_prob >= 20) {
                snprintf(b, sizeof(b), "%d%%", d->precip_prob);
                lv_obj_t *pp = bui_text(row, BUI_CAPTION, 0x5ac8fa, b);
                lv_obj_align(pp, LV_ALIGN_LEFT_MID, 74, 14);
            }
            degrees(b, sizeof(b), d->min);
            lv_obj_t *l = text(row, BUI_HEADLINE, LV_OPA_60, b);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 120, 0);
            degrees(b, sizeof(b), d->max);
            lv_obj_t *h = text(row, BUI_HEADLINE, LV_OPA_COVER, b);
            lv_obj_align(h, LV_ALIGN_RIGHT_MID, 0, 0);
            /* The bar: the week's range, this day's part of it lit cool to warm. */
            const int BX = 166, BW = 88;
            lv_obj_t *track = blob(row, BW, 5, 0x000000, LV_OPA_30);
            lv_obj_align(track, LV_ALIGN_LEFT_MID, BX, 0);
            int x0 = (int)((d->min - lo) / span * BW), x1 = (int)((d->max - lo) / span * BW);
            lv_obj_t *fill = blob(row, LV_MAX(x1 - x0, 6), 5, 0x5ac8fa, LV_OPA_COVER);
            lv_obj_set_style_bg_grad_color(fill, lv_color_hex(d->max > 25 ? 0xff9f0a : 0xffd60a), 0);
            lv_obj_set_style_bg_grad_dir(fill, LV_GRAD_DIR_HOR, 0);
            lv_obj_align(fill, LV_ALIGN_LEFT_MID, BX + x0, 0);
        }
    }

    /* A few details. */
    lv_obj_t *card = glass(s_body, 330);
    degrees(b, sizeof(b), w->feels_like);
    snprintf(b2, sizeof(b2), "Feels like %s", b);
    text(card, BUI_BODY, LV_OPA_COVER, b2);
    if (w->humidity >= 0) {
        snprintf(b, sizeof(b), "Humidity %d%%", w->humidity);
        text(card, BUI_BODY, LV_OPA_COVER, b);
    }
    static const char *const DIR[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    snprintf(b, sizeof(b), "Wind %d %s %s", (int)lroundf(w->wind), w->fahrenheit ? "mph" : "km/h",
             DIR[((w->wind_dir + 22) / 45) % 8]);
    text(card, BUI_BODY, LV_OPA_COVER, b);
    int sr = w->sunrise_min, ss = w->sunset_min;
    if (sr >= 0 && ss >= 0) {
        bool before_sunset = w->now_min < ss && w->now_min >= sr;
        int m = before_sunset ? ss : sr;
        snprintf(b, sizeof(b), "%s %d:%02d %s", before_sunset ? "Sunset" : "Sunrise", (m / 60) % 12 ? (m / 60) % 12 : 12,
                 m % 60, m < 720 ? "AM" : "PM");
        text(card, BUI_BODY, LV_OPA_COVER, b);
    }
    int64_t age = buddy_weather_age_s(w);
    if (age >= 0 && age < 7200) snprintf(b, sizeof(b), "Updated %d min ago \xC2\xB7 Open-Meteo", (int)(age / 60));
    else snprintf(b, sizeof(b), "Open-Meteo");
    text(s_body, BUI_CAPTION, LV_OPA_60, b);
}

static void build_empty(void)
{
    lv_obj_clean(s_body);
    lv_obj_t *l = text(s_body, BUI_HEADLINE, LV_OPA_COVER,
                       muse_wifi_connected() ? "Finding your weather" : "Connect to Wi-Fi to see the weather");
    lv_obj_set_width(l, 300);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(l, 120, 0);
}

static void scene_for(const buddy_weather_t *w, scene_t *s)
{
    s->kind = kind_of(buddy_weather_code_icon(w->code, w->is_day));
    s->day = w->is_day;
    s->heavy = w->intensity;
    int n = w->now_min;
    s->dusk = (w->sunrise_min >= 0 && abs(n - w->sunrise_min) < 40) || (w->sunset_min >= 0 && abs(n - w->sunset_min) < 40);
}

static void show(bool force)
{
    if (!s_page) return;
    buddy_weather_t *w = heap_caps_malloc(sizeof(*w), MALLOC_CAP_SPIRAM);
    if (!w) return;
    bool have = buddy_weather_get(w);
    if (!have) {
        if (!s_shown_empty || force) {
            scene_t s = { .kind = SKY_CLOUDY, .day = true };
            build_sky(s_sky, &s);
            s_scene = s;
            build_empty();
            s_shown_empty = true;
        }
    } else if (force || s_shown_empty || w->observed != s_shown_observed || w->fetched_ms != s_shown_fetched) {
        scene_t s;
        scene_for(w, &s);
        if (force || s_shown_empty || memcmp(&s, &s_scene, sizeof(s))) {
            build_sky(s_sky, &s);
            s_scene = s;
        }
        build_body(w);
        s_shown_empty = false;
        s_shown_observed = w->observed;
        s_shown_fetched = w->fetched_ms;
    }
    heap_caps_free(w);
}

const lv_image_dsc_t *muse_weather_now(char *temp, size_t n)
{
    static buddy_weather_t w;
    if (!buddy_weather_get(&w)) return NULL;
    snprintf(temp, n, "%d\xC2\xB0", (int)lroundf(w.temp));
    buddy_weather_icon_t i = buddy_weather_code_icon(w.code, w.is_day);
    static const char *const NAMES[] = {
        [BUDDY_WEATHER_ICON_SUN] = "i_sun",   [BUDDY_WEATHER_ICON_MOON] = "i_moon",
        [BUDDY_WEATHER_ICON_PARTLY] = NULL,   [BUDDY_WEATHER_ICON_CLOUD] = "i_cloud",
        [BUDDY_WEATHER_ICON_FOG] = "i_fog",   [BUDDY_WEATHER_ICON_DRIZZLE] = "i_drizzle",
        [BUDDY_WEATHER_ICON_RAIN] = "i_rain", [BUDDY_WEATHER_ICON_SNOW] = "i_snow",
        [BUDDY_WEATHER_ICON_STORM] = "i_storm",
    };
    const char *name = i == BUDDY_WEATHER_ICON_PARTLY ? (w.is_day ? "i_partly_day" : "i_partly_night") : NAMES[i];
    return art(name);
}

void muse_weather_build(lv_obj_t *page)
{
    s_page = page;
    lv_obj_add_flag(lv_obj_get_child(page, 0), LV_OBJ_FLAG_HIDDEN);   /* the sky says it all */
    s_sky = lv_obj_create(page);
    lv_obj_remove_style_all(s_sky);
    lv_obj_remove_flag(s_sky, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_sky, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_sky, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_event_cb(s_sky, on_sky_deleted, LV_EVENT_DELETE, NULL);

    s_body = lv_obj_create(page);
    lv_obj_remove_style_all(s_body);
    lv_obj_set_size(s_body, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(s_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(s_body, 64, 0);
    lv_obj_set_style_pad_bottom(s_body, 120, 0);
    lv_obj_set_style_pad_row(s_body, 14, 0);
    lv_obj_set_scroll_dir(s_body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_body, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_body, LV_OBJ_FLAG_SCROLL_MOMENTUM);

    lv_obj_move_foreground(lv_obj_get_child(page, 1));   /* back, over everything */
    s_shown_empty = false;
    s_shown_observed = -1;
    show(true);
    buddy_weather_refresh();
}

void muse_weather_tick(void) { show(false); }

static void on_sky_deleted(lv_event_t *e)
{
    (void)e;
    art_free();
}

void muse_weather_close(void)
{
    s_page = s_sky = s_body = s_flash = s_bolt = NULL;   /* the art goes with the page (on_sky_deleted) */
}

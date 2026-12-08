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
#include "muse_clock.h"
#include "muse_weather.h"
#include "muse_locate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buddy_gps.h"
#include "buddy_ui.h"
#include "buddy_weather.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "esp_random.h"
#include "muse_ui.h"
#include "muse_wifi.h"
#include "muse_qwerty.h"
#include "muse_settings.h"
#include "muse_settings_ui.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ---- the data ---- */

/* GPS, else the Wi-Fi fix (muse_locate.c) while it's recent; the weather
 * falls back to the IP address's place without either. */
/* A place set by hand for the weather, in place of GPS and Wi-Fi: Stratford,
 * Ontario, for the demo there (2026-12-08). An empty name turns it off. */
#define WX_FIXED_NAME "Stratford"
#define WX_FIXED_LAT 43.3701
#define WX_FIXED_LON (-80.9822)

static const char *fixed_name(void) { return WX_FIXED_NAME; }

static bool gps_location(double *lat, double *lon)
{
    if (WX_FIXED_NAME[0]) {
        *lat = WX_FIXED_LAT;
        *lon = WX_FIXED_LON;
        return true;
    }
    buddy_gps_status_t g;
    buddy_gps_status(&g);
    if (g.fix.valid) {
        *lat = g.fix.lat;
        *lon = g.fix.lon;
        return true;
    }
    muse_locate_request();
    int age;
    float acc;
    return muse_locate_get(lat, lon, &acc, &age) && age < 3 * 3600 && acc < 2000;   /* else the IP's place */
}

static bool online(void) { return muse_wifi_connected(); }

void muse_weather_start(void)
{
    buddy_weather_start(&(buddy_weather_config_t){
        .location = gps_location,
        .location_name = fixed_name,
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
    bool baked;          /* tinted for this sky: loaded again for the next */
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

/* Once the page (and every image showing these) is gone. */
static void art_free(void)
{
    for (int i = 0; i < ART_COUNT; i++) {
        if (!s_art[i].buf || !strncmp(s_art[i].name, "i_", 2)) continue;   /* icons stay: the face uses them */
        lv_image_cache_drop(&s_art[i].dsc);
        heap_caps_free(s_art[i].buf);
        s_art[i].buf = NULL;
        s_art[i].baked = false;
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

/* A sprite's art tinted toward `color` by `mix` and faded to `opa`, in its
 * pixels: drawn, it's then a plain blend, where LVGL's recolour and opacity
 * cost a pass per pixel per frame. Once per sky (art_free undoes it). */
static const lv_image_dsc_t *baked(const char *name, uint32_t color, lv_opa_t mix, lv_opa_t opa)
{
    const lv_image_dsc_t *d = art(name);
    if (!d) return NULL;
    art_t *a = NULL;
    for (int i = 0; i < ART_COUNT; i++) {
        if (s_art[i].buf && &s_art[i].dsc == d) a = &s_art[i];
    }
    if (!a || a->baked) return d;
    a->baked = true;
    uint32_t n = d->header.w * d->header.h;
    uint16_t *px = (uint16_t *)a->buf;
    uint8_t *al = a->buf + n * 2;
    int cr = color >> 19 & 31, cg = color >> 10 & 63, cb = color >> 3 & 31;
    for (uint32_t i = 0; i < n; i++) {
        if (mix) {
            uint16_t c = px[i];
            int r = c >> 11, g = c >> 5 & 63, b = c & 31;
            r += (cr - r) * mix / 255;
            g += (cg - g) * mix / 255;
            b += (cb - b) * mix / 255;
            px[i] = (uint16_t)(r << 11 | g << 5 | b);
        }
        if (opa < LV_OPA_COVER) al[i] = (uint8_t)(al[i] * opa / 255);
    }
    lv_image_cache_drop(d);
    return d;
}

static lv_obj_t *baked_sprite(lv_obj_t *parent, const char *name, uint32_t color, lv_opa_t mix, lv_opa_t opa)
{
    const lv_image_dsc_t *d = baked(name, color, mix, opa);
    if (!d) return NULL;
    lv_obj_t *o = lv_image_create(parent);
    lv_image_set_src(o, d);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

/* While the page scrolls the sky holds still: every frame is a whole screen
 * then, and moving the sky too only adds to it. */
static bool s_scrolling;

/* A loop: the value runs 0..span forever; each sprite adds its own phase,
 * kept in its user data, so a crowd of them is spread out from the start. */
static void loop_x(void *obj, int32_t v)
{
    if (s_scrolling) return;
    int32_t span = (int32_t)(intptr_t)lv_obj_get_user_data(obj) >> 16;
    int32_t phase = (int32_t)(intptr_t)lv_obj_get_user_data(obj) & 0xffff;
    lv_obj_set_style_translate_x(obj, (v + phase) % span - lv_obj_get_width(obj), 0);
}

static void loop_fall(void *obj, int32_t v)
{
    if (s_scrolling) return;
    int32_t span = (int32_t)(intptr_t)lv_obj_get_user_data(obj) >> 16;
    int32_t phase = (int32_t)(intptr_t)lv_obj_get_user_data(obj) & 0xffff;
    lv_obj_set_style_translate_y(obj, (v + phase) % span - 60, 0);
}

static void loop_rain(void *obj, int32_t v)
{
    if (s_scrolling) return;
    loop_fall(obj, v);
    lv_obj_set_style_translate_x(obj, lv_obj_get_style_translate_y(obj, 0) / 7, 0);   /* slanting in the wind */
}

static void set_opa(void *obj, int32_t v)
{
    if (!s_scrolling) lv_obj_set_style_image_opa(obj, (lv_opa_t)v, 0);
}
static void set_tx(void *obj, int32_t v)
{
    if (!s_scrolling) lv_obj_set_style_translate_x(obj, v, 0);
}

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

/* Clouds drift slowly across, a minute and more each: behind the
 * forecast, not competing with it. */
static void clouds(lv_obj_t *sky, int n, int y0, int y1, uint32_t color, lv_opa_t tint_opa, lv_opa_t opa, int slow)
{
    for (int i = 0; i < n; i++) {
        char name[8];
        snprintf(name, sizeof(name), "cloud%d", (i + rnd(0, 3)) % 4);
        lv_obj_t *c = baked_sprite(sky, name, color, tint_opa, opa);
        if (!c) return;
        lv_obj_set_pos(c, 0, y0 + (y1 - y0) * i / LV_MAX(n - 1, 1) + rnd(-12, 12));
        looping(c, loop_x, 466 + lv_obj_get_width(c) + 40, (uint32_t)(slow * 2000 + rnd(0, 40000)));
    }
}

static void stars(lv_obj_t *sky, int n)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *st = sprite(sky, "star");
        if (!st) return;
        lv_obj_set_pos(st, rnd(40, 420), rnd(30, 250));
        run(st, set_opa, rnd(40, 110), 230, (uint32_t)rnd(2400, 5200), true, lv_anim_path_ease_in_out);
    }
}

static void rain(lv_obj_t *sky, int n, bool heavy)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = sprite(sky, "drop");
        if (!d) return;
        lv_obj_set_pos(d, rnd(-60, 450), 0);
        lv_obj_set_style_image_opa(d, (lv_opa_t)rnd(70, 170), 0);
        looping(d, loop_rain, 600, (uint32_t)(heavy ? rnd(650, 850) : rnd(900, 1200)));
    }
}

static void snow(lv_obj_t *sky, int n)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *f = sprite(sky, "flake");
        if (!f) return;
        lv_obj_set_pos(f, rnd(10, 450), 0);
        lv_obj_set_style_image_opa(f, (lv_opa_t)rnd(110, 220), 0);
        looping(f, loop_fall, 600, (uint32_t)rnd(8000, 13000));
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
        lv_obj_t *band = baked_sprite(sky, "fog", 0x8a9096, day ? 0 : LV_OPA_60, 170);
        if (!band) return;
        lv_obj_set_pos(band, 0, 70 + i * 85 + rnd(-10, 10));
        looping(band, loop_x, 466 + 560, (uint32_t)rnd(60000, 100000));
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

static uint32_t s_sky_top, s_sky_bottom;

static void build_sky(lv_obj_t *sky, const scene_t *s)
{
    lv_obj_clean(sky);
    art_free();   /* the last sky's tints */
    s_flash = s_bolt = NULL;
    uint32_t top, bottom;
    sky_colors(s, &top, &bottom);
    s_sky_top = top;
    s_sky_bottom = bottom;
    /* A plain vertical gradient, filled as it's drawn: a whole-screen image
     * here cost 24 ms a frame in PSRAM reads, a third of a scroll's frame. */
    lv_obj_set_style_bg_color(sky, lv_color_hex(top), 0);
    lv_obj_set_style_bg_grad_color(sky, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_grad_dir(sky, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(sky, LV_OPA_COVER, 0);
    bool lit = s->kind == SKY_CLEAR || s->kind == SKY_PARTLY;

    /* Clouds as soft as the sky they're in, so the white type in front of
     * them still reads: white and see-through by day, grey for rain, slate
     * for storms, moonlit blue-grey by night. */
    uint32_t cc = 0xc4ced8;
    lv_opa_t ct = LV_OPA_40, co = 160;
    if (s->kind == SKY_PARTLY && s->day) { ct = 0; co = 200; }
    if (!s->day) { cc = 0x3a4458; ct = LV_OPA_60; co = 150; }
    if (s->kind == SKY_RAIN || s->kind == SKY_SNOW) { cc = s->day ? 0x7d8896 : 0x3a4250; ct = s->day ? LV_OPA_40 : LV_OPA_60; co = 210; }
    if (s->kind == SKY_STORM) { cc = 0x2c323c; ct = LV_OPA_70; co = 220; }
    int drops = s->heavy == BUDDY_WEATHER_HEAVY ? 30 : s->heavy == BUDDY_WEATHER_MODERATE ? 22 : 14;

    if (lit) {
        if (s->day) {
            lv_obj_t *sn = baked_sprite(sky, "sun", 0xff8a3c, s->dusk ? LV_OPA_40 : 0, LV_OPA_COVER);
            if (sn) lv_obj_set_pos(sn, 345 - 130, 130 - 130);
        } else {
            stars(sky, s->kind == SKY_CLEAR ? 24 : 12);
            lv_obj_t *m = sprite(sky, "moon");
            if (m) lv_obj_set_pos(m, 350 - 65, 130 - 65);
        }
    }
    switch (s->kind) {
    case SKY_CLEAR: break;
    case SKY_PARTLY: clouds(sky, 2, 120, 200, cc, ct, co, 55); break;
    case SKY_CLOUDY: clouds(sky, 2, 0, 150, cc, ct, co, 50); break;
    case SKY_FOG: fog(sky, s->day); break;
    case SKY_RAIN:
        clouds(sky, 3, -20, 160, cc, ct, co, 45);
        rain(sky, drops, s->heavy == BUDDY_WEATHER_HEAVY);
        break;
    case SKY_SNOW:
        clouds(sky, 3, -20, 160, cc, ct, co, 60);
        snow(sky, s->heavy == BUDDY_WEATHER_HEAVY ? 40 : 28);
        break;
    case SKY_STORM:
        clouds(sky, 3, -30, 150, cc, ct, co, 40);
        rain(sky, 30, true);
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
static void on_body_scroll(lv_event_t *e);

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

/*
 * The cards: the sky behind them, darkened, as a solid fill that follows the
 * gradient as they scroll. They read as glass, the type on them has the
 * contrast, and a solid fill draws in half the time of a see-through one
 * (no reading back what's under it), which a scroll's whole-screen frames
 * need. Clouds pass behind them, not through.
 */
#define CARDS_MAX 4
static lv_obj_t *s_cards[CARDS_MAX];
static int s_n_cards;

static uint32_t sky_at(int y)
{
    y = LV_CLAMP(0, y, 465);
    uint32_t c = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int a = s_sky_top >> sh & 255, b = s_sky_bottom >> sh & 255;
        int v = a + (b - a) * y / 465;
        v = v * (255 - 72) / 255;   /* a 28 % shade */
        c |= (uint32_t)v << sh;
    }
    return c;
}

static void tint_cards(void)
{
    for (int i = 0; i < s_n_cards; i++) {
        lv_area_t a;
        lv_obj_get_coords(s_cards[i], &a);
        lv_color_t c0 = lv_color_hex(sky_at(a.y1)), c1 = lv_color_hex(sky_at(a.y2));
        if (!lv_color_eq(lv_obj_get_style_bg_color(s_cards[i], 0), c0)) lv_obj_set_style_bg_color(s_cards[i], c0, 0);
        if (!lv_color_eq(lv_obj_get_style_bg_grad_color(s_cards[i], 0), c1)) lv_obj_set_style_bg_grad_color(s_cards[i], c1, 0);
    }
}

static lv_obj_t *glass(lv_obj_t *parent, int w)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(c, w, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(c, 22, 0);
    lv_obj_set_style_bg_color(c, lv_color_black(), 0);
    lv_obj_set_style_bg_grad_dir(c, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    if (s_n_cards < CARDS_MAX) s_cards[s_n_cards++] = c;
    lv_obj_set_style_pad_all(c, 14, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c, 8, 0);
    return c;
}

static void degrees(char *b, size_t n, float t) { snprintf(b, n, "%d\xC2\xB0", (int)lroundf(t)); }

static void clock_name(char *b, size_t n, int hour)
{
    muse_clock_hour(b, n, hour);
}

/* ---- places: here, and the cities saved (swipe between them) ---- */

#define PLACES_MAX 6
#define FOUND_MAX 5
#define PLACE_FRESH_MS (30 * 60 * 1000)

typedef struct {
    char name[40];
    double lat, lon;
} wplace_t;

static wplace_t s_places[PLACES_MAX];   /* [0] is here: its weather is buddy_weather's own */
static int s_nplaces = 1, s_cur, s_shown_cur = -1;
static buddy_weather_t *s_pw[PLACES_MAX];
static volatile bool s_pw_ok[PLACES_MAX];
static volatile int64_t s_pw_at[PLACES_MAX];
static TaskHandle_t s_worker;
static volatile int s_fetch = -1;        /* the place the worker's fetching */
static char s_query[64];
static buddy_weather_place_t s_found[FOUND_MAX];
static volatile int s_nfound = -2;        /* -2 nothing asked, -1 searching or failed... */
static volatile bool s_searching, s_found_new;
static lv_obj_t *s_dots, *s_sheet, *s_sheet_ta, *s_sheet_list;
static void show(bool force);

static void places_load(void)
{
    s_nplaces = 1;
    snprintf(s_places[0].name, sizeof(s_places[0].name), "My Location");
    char buf[400];
    snprintf(buf, sizeof(buf), "%s", muse_settings_wx_places());
    for (char *it = strtok(buf, ";"); it && s_nplaces < PLACES_MAX; it = strtok(NULL, ";")) {
        char *a = strchr(it, '|'), *b = a ? strchr(a + 1, '|') : NULL;
        if (!a || !b) continue;
        *a = *b = '\0';
        wplace_t *p = &s_places[s_nplaces++];
        snprintf(p->name, sizeof(p->name), "%s", it);
        p->lat = atof(a + 1);
        p->lon = atof(b + 1);
    }
}

static void places_save(void)
{
    char buf[400];
    int n = 0;
    buf[0] = '\0';
    for (int i = 1; i < s_nplaces && n < (int)sizeof(buf) - 60; i++) {
        n += snprintf(buf + n, sizeof(buf) - n, "%s%s|%.4f|%.4f", i > 1 ? ";" : "", s_places[i].name, s_places[i].lat,
                      s_places[i].lon);
    }
    muse_settings_set_wx_places(buf);
}

/* The network work, off the UI task: a saved city's forecast, or a search. */
static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        int i = s_fetch;
        if (i > 0 && i < s_nplaces) {
            if (!s_pw[i]) s_pw[i] = heap_caps_malloc(sizeof(buddy_weather_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            buddy_weather_t *w = heap_caps_malloc(sizeof(*w), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (w && s_pw[i] && buddy_weather_fetch_at(s_places[i].lat, s_places[i].lon, s_places[i].name, w)) {
                memcpy(s_pw[i], w, sizeof(*w));
                s_pw_ok[i] = true;
            }
            s_pw_at[i] = esp_timer_get_time() / 1000;   /* tried: not again for a while either way */
            heap_caps_free(w);
            s_fetch = -1;
            continue;
        }
        if (s_searching) {
            int n = buddy_weather_geocode(s_query, s_found, FOUND_MAX);
            s_nfound = n;
            s_searching = false;
            s_found_new = true;
            continue;
        }
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

static void wake_worker(void)
{
    if (!s_worker) {
        xTaskCreatePinnedToCoreWithCaps(worker, "wx_places", 8192, NULL, 3, &s_worker, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_worker) xTaskNotifyGive(s_worker);
}

static void paint_dots(void)
{
    if (!s_dots) return;
    lv_obj_clean(s_dots);
    lv_obj_set_flag(s_dots, LV_OBJ_FLAG_HIDDEN, s_nplaces < 2);
    for (int i = 0; i < s_nplaces; i++) {
        lv_obj_t *d = lv_obj_create(s_dots);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 7, 7);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(d, i == s_cur ? LV_OPA_COVER : LV_OPA_40, 0);
    }
}

static void go_place(int i)
{
    if (i < 0 || i >= s_nplaces || i == s_cur) return;
    s_cur = i;
    paint_dots();
    show(true);
    lv_obj_scroll_to_y(s_body, 0, LV_ANIM_OFF);
}

static void on_gesture(lv_event_t *e)
{
    lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
    /* Between places; right on the first one goes back. */
    if (d == LV_DIR_LEFT && s_cur + 1 < s_nplaces) {
        go_place(s_cur + 1);
        lv_event_stop_bubbling(e);
    } else if (d == LV_DIR_RIGHT && s_cur > 0) {
        go_place(s_cur - 1);
        lv_event_stop_bubbling(e);
    } else if (d == LV_DIR_RIGHT) {
        /* On the first place, back to the apps, as in every other app. */
        lv_indev_wait_release(lv_indev_active());
        lv_event_stop_bubbling(e);
        bui_nav_pop();
    }
}

/* ---- adding a city: type its name, pick it from what's found ---- */

static void close_sheet(void)
{
    if (!s_sheet) return;
    lv_obj_t *sh = s_sheet;
    s_sheet = s_sheet_ta = s_sheet_list = NULL;
    lv_obj_delete_async(sh);
}

static void on_sheet_x(lv_event_t *e)
{
    (void)e;
    close_sheet();
}

static void on_found(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    if (k < 0 || k >= s_nfound || s_nplaces >= PLACES_MAX) return;
    wplace_t *p = &s_places[s_nplaces];
    snprintf(p->name, sizeof(p->name), "%s", s_found[k].name);
    p->lat = s_found[k].lat;
    p->lon = s_found[k].lon;
    s_pw_ok[s_nplaces] = false;
    s_pw_at[s_nplaces] = 0;
    s_nplaces++;
    places_save();
    close_sheet();
    go_place(s_nplaces - 1);
}

static void sheet_results(void)
{
    if (!s_sheet_list) return;
    lv_obj_clean(s_sheet_list);
    if (s_searching) {
        bui_text(s_sheet_list, BUI_BODY, 0x8e8e93, "Searching...");
        return;
    }
    if (s_nfound <= 0) {
        bui_text(s_sheet_list, BUI_BODY, 0x8e8e93, s_nfound < 0 ? "Couldn't search (Wi-Fi?)" : "Nothing by that name");
        return;
    }
    for (int k = 0; k < s_nfound; k++) {
        lv_obj_t *r = lv_button_create(s_sheet_list);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, 330, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(r, lv_color_hex(0x1c1c1e), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(0x2c2c2e), LV_STATE_PRESSED);
        lv_obj_set_style_radius(r, 16, 0);
        lv_obj_set_style_pad_all(r, 12, 0);
        lv_obj_add_event_cb(r, on_found, LV_EVENT_CLICKED, (void *)(intptr_t)k);
        lv_obj_t *n = bui_text(r, BUI_HEADLINE, 0xffffff, s_found[k].name);
        lv_obj_align(n, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_t *g = bui_text(r, BUI_FOOTNOTE, 0x8e8e93, s_found[k].region);
        lv_obj_align(g, LV_ALIGN_TOP_LEFT, 0, 28);
    }
}

static void on_search(lv_event_t *e)
{
    (void)e;
    const char *q = s_sheet_ta ? lv_textarea_get_text(s_sheet_ta) : "";
    while (*q == ' ') q++;
    if (!*q) {
        close_sheet();
        return;
    }
    snprintf(s_query, sizeof(s_query), "%s", q);
    s_nfound = -1;
    s_searching = true;
    wake_worker();
    /* The keyboard gives way to what's found. */
    lv_obj_t *sheet = s_sheet;
    lv_obj_clean(sheet);
    s_sheet_ta = NULL;
    lv_obj_set_flex_flow(sheet, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(sheet, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(sheet, 60, 0);
    lv_obj_set_style_pad_bottom(sheet, 100, 0);
    lv_obj_set_style_pad_row(sheet, 8, 0);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(sheet, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(sheet, LV_SCROLLBAR_MODE_OFF);
    bui_text(sheet, BUI_HEADLINE, 0xffffff, s_query);
    s_sheet_list = lv_obj_create(sheet);
    lv_obj_remove_style_all(s_sheet_list);
    lv_obj_set_size(s_sheet_list, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_sheet_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_sheet_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_sheet_list, 8, 0);
    lv_obj_t *x = lv_button_create(sheet);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 136, 44);   /* the list's last row: never over a result */
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(x, lv_color_hex(0x2c2c2e), 0);
    lv_obj_set_style_bg_opa(x, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(x, on_sheet_x, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(x, BUI_HEADLINE, 0xffffff, "Cancel"));
    sheet_results();
}

static void open_add(void)
{
    if (s_sheet || s_nplaces >= PLACES_MAX) return;
    muse_settings_ui_drop_text();   /* the keyboard is one at a time */
    s_sheet = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_sheet);
    lv_obj_set_size(s_sheet, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_COVER, 0);
    lv_obj_t *x = lv_button_create(s_sheet);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 44, 44);
    lv_obj_set_ext_click_area(x, 8);
    lv_obj_align(x, LV_ALIGN_TOP_MID, 0, 22);
    lv_obj_add_event_cb(x, on_sheet_x, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = lv_label_create(x);
    lv_label_set_text(xl, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(xl, lv_color_hex(0x8e8e93), 0);
    lv_obj_center(xl);
    s_sheet_ta = lv_textarea_create(s_sheet);
    lv_textarea_set_one_line(s_sheet_ta, true);
    lv_textarea_set_max_length(s_sheet_ta, 60);
    lv_textarea_set_placeholder_text(s_sheet_ta, "City");
    lv_obj_set_size(s_sheet_ta, 340, 48);
    lv_obj_align(s_sheet_ta, LV_ALIGN_TOP_MID, 0, 56);
    lv_obj_set_style_text_font(s_sheet_ta, bui_font(BUI_BODY), 0);
    lv_obj_set_style_text_color(s_sheet_ta, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sheet_ta, lv_color_hex(0x8e8e93), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(s_sheet_ta, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_sheet_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sheet_ta, 0, 0);
    lv_obj_set_style_radius(s_sheet_ta, 24, 0);
    lv_obj_set_style_pad_hor(s_sheet_ta, 18, 0);
    /* Padding to the font's own line, so the line has exactly its room: a
     * taller line scrolled up and down as the cursor moved (the field jumped). */
    lv_obj_set_style_pad_ver(s_sheet_ta, (48 - lv_font_get_line_height(bui_font(BUI_BODY))) / 2, 0);
    lv_obj_set_style_text_font(s_sheet_ta, bui_font(BUI_BODY), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_scroll_dir(s_sheet_ta, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_sheet_ta, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_state(s_sheet_ta, LV_STATE_FOCUSED);
    lv_obj_t *kb = muse_qwerty_create(s_sheet, s_sheet_ta);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 108);   /* suggestions, then the keys, clear of Send */
    lv_obj_add_event_cb(kb, on_search, LV_EVENT_READY, NULL);
    muse_qwerty_reset(kb, false);
    muse_qwerty_set_done_text("Search");
}

static void on_add(lv_event_t *e)
{
    (void)e;
    open_add();
}

/* Pinning here: the place the weather found, kept as a city. */
static void on_pin(lv_event_t *e)
{
    (void)e;
    static buddy_weather_t w;
    if (s_nplaces >= PLACES_MAX || !buddy_weather_get(&w)) return;
    wplace_t *p = &s_places[s_nplaces];
    snprintf(p->name, sizeof(p->name), "%s", w.place[0] ? w.place : "Pinned");
    p->lat = w.lat;
    p->lon = w.lon;
    s_pw_ok[s_nplaces] = false;
    s_pw_at[s_nplaces] = 0;
    s_nplaces++;
    places_save();
    go_place(s_nplaces - 1);
}

static void on_remove(lv_event_t *e)
{
    (void)e;
    int i = s_cur;
    if (i <= 0 || i >= s_nplaces) return;
    for (int k = i; k < s_nplaces - 1; k++) {
        s_places[k] = s_places[k + 1];
        buddy_weather_t *t = s_pw[k];
        s_pw[k] = s_pw[k + 1];
        s_pw[k + 1] = t;
        s_pw_ok[k] = s_pw_ok[k + 1];
        s_pw_at[k] = s_pw_at[k + 1];
    }
    s_nplaces--;
    s_pw_ok[s_nplaces] = false;
    places_save();
    s_cur = -1;
    go_place(i - 1);
}

static lv_obj_t *small_pill(lv_obj_t *parent, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 120, 40);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_30, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_50, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(b, BUI_SUBHEADLINE, 0xffffff, text));
    return b;
}

/* At the end of the page: keep this place, drop it, or add another. */
static void place_controls(void)
{
    lv_obj_t *row = lv_obj_create(s_body);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    if (s_cur == 0) small_pill(row, LV_SYMBOL_GPS " Pin", on_pin);
    else small_pill(row, LV_SYMBOL_TRASH " Remove", on_remove);
    if (s_nplaces < PLACES_MAX) small_pill(row, LV_SYMBOL_PLUS " City", on_add);
}

static void build_body(const buddy_weather_t *w)
{
    s_n_cards = 0;   /* first: lv_obj_clean scrolls s_body back, and tint_cards would touch the deleted cards */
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
        char hm[12];
        muse_clock_hm_ampm(hm, sizeof(hm), m / 60, m % 60);
        snprintf(b, sizeof(b), "%s %s", before_sunset ? "Sunset" : "Sunrise", hm);
        text(card, BUI_BODY, LV_OPA_COVER, b);
    }
    int64_t age = buddy_weather_age_s(w);
    if (age >= 0 && age < 7200) snprintf(b, sizeof(b), "Updated %d min ago - Open-Meteo", (int)(age / 60));
    else snprintf(b, sizeof(b), "Open-Meteo");
    text(s_body, BUI_CAPTION, LV_OPA_60, b);
    place_controls();
}

static void build_empty(void)
{
    s_n_cards = 0;   /* first: lv_obj_clean scrolls s_body back, and tint_cards would touch the deleted cards */
    lv_obj_clean(s_body);
    char msg[80];
    if (s_cur > 0) snprintf(msg, sizeof(msg), "%s", s_places[s_cur].name);
    lv_obj_t *l = text(s_body, BUI_HEADLINE, LV_OPA_COVER,
                       !muse_wifi_connected() ? "Connect to Wi-Fi to see the weather"
                       : s_cur > 0            ? msg
                                              : "Finding your weather");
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
    bool have;
    if (s_cur == 0) {
        have = buddy_weather_get(w);
    } else {
        /* A saved city: its own forecast, fetched when shown and kept half an hour. */
        int64_t now = esp_timer_get_time() / 1000;
        if ((!s_pw_ok[s_cur] || now - s_pw_at[s_cur] > PLACE_FRESH_MS) && (!s_pw_at[s_cur] || now - s_pw_at[s_cur] > 60000) &&
            s_fetch < 0) {
            s_fetch = s_cur;
            wake_worker();
        }
        have = s_pw_ok[s_cur];
        if (have) memcpy(w, s_pw[s_cur], sizeof(*w));
    }
    if (s_cur != s_shown_cur) {
        s_shown_cur = s_cur;
        force = true;
    }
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
        lv_obj_update_layout(s_body);
        tint_cards();
        s_shown_empty = false;
        s_shown_observed = w->observed;
        s_shown_fetched = w->fetched_ms;
    }
    heap_caps_free(w);
}

bool muse_weather_sky(uint32_t *top, uint32_t *bottom)
{
    static buddy_weather_t w;
    if (!buddy_weather_get(&w)) return false;
    scene_t sc;
    scene_for(&w, &sc);
    sky_colors(&sc, top, bottom);
    return true;
}

const lv_image_dsc_t *muse_weather_icon(buddy_weather_icon_t i, bool day)
{
    static const char *const NAMES[] = {
        [BUDDY_WEATHER_ICON_SUN] = "i_sun",   [BUDDY_WEATHER_ICON_MOON] = "i_moon",
        [BUDDY_WEATHER_ICON_PARTLY] = NULL,   [BUDDY_WEATHER_ICON_CLOUD] = "i_cloud",
        [BUDDY_WEATHER_ICON_FOG] = "i_fog",   [BUDDY_WEATHER_ICON_DRIZZLE] = "i_drizzle",
        [BUDDY_WEATHER_ICON_RAIN] = "i_rain", [BUDDY_WEATHER_ICON_SNOW] = "i_snow",
        [BUDDY_WEATHER_ICON_STORM] = "i_storm",
    };
    return art(i == BUDDY_WEATHER_ICON_PARTLY ? (day ? "i_partly_day" : "i_partly_night") : NAMES[i]);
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
    lv_obj_add_event_cb(s_body, on_body_scroll, LV_EVENT_ALL, NULL);

    /* A swipe bubbles past the body to the screen by default, so it never got here. */
    lv_obj_remove_flag(s_body, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(s_body, on_gesture, LV_EVENT_GESTURE, NULL);
    places_load();
    s_cur = 0;
    s_shown_cur = -1;
    s_dots = lv_obj_create(page);
    lv_obj_remove_style_all(s_dots);
    lv_obj_add_flag(s_dots, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING);
    lv_obj_remove_flag(s_dots, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_dots, LV_SIZE_CONTENT, 10);
    lv_obj_set_flex_flow(s_dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_dots, 7, 0);
    lv_obj_align(s_dots, LV_ALIGN_BOTTOM_MID, 0, -22);
    paint_dots();

    lv_obj_move_foreground(lv_obj_get_child(page, 1));   /* back, over everything */
    s_shown_empty = false;
    s_shown_observed = -1;
    show(true);
    buddy_weather_refresh();
}

void muse_weather_tick(void)
{
    show(false);
    if (s_sheet_list && s_found_new) {
        s_found_new = false;
        sheet_results();
    }
}

static void on_body_scroll(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SCROLL_BEGIN) s_scrolling = true;
    else if (code == LV_EVENT_SCROLL_END) s_scrolling = false;
    else if (code == LV_EVENT_SCROLL) tint_cards();
}

static void on_sky_deleted(lv_event_t *e)
{
    (void)e;
    art_free();
}

void muse_weather_close(void)
{
    close_sheet();
    s_dots = NULL;
    s_page = s_sky = s_body = s_flash = s_bolt = NULL;
    s_n_cards = 0;
    s_scrolling = false;   /* the art goes with the page (on_sky_deleted) */
}

/* Bench: hide parts of the page to time them. 1 the sky's gradient, 2 what
 * moves on it, 4 the cards' glass, 8 everything in front. */
void muse_weather_bench_hide(int bits)
{
    if (!s_sky || !s_body) return;
    lv_obj_set_style_bg_opa(s_sky, bits & 1 ? 0 : LV_OPA_COVER, 0);
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_sky); i++) {
        lv_obj_set_flag(lv_obj_get_child(s_sky, i), LV_OBJ_FLAG_HIDDEN, bits & 2);
    }
    for (int i = 0; i < s_n_cards; i++) lv_obj_set_style_bg_opa(s_cards[i], bits & 4 ? 0 : LV_OPA_COVER, 0);
    lv_obj_set_flag(s_body, LV_OBJ_FLAG_HIDDEN, bits & 8);
}

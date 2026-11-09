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

/* A loop: the value runs 0..span forever; each object adds its own phase,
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
    int32_t y = (v + phase) % span - 40;
    lv_obj_set_style_translate_y(obj, y, 0);
}

static void loop_rain(void *obj, int32_t v)
{
    loop_fall(obj, v);
    /* Slanting a little with the wind. */
    lv_obj_set_style_translate_x(obj, lv_obj_get_style_translate_y(obj, 0) / 8, 0);
}

static void set_opa(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }
static void set_tx(void *obj, int32_t v) { lv_obj_set_style_translate_x(obj, v, 0); }
static void set_shadow(void *obj, int32_t v) { lv_obj_set_style_shadow_spread(obj, v, 0); }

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

/* A cloud: three puffs on a soft base, drifting across. */
static void cloud(lv_obj_t *sky, int y, int w, uint32_t color, lv_opa_t opa, uint32_t ms)
{
    lv_obj_t *c = lv_obj_create(sky);
    lv_obj_remove_style_all(c);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    int h = w * 6 / 10;
    lv_obj_set_size(c, w, h);
    lv_obj_set_pos(c, 0, y);
    lv_obj_set_style_opa(c, opa, 0);
    lv_obj_t *b = blob(c, w, h * 45 / 100, color, LV_OPA_COVER);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, 0);
    blob(c, w * 42 / 100, w * 42 / 100, color, LV_OPA_COVER);
    lv_obj_align(lv_obj_get_child(c, 1), LV_ALIGN_BOTTOM_LEFT, w / 10, -h / 6);
    blob(c, w * 55 / 100, w * 55 / 100, color, LV_OPA_COVER);
    lv_obj_align(lv_obj_get_child(c, 2), LV_ALIGN_BOTTOM_RIGHT, -w / 8, -h / 7);
    looping(c, loop_x, 466 + w, ms);
}

static void sun(lv_obj_t *sky, bool dusk)
{
    lv_obj_t *s = blob(sky, 92, 92, dusk ? 0xffc46b : 0xfff3c4, LV_OPA_COVER);
    lv_obj_set_pos(s, 300, 70);
    lv_obj_set_style_shadow_color(s, lv_color_hex(dusk ? 0xff9a3c : 0xffd23f), 0);
    lv_obj_set_style_shadow_width(s, 90, 0);
    lv_obj_set_style_shadow_opa(s, LV_OPA_70, 0);
    run(s, set_shadow, 4, 20, 2600, true, lv_anim_path_ease_in_out);   /* it breathes */
}

static void moon(lv_obj_t *sky, uint32_t sky_top)
{
    lv_obj_t *m = blob(sky, 70, 70, 0xf2f0e6, LV_OPA_COVER);
    lv_obj_set_pos(m, 310, 84);
    lv_obj_set_style_shadow_color(m, lv_color_hex(0xcfd8ff), 0);
    lv_obj_set_style_shadow_width(m, 50, 0);
    lv_obj_set_style_shadow_opa(m, LV_OPA_40, 0);
    lv_obj_t *bite = blob(sky, 62, 62, sky_top, LV_OPA_COVER);   /* a crescent */
    lv_obj_set_pos(bite, 328, 72);
}

static void stars(lv_obj_t *sky, int n)
{
    for (int i = 0; i < n; i++) {
        int d = rnd(2, 4);
        lv_obj_t *st = blob(sky, d, d, 0xffffff, LV_OPA_COVER);
        lv_obj_set_pos(st, rnd(40, 426), rnd(30, 260));
        run(st, set_opa, rnd(40, 110), 255, (uint32_t)rnd(1200, 3200), true, lv_anim_path_ease_in_out);
    }
}

static void rain(lv_obj_t *sky, int n, bool heavy)
{
    for (int i = 0; i < n; i++) {
        lv_obj_t *d = lv_obj_create(sky);
        lv_obj_remove_style_all(d);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(d, 2, heavy ? rnd(16, 26) : rnd(10, 18));
        lv_obj_set_style_radius(d, 1, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(0xbfd6ff), 0);
        lv_obj_set_style_bg_opa(d, (lv_opa_t)rnd(90, 170), 0);
        lv_obj_set_pos(d, rnd(-40, 450), 0);
        looping(d, loop_rain, 520, (uint32_t)(heavy ? rnd(420, 560) : rnd(600, 800)));
    }
}

static void snow(lv_obj_t *sky, int n)
{
    for (int i = 0; i < n; i++) {
        int sz = rnd(3, 7);
        lv_obj_t *f = blob(sky, sz, sz, 0xffffff, (lv_opa_t)rnd(150, 240));
        lv_obj_set_pos(f, rnd(10, 456), 0);
        looping(f, loop_fall, 520, (uint32_t)rnd(5000, 9000));
        /* Sway, on its own clock. */
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, f);
        lv_anim_set_exec_cb(&a, set_tx);
        int sway = rnd(6, 16);
        lv_anim_set_values(&a, -sway, sway);
        lv_anim_set_duration(&a, (uint32_t)rnd(1400, 2400));
        lv_anim_set_reverse_duration(&a, (uint32_t)rnd(1400, 2400));
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
}

static void fog(lv_obj_t *sky, bool day)
{
    for (int i = 0; i < 4; i++) {
        lv_obj_t *band = blob(sky, rnd(380, 520), rnd(34, 56), day ? 0xe8ecef : 0x8a9096, (lv_opa_t)rnd(40, 80));
        lv_obj_set_pos(band, 0, 90 + i * 80 + rnd(-10, 10));
        looping(band, loop_x, 466 + 520, (uint32_t)rnd(30000, 50000));
    }
}

/* Lightning: now and then, a double flash. */
static lv_obj_t *s_flash;
static void flash_exec(void *obj, int32_t v)
{
    /* v runs 0..1000 over the cycle; two quick flashes near its start. */
    int o = v < 40 ? 150 : v < 70 ? 0 : v < 100 ? 110 : 0;
    lv_obj_set_style_bg_opa(obj, (lv_opa_t)o, 0);
}

static void lightning(lv_obj_t *sky)
{
    s_flash = blob(sky, 466, 466, 0xe8eeff, LV_OPA_TRANSP);
    lv_obj_set_style_radius(s_flash, 0, 0);
    lv_obj_set_pos(s_flash, 0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_flash);
    lv_anim_set_exec_cb(&a, flash_exec);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_duration(&a, 7000);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&a, (uint32_t)rnd(1000, 5000));
    lv_anim_start(&a);
}

static void build_sky(lv_obj_t *sky, const scene_t *s)
{
    lv_obj_clean(sky);
    uint32_t top, bottom;
    sky_colors(s, &top, &bottom);
    lv_obj_set_style_bg_color(sky, lv_color_hex(top), 0);
    lv_obj_set_style_bg_grad_color(sky, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_grad_dir(sky, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(sky, LV_OPA_COVER, 0);

    uint32_t puff = s->day ? 0xffffff : 0x9aa4b2;
    uint32_t grey = s->day ? 0xc9d1da : 0x5c6673;
    int drops = s->heavy == BUDDY_WEATHER_HEAVY ? 48 : s->heavy == BUDDY_WEATHER_MODERATE ? 34 : 20;
    switch (s->kind) {
    case SKY_CLEAR:
        if (s->day) sun(sky, s->dusk);
        else {
            stars(sky, 34);
            moon(sky, top);
        }
        break;
    case SKY_PARTLY:
        if (s->day) sun(sky, s->dusk);
        else {
            stars(sky, 18);
            moon(sky, top);
        }
        cloud(sky, 120, 200, puff, LV_OPA_90, 60000);
        cloud(sky, 40, 150, puff, LV_OPA_70, 80000);
        break;
    case SKY_CLOUDY:
        cloud(sky, 20, 260, grey, LV_OPA_80, 90000);
        cloud(sky, 110, 220, puff, LV_OPA_80, 60000);
        cloud(sky, 190, 180, grey, LV_OPA_60, 75000);
        cloud(sky, 60, 160, puff, LV_OPA_60, 110000);
        break;
    case SKY_FOG:
        fog(sky, s->day);
        break;
    case SKY_RAIN:
        cloud(sky, 0, 280, grey, LV_OPA_70, 80000);
        cloud(sky, 70, 220, grey, LV_OPA_60, 60000);
        rain(sky, drops, s->heavy == BUDDY_WEATHER_HEAVY);
        break;
    case SKY_SNOW:
        cloud(sky, 0, 260, puff, LV_OPA_60, 90000);
        snow(sky, s->heavy == BUDDY_WEATHER_HEAVY ? 60 : 40);
        break;
    case SKY_STORM:
        cloud(sky, 0, 300, 0x4a525d, LV_OPA_90, 70000);
        cloud(sky, 80, 240, 0x5a636f, LV_OPA_80, 55000);
        rain(sky, 48, true);
        lightning(sky);
        break;
    }
}

/* ---- small condition icons, in colour, for the hours and days ---- */

static void mini_cloud(lv_obj_t *p, int x, int y, int w, uint32_t c)
{
    lv_obj_t *b = blob(p, w, w * 4 / 10, c, LV_OPA_COVER);
    lv_obj_set_pos(b, x, y + w * 3 / 10);
    lv_obj_t *l = blob(p, w * 5 / 10, w * 5 / 10, c, LV_OPA_COVER);
    lv_obj_set_pos(l, x + w / 8, y + w / 8);
    lv_obj_t *r = blob(p, w * 6 / 10, w * 6 / 10, c, LV_OPA_COVER);
    lv_obj_set_pos(r, x + w * 3 / 10, y);
}

static lv_obj_t *mini_icon(lv_obj_t *parent, buddy_weather_icon_t icon)
{
    const int S = 30;
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(p, S, S);
    switch (icon) {
    case BUDDY_WEATHER_ICON_SUN: {
        lv_obj_t *s = blob(p, 18, 18, 0xffd23f, LV_OPA_COVER);
        lv_obj_center(s);
        lv_obj_set_style_shadow_color(s, lv_color_hex(0xffd23f), 0);
        lv_obj_set_style_shadow_width(s, 10, 0);
        break;
    }
    case BUDDY_WEATHER_ICON_MOON: {
        lv_obj_t *m = blob(p, 18, 18, 0xf2f0e6, LV_OPA_COVER);
        lv_obj_center(m);
        lv_obj_t *bite = blob(p, 15, 15, 0x1d2840, LV_OPA_COVER);   /* a crescent, against the night */
        lv_obj_set_pos(bite, 13, 3);
        break;
    }
    case BUDDY_WEATHER_ICON_PARTLY: {
        lv_obj_t *s = blob(p, 16, 16, 0xffd23f, LV_OPA_COVER);
        lv_obj_set_pos(s, 2, 2);
        mini_cloud(p, 6, 10, 24, 0xffffff);
        break;
    }
    case BUDDY_WEATHER_ICON_CLOUD: mini_cloud(p, 2, 6, 26, 0xe6ebf0); break;
    case BUDDY_WEATHER_ICON_FOG:
        for (int i = 0; i < 3; i++) {
            lv_obj_t *b = blob(p, 24 - i * 4, 4, 0xd0d6dc, LV_OPA_COVER);
            lv_obj_set_pos(b, 3 + i * 2, 8 + i * 7);
        }
        break;
    case BUDDY_WEATHER_ICON_DRIZZLE:
    case BUDDY_WEATHER_ICON_RAIN:
    case BUDDY_WEATHER_ICON_SNOW:
    case BUDDY_WEATHER_ICON_STORM: {
        mini_cloud(p, 2, 0, 26, 0xe6ebf0);
        for (int i = 0; i < 3; i++) {
            lv_obj_t *d;
            if (icon == BUDDY_WEATHER_ICON_SNOW) {
                d = blob(p, 4, 4, 0xffffff, LV_OPA_COVER);
            } else if (icon == BUDDY_WEATHER_ICON_STORM && i == 1) {
                d = blob(p, 4, 9, 0xffd23f, LV_OPA_COVER);
                lv_obj_set_style_radius(d, 1, 0);
            } else {
                d = blob(p, 3, icon == BUDDY_WEATHER_ICON_DRIZZLE ? 5 : 8, 0x5ac8fa, LV_OPA_COVER);
            }
            lv_obj_set_pos(d, 7 + i * 7, 20);
        }
        break;
    }
    }
    return p;
}

/* ---- the page ---- */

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
    text(top, BUI_TITLE, LV_OPA_COVER, w->place[0] ? w->place : w->from_gps ? "Here" : "My Location");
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
            mini_icon(col, buddy_weather_code_icon(h->code, h->is_day));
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
            lv_obj_set_size(row, lv_pct(100), 32);
            lv_obj_t *n = text(row, BUI_HEADLINE, LV_OPA_COVER, i == 0 ? "Today" : WDAY[d->wday % 7]);
            lv_obj_align(n, LV_ALIGN_LEFT_MID, 0, 0);
            lv_obj_t *ic = mini_icon(row, buddy_weather_code_icon(d->code, true));
            lv_obj_align(ic, LV_ALIGN_LEFT_MID, 74, d->precip_prob >= 20 ? -5 : 0);
            if (d->precip_prob >= 20) {
                snprintf(b, sizeof(b), "%d%%", d->precip_prob);
                lv_obj_t *pp = bui_text(row, BUI_CAPTION, 0x5ac8fa, b);
                lv_obj_align(pp, LV_ALIGN_LEFT_MID, 74, 12);
            }
            degrees(b, sizeof(b), d->min);
            lv_obj_t *l = text(row, BUI_HEADLINE, LV_OPA_60, b);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 112, 0);
            degrees(b, sizeof(b), d->max);
            lv_obj_t *h = text(row, BUI_HEADLINE, LV_OPA_COVER, b);
            lv_obj_align(h, LV_ALIGN_RIGHT_MID, 0, 0);
            /* The bar: the week's range, this day's part of it lit cool to warm. */
            const int BX = 158, BW = 100;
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

void muse_weather_build(lv_obj_t *page)
{
    s_page = page;
    lv_obj_add_flag(lv_obj_get_child(page, 0), LV_OBJ_FLAG_HIDDEN);   /* the sky says it all */
    s_sky = lv_obj_create(page);
    lv_obj_remove_style_all(s_sky);
    lv_obj_remove_flag(s_sky, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_sky, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_sky, LV_OBJ_FLAG_IGNORE_LAYOUT);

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

void muse_weather_close(void)
{
    s_page = s_sky = s_body = s_flash = NULL;
}

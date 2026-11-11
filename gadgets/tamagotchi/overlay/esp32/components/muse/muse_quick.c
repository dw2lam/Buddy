/*
 * Quick Actions: swipe right from the face, as a watch's Control Center.
 * A few controls, each shaped for what it does, biggest first:
 *
 *                    82%
 *         [ (wifi)  Wi-Fi          ]     the network, a wide pill
 *         [ (sun) ======o          ]     brightness, a slider
 *          [ silent ] [ aod ] [ face ]   switches, rounded squares
 *                   ( torch )            the torch, a small circle
 *
 * Face shows or hides what's over Muse (time, date, weather) in one go; which
 * of them, the face editor says. A switch that's on is light with a dark
 * icon, off dark with a light one; Wi-Fi on is blue, as a phone's is.
 */
#include "muse_quick.h"
#include "muse_pet.h"

#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_wifi.h"

#define WIDE_W 300
#define WIFI_H 68
#define WIFI_Y 96
#define SLIDER_H 56
#define SLIDER_Y 180
#define SQ 88
#define SQ_PITCH 106
#define SQ_Y 254
#define TORCH 64
#define TORCH_Y 362

#define OFF_BG 0x2c2c2e
#define ON_BG 0xf2f2f7
#define WIFI_ON 0x0a84ff

typedef enum { Q_SILENT, Q_AOD, Q_FACE, Q_SWITCHES } q_t;

static lv_obj_t *s_page, *s_head, *s_wifi, *s_wifi_sub, *s_slider, *s_sq[Q_SWITCHES], *s_sq_icon[Q_SWITCHES], *s_torch;
static int8_t s_shown[Q_SWITCHES + 1];   /* + Wi-Fi */

static bool is_on(q_t q)
{
    switch (q) {
    case Q_SILENT: return !muse_settings_speaker_on();
    case Q_AOD: return muse_settings_always_on();
    case Q_FACE: return muse_settings_clock() || muse_settings_wx_comp();
    default: return false;
    }
}

static const lv_image_dsc_t *glyph(q_t q)
{
    switch (q) {
    case Q_SILENT: return muse_settings_speaker_on() ? &bui_glyph_speaker : &bui_glyph_speaker_off;
    case Q_AOD: return &bui_glyph_aod;
    default: return &bui_glyph_clock;
    }
}

static void paint(void)
{
    for (int i = 0; i < Q_SWITCHES; i++) {
        bool on = is_on((q_t)i);
        if (s_shown[i] == on) continue;   /* unchanged: nothing to redraw */
        s_shown[i] = on;
        lv_obj_set_style_bg_color(s_sq[i], lv_color_hex(on ? ON_BG : OFF_BG), 0);
        lv_image_set_src(s_sq_icon[i], glyph((q_t)i));
        lv_obj_set_style_image_recolor(s_sq_icon[i], lv_color_hex(on ? 0x000000 : 0xffffff), 0);
    }
    bool wifi = muse_settings_wifi_on();
    if (s_shown[Q_SWITCHES] != wifi) {
        s_shown[Q_SWITCHES] = wifi;
        lv_obj_set_style_bg_color(s_wifi, lv_color_hex(wifi ? WIFI_ON : OFF_BG), 0);
    }
    int b = muse_settings_brightness();
    if (lv_slider_get_value(s_slider) != b && !lv_obj_has_state(s_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_slider, b, LV_ANIM_OFF);
    }
}

static void on_torch_tap(lv_event_t *e)
{
    (void)e;
    lv_obj_delete(s_torch);
    s_torch = NULL;
    muse_ui_brightness_override(-1);
}

static void torch_on(void)
{
    /* The whole screen white at full brightness; a tap anywhere ends it. */
    s_torch = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_torch);
    lv_obj_set_size(s_torch, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_torch, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_torch, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_torch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_torch, on_torch_tap, LV_EVENT_CLICKED, NULL);
    muse_ui_brightness_override(100);
}

static void on_switch(lv_event_t *e)
{
    switch ((q_t)(intptr_t)lv_event_get_user_data(e)) {
    case Q_SILENT: muse_settings_set_speaker_on(!muse_settings_speaker_on()); break;
    case Q_AOD: muse_settings_set_always_on(!muse_settings_always_on()); break;
    case Q_FACE: {
        /* Off hides them all; on brings back what was there (else time,
         * date and weather). */
        static int8_t last_clock = 2, last_wx = 1;
        if (muse_settings_clock() || muse_settings_wx_comp()) {
            last_clock = (int8_t)muse_settings_clock();
            last_wx = (int8_t)muse_settings_wx_comp();
            muse_settings_set_clock(0);
            muse_settings_set_wx_comp(0);
        } else {
            muse_settings_set_clock(last_clock);
            muse_settings_set_wx_comp(last_wx);
        }
        muse_ui_face_extras_changed();
        break;
    }
    default: break;
    }
    paint();
}

static void on_wifi(lv_event_t *e)
{
    (void)e;
    muse_settings_set_wifi_on(!muse_settings_wifi_on());
    paint();
}

static void on_torch_btn(lv_event_t *e)
{
    (void)e;
    torch_on();
}

static void on_slider(lv_event_t *e)
{
    muse_settings_set_brightness(lv_slider_get_value(lv_event_get_target_obj(e)));
}

static void head(void)
{
    char b[48], s[48];
    muse_power_t p = muse_state_power();
    if (p.battery_pct >= 0) {
        snprintf(b, sizeof(b), "%s%d%%%s", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct,
                 p.charging ? " \xC2\xB7 Charging" : p.usb && p.battery_pct >= 95 ? " \xC2\xB7 Charged" : "");
    } else {
        /* On USB with no battery seen: say so, rather than "Powered". */
        snprintf(b, sizeof(b), "%s", p.usb ? LV_SYMBOL_USB " No battery found" : "Battery");
    }
    if (strcmp(lv_label_get_text(s_head), b)) lv_label_set_text(s_head, b);
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    switch (w.state) {
    case MUSE_WIFI_CONNECTED: snprintf(s, sizeof(s), "%s", w.ssid); break;
    case MUSE_WIFI_OFF: snprintf(s, sizeof(s), "Off"); break;
    case MUSE_WIFI_CONNECTING: snprintf(s, sizeof(s), "Joining %s", w.ssid); break;
    default: snprintf(s, sizeof(s), "Not connected"); break;
    }
    if (strcmp(lv_label_get_text(s_wifi_sub), s)) lv_label_set_text(s_wifi_sub, s);
}

static lv_obj_t *plate(lv_obj_t *parent, int w, int h, int radius, int x, int y, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, radius, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(OFF_BG), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(b, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_align(b, LV_ALIGN_TOP_MID, x, y);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    return b;
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_image_dsc_t *g, uint32_t color)
{
    lv_obj_t *i = lv_image_create(parent);
    lv_image_set_src(i, g);
    lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(i, lv_color_hex(color), 0);
    lv_obj_remove_flag(i, LV_OBJ_FLAG_CLICKABLE);
    return i;
}

/* Feeding and playing (muse_pet.c). */
#define CARE_X 96
static lv_obj_t *s_need[2];

static void care_paint(void)
{
    float food, fun, energy, love;
    muse_pet_stats(&food, &fun, &energy, &love);
    if (s_need[0]) lv_arc_set_value(s_need[0], (int)food);
    if (s_need[1]) lv_arc_set_value(s_need[1], (int)fun);
}

static void on_care(lv_event_t *e)
{
    if ((intptr_t)lv_event_get_user_data(e)) muse_pet_play();
    else muse_pet_feed();
    care_paint();
}

void muse_quick_build(lv_obj_t *tile)
{
    s_page = tile;
    lv_obj_set_scrollbar_mode(tile, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(tile, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    const bui_theme_t *t = bui_theme();
    memset(s_shown, -1, sizeof(s_shown));

    s_head = bui_text(tile, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_head, LV_ALIGN_TOP_MID, 0, 58);

    /* Wi-Fi: the widest, with the network it's on. */
    s_wifi = plate(tile, WIDE_W, WIFI_H, WIFI_H / 2, 0, WIFI_Y, on_wifi, NULL);
    lv_obj_align(icon(s_wifi, &bui_glyph_wifi, 0xffffff), LV_ALIGN_LEFT_MID, 22, 0);
    lv_obj_t *name = bui_text(s_wifi, BUI_HEADLINE, 0xffffff, "Wi-Fi");
    lv_obj_align(name, LV_ALIGN_LEFT_MID, 64, -11);
    s_wifi_sub = bui_text(s_wifi, BUI_FOOTNOTE, 0xffffff, "");
    lv_obj_set_style_text_opa(s_wifi_sub, LV_OPA_70, 0);
    lv_obj_set_width(s_wifi_sub, WIDE_W - 64 - 28);
    lv_label_set_long_mode(s_wifi_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_wifi_sub, LV_ALIGN_LEFT_MID, 64, 12);

    /* Brightness: a slider, lit from the left as far as it's set. */
    s_slider = lv_slider_create(tile);
    lv_obj_remove_style_all(s_slider);
    lv_obj_set_size(s_slider, WIDE_W, SLIDER_H);
    lv_obj_align(s_slider, LV_ALIGN_TOP_MID, 0, SLIDER_Y);
    lv_slider_set_range(s_slider, 10, 100);
    lv_obj_set_style_radius(s_slider, SLIDER_H / 2, 0);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(OFF_BG), 0);
    lv_obj_set_style_bg_opa(s_slider, LV_OPA_COVER, 0);
    /* A rounded fill rather than clipping to the track: clipping draws the
     * slider through a mask, the page's costliest part while it slides. */
    lv_obj_set_style_radius(s_slider, SLIDER_H / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider, lv_color_hex(ON_BG), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_slider, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s_slider, 8);
    lv_obj_add_event_cb(s_slider, on_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_align(icon(s_slider, &bui_glyph_sun, 0x8e8e93), LV_ALIGN_LEFT_MID, 20, 0);

    /* The switches. */
    for (int i = 0; i < Q_SWITCHES; i++) {
        s_sq[i] = plate(tile, SQ, SQ, 26, (i - 1) * SQ_PITCH, SQ_Y, on_switch, (void *)(intptr_t)i);
        s_sq_icon[i] = icon(s_sq[i], glyph((q_t)i), 0xffffff);
        lv_obj_center(s_sq_icon[i]);
    }

    /* The torch, smallest, at the bottom; feeding and playing either side,
     * each ringed with how full that need is. */
    lv_obj_t *torch = plate(tile, TORCH, TORCH, LV_RADIUS_CIRCLE, 0, TORCH_Y, on_torch_btn, NULL);
    lv_obj_center(icon(torch, &bui_glyph_torch, 0xffffff));
    for (int i = 0; i < 2; i++) {
        lv_obj_t *b = plate(tile, TORCH, TORCH, LV_RADIUS_CIRCLE, (i ? 1 : -1) * CARE_X, TORCH_Y, on_care, (void *)(intptr_t)i);
        lv_obj_center(icon(b, i ? &bui_glyph_ball : &bui_glyph_food, 0xffffff));
        s_need[i] = lv_arc_create(b);
        lv_obj_remove_style_all(s_need[i]);
        lv_obj_set_size(s_need[i], TORCH + 10, TORCH + 10);
        lv_obj_center(s_need[i]);
        lv_obj_add_flag(s_need[i], LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_remove_flag(s_need[i], LV_OBJ_FLAG_CLICKABLE);
        lv_arc_set_bg_angles(s_need[i], 0, 360);
        lv_arc_set_rotation(s_need[i], 270);
        lv_arc_set_range(s_need[i], 0, 100);
        lv_obj_set_style_arc_width(s_need[i], 4, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(s_need[i], true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_need[i], lv_color_hex(i ? 0x30d158 : 0xff9f0a), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(s_need[i], LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_add_flag(b, LV_OBJ_FLAG_OVERFLOW_VISIBLE);   /* the ring sits just outside the button */
    }
    care_paint();

    paint();
    head();
}

void muse_quick_tick(void)
{
    if (!s_page) return;
    head();
    paint();
    care_paint();
}

void muse_quick_shown(void) {}

const char *muse_quick_name(int i)
{
    static const char *const NAMES[] = { "Silent", "Always on", "Face" };
    return i >= 0 && i < Q_SWITCHES ? NAMES[i] : "";
}

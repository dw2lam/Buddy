/*
 * Quick Actions: swipe right from the face, as a watch's Control Center.
 * The face keeps nothing but Muse (and the mic, which is how you talk); the
 * battery, the network and the switches live here.
 *
 *          82%  ·  Motherlan
 *     ( Wi-Fi ) ( Silent ) ( AirPlay )
 *     ( Always on ) ( Torch ) ( Sleep )
 *     ( Bright ) ( Settings ) ( Power )
 *
 * A switch that's on is a white disc with a dark icon, off a dark one with a
 * light icon. Tapping one acts at once; the line under the grid says what
 * changed.
 */
#include "muse_quick.h"

#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "muse_airplay.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_wifi.h"
#include "muse_input.h"

#define BTN 72
#define PITCH_X 104
#define PITCH_Y 100
#define GRID_Y 236      /* the middle row's centre */

typedef enum { Q_WIFI, Q_SILENT, Q_AIRPLAY, Q_AOD, Q_TORCH, Q_SLEEP, Q_BRIGHT, Q_SETTINGS, Q_POWER, Q_COUNT } q_t;

static lv_obj_t *s_page, *s_btn[Q_COUNT], *s_icon[Q_COUNT], *s_head, *s_sub, *s_note, *s_torch;
static const char *const NAMES[Q_COUNT] = {
    "Wi-Fi", "Silent", "AirPlay", "Always on", "Torch", "Sleep", "Brightness", "Settings", "Power",
};

static bool is_on(q_t q)
{
    switch (q) {
    case Q_WIFI: return muse_settings_wifi_on();
    case Q_SILENT: return !muse_settings_speaker_on();
    case Q_AIRPLAY: return muse_airplay_wanted();
    case Q_AOD: return muse_settings_always_on();
    default: return false;
    }
}

static const lv_image_dsc_t *glyph(q_t q)
{
    switch (q) {
    case Q_WIFI: return &bui_glyph_wifi;
    case Q_SILENT: return muse_settings_speaker_on() ? &bui_glyph_speaker : &bui_glyph_speaker_off;
    case Q_AIRPLAY: return &bui_glyph_airplay;
    case Q_AOD: return &bui_glyph_aod;
    case Q_TORCH: return &bui_glyph_torch;
    case Q_SLEEP: return &bui_glyph_moon;
    case Q_BRIGHT: return &bui_glyph_sun;
    case Q_POWER: return &bui_glyph_power;
    default: return NULL;
    }
}

static int8_t s_shown[Q_COUNT];

static void paint(q_t q)
{
    bool on = is_on(q);
    int shown = on | (q == Q_SILENT && !muse_settings_speaker_on()) << 1;
    if (s_shown[q] == shown) return;   /* unchanged: nothing to redraw */
    s_shown[q] = (int8_t)shown;
    lv_obj_set_style_bg_color(s_btn[q], lv_color_hex(on ? 0xf2f2f7 : 0x2c2c2e), 0);
    if (q == Q_SETTINGS) return;   /* a symbol, not a glyph */
    lv_image_set_src(s_icon[q], glyph(q));
    lv_obj_set_style_image_recolor(s_icon[q], lv_color_hex(on ? 0x000000 : 0xffffff), 0);
}

static void note(const char *what)
{
    lv_label_set_text(s_note, what);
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

static void on_tap(lv_event_t *e)
{
    q_t q = (q_t)(intptr_t)lv_event_get_user_data(e);
    char b[48];
    switch (q) {
    case Q_WIFI:
        muse_settings_set_wifi_on(!muse_settings_wifi_on());
        note(muse_settings_wifi_on() ? "Wi-Fi on" : "Wi-Fi off");
        break;
    case Q_SILENT:
        muse_settings_set_speaker_on(!muse_settings_speaker_on());
        note(muse_settings_speaker_on() ? "Muse speaks out loud" : "Silent: replies on screen only");
        break;
    case Q_AIRPLAY:
        muse_airplay_set(!muse_airplay_wanted());
        note(muse_airplay_wanted() ? "AirPlay on: \"Buddy\"" : "AirPlay off");
        break;
    case Q_AOD:
        muse_settings_set_always_on(!muse_settings_always_on());
        note(muse_settings_always_on() ? "Always on" : "Always on off");
        break;
    case Q_TORCH: torch_on(); break;
    case Q_SLEEP: muse_state_set_asleep(true); break;
    case Q_BRIGHT: {
        static const int STEPS[] = { 30, 60, 100 };
        int cur = muse_settings_brightness(), next = STEPS[0];
        for (int i = 0; i < 3; i++) {
            if (cur < STEPS[i]) {
                next = STEPS[i];
                break;
            }
        }
        if (cur >= 100) next = STEPS[0];
        muse_settings_set_brightness(next);
        snprintf(b, sizeof(b), "Brightness %d%%", next);
        note(b);
        break;
    }
    case Q_SETTINGS: muse_ui_open_settings(NULL); break;
    case Q_POWER: muse_ui_open_settings("power"); break;
    default: break;
    }
    for (int i = 0; i < Q_COUNT; i++) paint((q_t)i);
}

static void head(void)
{
    char b[64], s[64];
    muse_power_t p = muse_state_power();
    if (p.battery_pct >= 0) {
        snprintf(b, sizeof(b), "%s%d%%", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct);
    } else {
        snprintf(b, sizeof(b), "%s", p.usb ? LV_SYMBOL_USB " Powered" : "Battery");
    }
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    switch (w.state) {
    case MUSE_WIFI_CONNECTED: snprintf(s, sizeof(s), "%s", w.ssid); break;
    case MUSE_WIFI_OFF: snprintf(s, sizeof(s), "Wi-Fi off"); break;
    case MUSE_WIFI_CONNECTING: snprintf(s, sizeof(s), "Joining %s", w.ssid); break;
    default: snprintf(s, sizeof(s), "Not connected"); break;
    }
    if (strcmp(lv_label_get_text(s_head), b)) lv_label_set_text(s_head, b);
    if (strcmp(lv_label_get_text(s_sub), s)) lv_label_set_text(s_sub, s);
}

void muse_quick_build(lv_obj_t *tile)
{
    s_page = tile;
    lv_obj_set_scrollbar_mode(tile, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(tile, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    const bui_theme_t *t = bui_theme();

    s_head = bui_text(tile, BUI_HEADLINE, t->label, "");
    lv_obj_align(s_head, LV_ALIGN_TOP_MID, 0, 44);
    s_sub = bui_text(tile, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_sub, LV_ALIGN_TOP_MID, 0, 72);

    for (int i = 0; i < Q_COUNT; i++) {
        int r = i / 3, c = i % 3;
        lv_obj_t *b = lv_button_create(tile);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, BTN, BTN);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_opa(b, LV_OPA_60, LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(b, 10);
        lv_obj_align(b, LV_ALIGN_TOP_MID, (c - 1) * PITCH_X, GRID_Y + (r - 1) * PITCH_Y - BTN / 2);
        lv_obj_add_event_cb(b, on_tap, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_btn[i] = b;
        s_shown[i] = -1;
        if (i == Q_SETTINGS) {
            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text(l, LV_SYMBOL_SETTINGS);
            lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
            lv_obj_set_style_text_color(l, lv_color_white(), 0);
            lv_obj_center(l);
            s_icon[i] = l;
        } else {
            s_icon[i] = lv_image_create(b);
            lv_obj_set_style_image_recolor_opa(s_icon[i], LV_OPA_COVER, 0);
            lv_obj_center(s_icon[i]);
        }
        paint((q_t)i);
    }
    s_note = bui_text(tile, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_note, LV_ALIGN_TOP_MID, 0, GRID_Y + PITCH_Y + BTN / 2 + 14);
    head();
}

void muse_quick_tick(void)
{
    if (!s_page) return;
    head();
    for (int i = 0; i < Q_COUNT; i++) paint((q_t)i);
}

void muse_quick_shown(void)
{
    note("");
}

const char *muse_quick_name(int i) { return i >= 0 && i < Q_COUNT ? NAMES[i] : ""; }

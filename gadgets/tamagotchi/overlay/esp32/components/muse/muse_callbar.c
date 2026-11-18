/*
 * The call pill: at the top of the face during a live call with Muse, so
 * it's plain whether the call went through.
 *
 *   Calling...          amber dot, pulsing     connecting
 *   Muse · 0:12         green dot, timer       picked up (a chime plays too)
 *   Hanging up...       grey dot
 *   Call ended · 1:23   grey dot   } for a few seconds after;
 *   Call failed         red dot    } the reason is the caption below
 *
 * It drops in from the top like Care's pill, which it never meets: Care
 * closes when the face stops being idle, as it does for a call.
 */
#include "muse_callbar.h"

#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "esp_timer.h"
#include "muse_voice.h"

#define PILL_H 38
#define PILL_Y 62            /* its corners inside the voice glow's band (34 px in from the rim) */
#define DOT_D 10
#define AFTER_US (4LL * 1000000)   /* how long the ended / failed pill stays */
#define TICK_MS 200

#define C_AMBER 0xff9f0a
#define C_GREEN 0x30d158
#define C_RED 0xff453a
#define C_GREY 0x8e8e93

static lv_obj_t *s_pill, *s_dot, *s_text;
static bool s_shown;
static uint32_t s_dot_color;
static bool s_pulsing;
static lv_timer_t *s_timer;   /* one, though the face may be built again (a theme change) */

static void pulse_cb(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }

static void set_dot(uint32_t color, bool pulse)
{
    if (color != s_dot_color) {
        s_dot_color = color;
        lv_obj_set_style_bg_color(s_dot, lv_color_hex(color), 0);
    }
    if (pulse == s_pulsing) return;
    s_pulsing = pulse;
    lv_anim_delete(s_dot, pulse_cb);
    lv_obj_set_style_opa(s_dot, LV_OPA_COVER, 0);
    if (!pulse) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_dot);
    lv_anim_set_exec_cb(&a, pulse_cb);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_20);
    lv_anim_set_duration(&a, 600);
    lv_anim_set_playback_duration(&a, 600);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
}

static void slide_cb(void *obj, int32_t v)
{
    lv_obj_set_y(obj, PILL_Y - (255 - v) * 18 / 255);
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void hidden_cb(lv_anim_t *a)
{
    if (!s_shown) lv_obj_add_flag(a->var, LV_OBJ_FLAG_HIDDEN);
}

static void show(bool on)
{
    if (on == s_shown) return;
    s_shown = on;
    if (on) {
        lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_pill);
    }
    lv_anim_delete(s_pill, slide_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_pill);
    lv_anim_set_exec_cb(&a, slide_cb);
    lv_anim_set_values(&a, on ? 0 : 255, on ? 255 : 0);
    lv_anim_set_duration(&a, on ? 300 : 220);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, hidden_cb);
    lv_anim_start(&a);
}

static void set_text(const char *t)
{
    if (strcmp(lv_label_get_text(s_text), t)) lv_label_set_text(s_text, t);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    int64_t now = esp_timer_get_time();
    muse_voice_view_t v = muse_voice_call_view();
    char buf[40];
    if (v != MUSE_VOICE_VIEW_NONE) {
        int64_t live = muse_voice_call_live_since();
        if (v == MUSE_VOICE_VIEW_ENDING) {
            set_dot(C_GREY, false);
            set_text("Hanging up...");
        } else if (!live) {
            set_dot(C_AMBER, true);
            set_text("Calling Muse...");
        } else {
            int s = (int)((now - live) / 1000000);
            snprintf(buf, sizeof(buf), "Muse  \xc2\xb7  %d:%02d", s / 60, s % 60);
            set_dot(C_GREEN, v == MUSE_VOICE_VIEW_SPEAKING);   /* it beats while Muse talks */
            set_text(buf);
        }
        show(true);
        return;
    }
    bool failed;
    int secs;
    int64_t ended = muse_voice_call_last(&failed, &secs, NULL, 0);
    if (ended && now - ended < AFTER_US) {
        if (failed) {
            set_dot(C_RED, false);
            set_text("Call failed");
        } else {
            snprintf(buf, sizeof(buf), "Call ended  \xc2\xb7  %d:%02d", secs / 60, secs % 60);
            set_dot(C_GREY, false);
            set_text(buf);
        }
        show(true);
        return;
    }
    show(false);
}

void muse_callbar_build(lv_obj_t *face)
{
    s_pill = lv_obj_create(face);
    lv_obj_remove_style_all(s_pill);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(s_pill, PILL_H);
    lv_obj_set_width(s_pill, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(s_pill, 16, 0);
    lv_obj_set_style_radius(s_pill, PILL_H / 2, 0);
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_pill, 9, 0);
    lv_obj_align(s_pill, LV_ALIGN_TOP_MID, 0, PILL_Y);

    s_dot = lv_obj_create(s_pill);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, DOT_D, DOT_D);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    s_dot_color = 0;
    s_pulsing = false;
    set_dot(C_AMBER, false);

    s_text = bui_text(s_pill, BUI_FOOTNOTE, 0xffffff, "");
    s_shown = false;
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = lv_timer_create(tick, TICK_MS, NULL);
}

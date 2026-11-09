/*
 * Charging: a ring round the very edge of the screen, filled as far as the
 * battery is, breathing slowly while it charges, with the level and the
 * charging power under Muse ("82% · ~2.1 W"). Plugged in, the ring sweeps up
 * to the level first. Asleep (always on), it's only a faint red ring.
 * Unplugged, it all goes.
 *
 * The power is an estimate: the AXP2101 can't measure current, so it's the
 * battery voltage times the charge current it's set to, while it charges at
 * that current, and "topping up" once it tapers (buddy_power.h).
 */
#include "muse_charge.h"

#include <stdio.h>

#include "buddy_ui.h"
#include "esp_timer.h"
#include "muse_state.h"
#include "muse_ui.h"

#define GREEN 0x30d158
#define RED 0xff453a
#define RING_W 8

static lv_obj_t *s_arc, *s_info;
static bool s_was, s_dim_shown;
static int s_sim = -1, s_shown_pct = -1, s_shown_mw = -100;

static void sweep(void *obj, int32_t v) { lv_arc_set_value(obj, (int16_t)v); }
static void breathe(void *obj, int32_t v) { lv_obj_set_style_arc_opa(obj, (lv_opa_t)v, LV_PART_INDICATOR); }

void muse_charge_build(lv_obj_t *face)
{
    s_arc = lv_arc_create(face);
    lv_obj_set_size(s_arc, lv_pct(100), lv_pct(100));
    lv_obj_center(s_arc);
    lv_obj_add_flag(s_arc, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 100);
    lv_obj_set_style_arc_width(s_arc, RING_W, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, RING_W, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(s_arc, 0, 0);

    s_info = bui_text(face, BUI_HEADLINE, GREEN, "");
    lv_obj_add_flag(s_info, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_info, LV_ALIGN_BOTTOM_MID, 0, -40);
}

void muse_charge_simulate(int pct) { s_sim = pct; }

bool muse_charge_showing(void) { return s_was; }

static void colours(bool dim)
{
    uint32_t c = dim ? RED : GREEN;
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(c), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(c), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_arc, dim ? LV_OPA_10 : LV_OPA_20, LV_PART_MAIN);
    lv_anim_delete(s_arc, breathe);
    if (dim) {
        lv_obj_set_style_arc_opa(s_arc, 90, LV_PART_INDICATOR);   /* faint, still */
    } else {
        /* A slow breath, ~3 s in and out. */
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_arc);
        lv_anim_set_exec_cb(&a, breathe);
        lv_anim_set_values(&a, 255, 110);
        lv_anim_set_duration(&a, 1500);
        lv_anim_set_reverse_duration(&a, 1500);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
    lv_obj_set_flag(s_info, LV_OBJ_FLAG_HIDDEN, dim);
}

void muse_charge_tick(void)
{
    if (!s_arc) return;
    static int64_t next;
    int64_t now = esp_timer_get_time();
    if (now < next) return;
    next = now + 500000;
    muse_power_t p = muse_state_power();
    bool charging = s_sim >= 0 || (p.charging && p.battery_pct >= 0);
    int pct = s_sim >= 0 ? s_sim : p.battery_pct;
    int mw = s_sim >= 0 ? (s_sim < 90 ? 2100 : -2) : p.charge_mw;   /* the bench's: as a phone charger */
    bool dim = muse_ui_dim();
    if (charging && !s_was) {
        /* Plugged in: the ring sweeps up to the level. */
        lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_info, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_arc);
        lv_obj_move_foreground(s_info);
        lv_arc_set_value(s_arc, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_arc);
        lv_anim_set_exec_cb(&a, sweep);
        lv_anim_set_values(&a, 0, pct);
        lv_anim_set_duration(&a, 1100);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        s_shown_pct = pct;
        s_shown_mw = -100;
        s_dim_shown = dim;
        colours(dim);
    } else if (!charging && s_was) {
        lv_anim_delete(s_arc, breathe);
        lv_obj_add_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_info, LV_OBJ_FLAG_HIDDEN);
    } else if (charging) {
        if (pct != s_shown_pct) {
            lv_arc_set_value(s_arc, (int16_t)pct);
            s_shown_pct = pct;
            s_shown_mw = -100;
        }
        if (dim != s_dim_shown) {
            s_dim_shown = dim;
            colours(dim);
        }
    }
    s_was = charging;
    if (charging && mw != s_shown_mw) {
        s_shown_mw = mw;
        char b[48];
        if (mw > 0) snprintf(b, sizeof(b), "%d%%  \xC2\xB7  ~%d.%d W", pct, mw / 1000, mw % 1000 / 100);
        else if (mw == -2) snprintf(b, sizeof(b), "%d%%  \xC2\xB7  Topping up", pct);
        else snprintf(b, sizeof(b), "%d%%  \xC2\xB7  Charging", pct);
        lv_label_set_text(s_info, b);
    }
}

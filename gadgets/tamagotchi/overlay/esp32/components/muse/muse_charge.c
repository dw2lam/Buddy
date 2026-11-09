/*
 * Charging: plugged in, a green ring sweeps round the very edge of the screen
 * to the battery's level, with the level in big type in the middle for a few
 * seconds; then a thin ring stays while it charges. Full: the ring rests
 * whole. Unplugged: it goes.
 */
#include "muse_charge.h"

#include <stdio.h>

#include "buddy_ui.h"
#include "esp_timer.h"
#include "muse_state.h"

#define GREEN 0x30d158
#define SHOW_US 3000000
#define RING_W 10

static lv_obj_t *s_arc, *s_big;
static bool s_was;
static int s_sim = -1, s_shown_pct = -1;
static int64_t s_big_until;

static void sweep(void *obj, int32_t v) { lv_arc_set_value(obj, (int16_t)v); }

static void big_opa(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }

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
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(GREEN), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_arc, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(s_arc, 0, 0);

    s_big = lv_obj_create(face);
    lv_obj_remove_style_all(s_big);
    lv_obj_set_size(s_big, 240, 120);
    lv_obj_center(s_big);
    lv_obj_add_flag(s_big, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_big, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(s_big, 60, 0);
    lv_obj_set_style_bg_color(s_big, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_big, LV_OPA_80, 0);
    lv_obj_t *l = lv_label_create(s_big);
    lv_obj_set_style_text_font(l, bui_numerals_font_m(), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(GREEN), 0);
    lv_obj_center(l);
}

void muse_charge_simulate(int pct) { s_sim = pct; }

void muse_charge_tick(void)
{
    if (!s_arc) return;
    static int64_t next;
    int64_t now = esp_timer_get_time();
    if (s_big_until && now > s_big_until) {
        s_big_until = 0;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_big);
        lv_anim_set_exec_cb(&a, big_opa);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_duration(&a, 400);
        lv_anim_set_completed_cb(&a, NULL);
        lv_anim_start(&a);
        lv_obj_set_style_arc_width(s_arc, 4, LV_PART_INDICATOR);   /* thin while it carries on */
        lv_obj_set_style_arc_width(s_arc, 4, LV_PART_MAIN);
    }
    if (now < next) return;
    next = now + 500000;
    muse_power_t p = muse_state_power();
    bool charging = s_sim >= 0 || (p.charging && p.battery_pct >= 0);
    int pct = s_sim >= 0 ? s_sim : p.battery_pct;
    if (charging && !s_was) {
        /* Plugged in: the sweep, and the level big. */
        lv_obj_set_style_arc_width(s_arc, RING_W, LV_PART_INDICATOR);
        lv_obj_set_style_arc_width(s_arc, RING_W, LV_PART_MAIN);
        lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_arc);
        lv_arc_set_value(s_arc, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_arc);
        lv_anim_set_exec_cb(&a, sweep);
        lv_anim_set_values(&a, 0, pct);
        lv_anim_set_duration(&a, 900);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        char b[24];
        snprintf(b, sizeof(b), LV_SYMBOL_CHARGE " %d%%", pct);
        lv_label_set_text(lv_obj_get_child(s_big, 0), b);
        lv_obj_set_style_text_font(lv_obj_get_child(s_big, 0), bui_numerals_font_m(), 0);
        lv_obj_set_style_opa(s_big, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_big, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_big);
        s_big_until = now + SHOW_US;
        s_shown_pct = pct;
    } else if (!charging && s_was) {
        lv_obj_add_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_big, LV_OBJ_FLAG_HIDDEN);
        s_big_until = 0;
    } else if (charging && pct != s_shown_pct && !s_big_until) {
        lv_arc_set_value(s_arc, (int16_t)pct);
        s_shown_pct = pct;
    }
    s_was = charging;
}

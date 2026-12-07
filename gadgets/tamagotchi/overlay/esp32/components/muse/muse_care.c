/*
 * Care: looking after the pet as you would a Tamagotchi (muse_pet.c), on the
 * face itself, so you see it eat, drink, play or brighten as you do it.
 *
 * Swipe left on Muse and six buttons slide in round the rim, Muse still there
 * in the middle: Feed, Water and Play down the right, Clean, Medicine and
 * Lights down the left, each with its need as a ring round it (Medicine's
 * fills red when it's sick: a red cross, brighter then). At the top, a pill
 * with a heart and how it is in a word or two, or what it made of what you
 * just did, love as a bar along its bottom. The mic steps aside meanwhile. Taps on Muse still pet it. Swipe right, or leave it for half a
 * minute, and they slide away. Swipe left once more for Standby, the
 * nightstand clock (muse_standby.c).
 */
#include "muse_pet.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "esp_timer.h"
#include "muse_settings.h"
#include "muse_standby.h"
#include "muse_state.h"
#include "muse_ui.h"

#define BTN_D 56
#define RING_D 66
#define ORBIT_R 192            /* the buttons' centres, from the screen's */
#define OPEN_MS 380
#define CLOSE_MS 240
#define IDLE_CLOSE_US (30LL * 1000000)
#define SAID_US 1600000
#define PILL_W 168
#define PILL_H 38
#define PILL_Y 30
#define NAME_W 180
#define NAME_Y 396            /* its top: under Muse, between Clean and Play */

enum { A_FEED, A_WATER, A_PLAY, A_CLEAN, A_MEDICINE, A_LIGHTS, A_COUNT };

static const struct {
    const char *said;
    const lv_image_dsc_t *glyph;
    uint32_t color;
    float deg;                 /* where round the rim: 0 is 3 o'clock, clockwise */
} ACTIONS[A_COUNT] = {
    [A_FEED] = { "Yum!", &bui_glyph_food, 0xff9f0a, -48 },
    [A_WATER] = { "Ahh", &bui_glyph_drop, 0x0a84ff, 0 },
    [A_PLAY] = { "Wheee!", &bui_glyph_ball, 0x30d158, 48 },
    [A_CLEAN] = { "All clean", &bui_glyph_bubbles, 0x64d2ff, 132 },
    [A_MEDICINE] = { "Feeling better", &bui_glyph_cross, 0xff453a, 180 },
    [A_LIGHTS] = { "", &bui_glyph_moon, 0xbf5af2, 228 },
};

static lv_obj_t *s_layer, *s_btn[A_COUNT], *s_ring[A_COUNT], *s_icon[A_COUNT], *s_pill, *s_love, *s_state, *s_name;
static int s_cx, s_cy;
static float s_p;              /* 0 hidden .. 1 open */
static bool s_open;
static int64_t s_touched, s_said_until;

/* Each button's place along the slide: they come round the rim one after
 * another, from further round, fading in. */
static void place(float p)
{
    s_p = p;
    for (int i = 0; i < A_COUNT; i++) {
        float q = p * 1.5f - (float)i * 0.1f;
        q = q < 0 ? 0 : q > 1 ? 1 : q;
        float e = 1 - (1 - q) * (1 - q) * (1 - q);   /* ease out */
        float side = ACTIONS[i].deg > 90 && ACTIONS[i].deg < 270 ? -1 : 1;   /* the left ones come the other way */
        float a = (ACTIONS[i].deg + side * (1 - e) * 55) * (float)M_PI / 180;
        lv_obj_set_pos(s_ring[i], s_cx + (int)(cosf(a) * ORBIT_R) - RING_D / 2, s_cy + (int)(sinf(a) * ORBIT_R) - RING_D / 2);
        lv_obj_set_style_opa(s_ring[i], (lv_opa_t)(e * 255), 0);
    }
    float t = p < 0 ? 0 : p > 1 ? 1 : p;
    lv_obj_set_style_opa(s_pill, (lv_opa_t)(t * 255), 0);
    lv_obj_set_y(s_pill, PILL_Y - (int)((1 - t) * 18));
    /* Its name comes up from below as the pill comes down. */
    lv_obj_set_style_opa(s_name, (lv_opa_t)(t * 255), 0);
    lv_obj_set_y(s_name, NAME_Y + (int)((1 - t) * 18));
}

/* The name given in Settings, or none. */
static void show_name(void)
{
    const char *name = muse_settings_pet_name();
    if (strcmp(lv_label_get_text(s_name), name)) lv_label_set_text(s_name, name);
    if (name[0]) lv_obj_remove_flag(s_name, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_name, LV_OBJ_FLAG_HIDDEN);
}

static void anim_cb(void *obj, int32_t v)
{
    (void)obj;
    place((float)v / 1000);
}

static void anim_done(lv_anim_t *a)
{
    (void)a;
    if (!s_open) lv_obj_add_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
}

static void slide(bool open)
{
    lv_anim_delete(s_layer, anim_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_layer);
    lv_anim_set_exec_cb(&a, anim_cb);
    lv_anim_set_values(&a, (int32_t)(s_p * 1000), open ? 1000 : 0);
    lv_anim_set_duration(&a, open ? OPEN_MS : CLOSE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);   /* each button eases on its own */
    lv_anim_set_completed_cb(&a, anim_done);
    lv_anim_start(&a);
}

bool muse_care_is_open(void) { return s_open; }

void muse_care_open(void)
{
    if (!s_layer || s_open) return;
    s_open = true;
    s_touched = esp_timer_get_time();
    s_said_until = 0;
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_layer);
    show_name();
    muse_ui_set_swipe_enabled(false);   /* a swipe right is ours now: it closes */
    muse_ui_face_extras_changed();      /* the face's clock and weather step aside */
    muse_care_tick();
    slide(true);
}

/* The page swipes come back once the finger that closed Care has lifted:
 * at once, the same swipe would carry on into Quick Actions. */
static void swipes_back(lv_timer_t *t)
{
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED) return;
    }
    lv_timer_delete(t);
    if (!s_open && !muse_standby_is_open()) muse_ui_set_swipe_enabled(true);   /* on to Standby: still its own */
}

void muse_care_close(void)
{
    if (!s_layer || !s_open) return;
    s_open = false;
    lv_timer_create(swipes_back, 40, NULL);
    muse_ui_face_extras_changed();
    slide(false);
}

static void on_action(lv_event_t *e)
{
    /* Not the lift of a swipe that began on a button (on to Standby, or away). */
    lv_indev_t *in = lv_indev_active();
    if (in && (lv_indev_get_gesture_dir(in) != LV_DIR_NONE || lv_indev_get_press_moved(in))) return;
    muse_care_act((int)(intptr_t)lv_event_get_user_data(e));
}

/* The pill's words; a longer line widens it, so it never runs into the heart. */
static void set_state(const char *text)
{
    if (!strcmp(lv_label_get_text(s_state), text)) return;
    lv_label_set_text(s_state, text);
    lv_point_t sz;
    lv_text_get_size(&sz, text, lv_obj_get_style_text_font(s_state, 0), lv_obj_get_style_text_letter_space(s_state, 0), 0,
                     LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int w = sz.x + 58 > PILL_W ? sz.x + 58 : PILL_W;   /* the heart's 41 px, and 17 after */
    if (lv_obj_get_width(s_pill) != w) {
        lv_obj_set_width(s_pill, w);
        lv_obj_set_x(s_pill, s_cx - w / 2);
    }
}

/* A Care button's action, tapped or from the case's buttons (muse_buttons.c). */
void muse_care_act(int i)
{
    switch (i) {
    case A_FEED: muse_pet_feed(); break;
    case A_WATER: muse_pet_water(); break;
    case A_PLAY: muse_pet_play(); break;
    case A_CLEAN: muse_pet_clean(); break;
    case A_MEDICINE: muse_pet_medicine(); break;
    case A_LIGHTS: muse_pet_lights(); break;
    default: return;
    }
    s_touched = esp_timer_get_time();
    muse_pet_needs_t n;
    muse_pet_needs(&n);
    const char *said = i == A_LIGHTS ? (n.lights_off ? "Goodnight" : "Good morning") : ACTIONS[i].said;
    set_state(said);
    s_said_until = s_touched + SAID_US;
    muse_care_tick();
}

/* The face's own swipes: left brings Care, right sends it away; left again
 * goes on to Standby, the nightstand clock (muse_standby.c). */
static void on_gesture(lv_event_t *e)
{
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_dir_t d = lv_indev_get_gesture_dir(in);
    if (d == LV_DIR_LEFT && !s_open && muse_ui_face_idle()) muse_care_open();
    else if (d == LV_DIR_RIGHT && s_open) muse_care_close();
    else if (d == LV_DIR_LEFT && s_open) muse_standby_open();
    (void)e;
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_image_dsc_t *g, uint32_t color)
{
    lv_obj_t *i = lv_image_create(parent);
    lv_image_set_src(i, g);
    lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(i, lv_color_hex(color), 0);
    lv_obj_remove_flag(i, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(i);
    return i;
}

static lv_obj_t *meter(lv_obj_t *parent, int d, int w, uint32_t color)
{
    lv_obj_t *m = lv_arc_create(parent);
    lv_obj_remove_style_all(m);
    lv_obj_set_size(m, d, d);
    lv_obj_remove_flag(m, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(m, 0, 360);
    lv_arc_set_rotation(m, 270);
    lv_arc_set_range(m, 0, 100);
    lv_obj_set_style_arc_width(m, w, LV_PART_MAIN);
    lv_obj_set_style_arc_color(m, lv_color_hex(0x2c2c2e), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(m, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(m, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(m, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(m, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(m, true, LV_PART_INDICATOR);
    return m;
}

void muse_care_build(lv_obj_t *face)
{
    lv_obj_update_layout(face);
    s_cx = lv_obj_get_width(face) / 2;
    s_cy = lv_obj_get_height(face) / 2;
    /* LVGL hands a gesture to the first object up from the finger that keeps
     * it (no GESTURE_BUBBLE): the face, for these. */
    lv_obj_remove_flag(face, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(face, on_gesture, LV_EVENT_GESTURE, NULL);

    /* Not clickable itself: taps between the buttons reach Muse. */
    s_layer = lv_obj_create(face);
    lv_obj_remove_style_all(s_layer);
    lv_obj_set_size(s_layer, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_layer, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < A_COUNT; i++) {
        lv_obj_t *r = meter(s_layer, RING_D, 4, ACTIONS[i].color);
        lv_obj_add_flag(r, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_t *b = lv_button_create(r);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, BTN_D, BTN_D);
        lv_obj_center(b);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x1c1c1e), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x3a3a3c), LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(b, 6);
        lv_obj_add_event_cb(b, on_action, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_icon[i] = icon(b, ACTIONS[i].glyph, ACTIONS[i].color);
        s_btn[i] = b;
        s_ring[i] = r;
    }
    /* At the top, one line: a heart, how it is, and love as a bar along the
     * bottom of their pill. */
    s_pill = lv_obj_create(s_layer);
    lv_obj_remove_style_all(s_pill);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_size(s_pill, PILL_W, PILL_H);
    lv_obj_set_x(s_pill, s_cx - PILL_W / 2);
    lv_obj_set_style_radius(s_pill, PILL_H / 2, 0);
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(s_pill, true, 0);
    lv_obj_t *heart = icon(s_pill, &bui_glyph_heart, 0xff375f);
    lv_image_set_scale(heart, 200);
    lv_obj_align(heart, LV_ALIGN_LEFT_MID, 10, -1);
    s_state = bui_text(s_pill, BUI_FOOTNOTE, 0xffffff, "");
    lv_obj_align(s_state, LV_ALIGN_CENTER, 12, -1);
    lv_obj_t *track = lv_obj_create(s_pill);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, lv_pct(100), 3);
    lv_obj_align(track, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x3a1420), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    s_love = lv_obj_create(s_pill);
    lv_obj_remove_style_all(s_love);
    lv_obj_set_size(s_love, 0, 3);
    lv_obj_align(s_love, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_love, lv_color_hex(0xff375f), 0);
    lv_obj_set_style_bg_opa(s_love, LV_OPA_COVER, 0);

    s_name = bui_text(s_layer, BUI_HEADLINE, 0xffffff, "");
    lv_obj_add_flag(s_name, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(s_name, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_name, NAME_W);
    lv_obj_set_style_text_align(s_name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_x(s_name, s_cx - NAME_W / 2);
    show_name();
    place(0);
}

void muse_care_tick(void)
{
    if (!s_layer) return;
    if (!s_open) return;
    int64_t now = esp_timer_get_time();
    /* It goes when the face does, or left alone a while. */
    if (!muse_ui_face_idle() || now - s_touched > IDLE_CLOSE_US) {
        muse_care_close();
        return;
    }
    muse_pet_needs_t n;
    muse_pet_needs(&n);
    const float v[A_COUNT] = { n.food, n.water, n.fun, n.clean, n.sick ? 100 : 0, n.energy };
    for (int i = 0; i < A_COUNT; i++) {
        if (lv_arc_get_value(s_ring[i]) != (int)v[i]) lv_arc_set_value(s_ring[i], (int)v[i]);
    }
    int lw = (int)(lv_obj_get_width(s_pill) * n.love / 100);
    if (lv_obj_get_width(s_love) != lw) lv_obj_set_width(s_love, lw);
    /* Medicine only means something when it's sick; Clean lights up when there's a mess. */
    /* Medicine: a red cross on its own red-tinted button, brighter when it's sick. */
    lv_obj_set_style_bg_color(s_btn[A_MEDICINE], lv_color_hex(n.sick ? 0x5a1414 : 0x2a1416), 0);
    lv_obj_set_style_opa(s_icon[A_MEDICINE], n.sick ? LV_OPA_COVER : LV_OPA_70, 0);
    lv_obj_set_style_bg_color(s_btn[A_CLEAN], lv_color_hex(n.poop ? 0x0b3a4a : 0x1c1c1e), 0);
    lv_image_set_src(s_icon[A_LIGHTS], n.lights_off ? &bui_glyph_sun : &bui_glyph_moon);
    if (now < s_said_until) return;
    const char *st = n.sick ? "Not feeling well"
                   : n.asleep ? "Asleep"
                   : n.poop ? "Needs cleaning up"
                   : n.food < 25 ? "Hungry"
                   : n.water < 25 ? "Thirsty"
                   : n.fun < 25 ? "Bored"
                   : n.energy < 20 ? "Tired"
                   : n.love > 70 && n.fun > 60 ? "Happy" : "Doing fine";
    set_state(st);
}

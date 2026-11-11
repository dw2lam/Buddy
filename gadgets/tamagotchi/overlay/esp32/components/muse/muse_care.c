/*
 * Care: the page right of the face, for looking after the pet as you would a
 * Tamagotchi (muse_pet.c). Across the top, how it's doing: a ring for each
 * need. Below, what you can do: feed it, give it water, play, clean up,
 * medicine, and the lights. Each slides back to the face, so you see it eat,
 * drink or brighten.
 */
#include "muse_pet.h"

#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "muse_ui.h"

#define METER_D 50
#define METER_PITCH 60
#define METER_Y 104
#define BTN_D 86
#define BTN_PITCH 104
#define ROW1_Y 196
#define ROW2_Y 306

enum { M_FOOD, M_WATER, M_FUN, M_ENERGY, M_CLEAN, M_LOVE, M_COUNT };
enum { A_FEED, A_WATER, A_PLAY, A_CLEAN, A_MEDICINE, A_LIGHTS, A_COUNT };

static lv_obj_t *s_page, *s_state, *s_meter[M_COUNT], *s_btn[A_COUNT], *s_btn_icon[A_COUNT], *s_btn_label[A_COUNT];
static lv_timer_t *s_back;

static const struct { const lv_image_dsc_t *glyph; uint32_t color; } METERS[M_COUNT] = {
    [M_FOOD] = { &bui_glyph_food, 0xff9f0a },  [M_WATER] = { &bui_glyph_drop, 0x0a84ff },
    [M_FUN] = { &bui_glyph_ball, 0x30d158 },   [M_ENERGY] = { &bui_glyph_moon, 0xbf5af2 },
    [M_CLEAN] = { &bui_glyph_bubbles, 0x64d2ff }, [M_LOVE] = { &bui_glyph_heart, 0xff375f },
};

static const struct { const char *name; const lv_image_dsc_t *glyph; uint32_t color; } ACTIONS[A_COUNT] = {
    [A_FEED] = { "Feed", &bui_glyph_food, 0xff9f0a },       [A_WATER] = { "Water", &bui_glyph_drop, 0x0a84ff },
    [A_PLAY] = { "Play", &bui_glyph_ball, 0x30d158 },       [A_CLEAN] = { "Clean", &bui_glyph_bubbles, 0x64d2ff },
    [A_MEDICINE] = { "Medicine", &bui_glyph_pill, 0xff453a }, [A_LIGHTS] = { "Lights", &bui_glyph_moon, 0xbf5af2 },
};

static void back_to_face(lv_timer_t *t)
{
    (void)t;
    s_back = NULL;
    muse_ui_show_face();
}

static void on_action(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case A_FEED: muse_pet_feed(); break;
    case A_WATER: muse_pet_water(); break;
    case A_PLAY: muse_pet_play(); break;
    case A_CLEAN: muse_pet_clean(); break;
    case A_MEDICINE: muse_pet_medicine(); break;
    case A_LIGHTS: muse_pet_lights(); break;
    default: return;
    }
    muse_care_tick();
    /* Back to the face to see it, once the press has shown. */
    if (!s_back) {
        s_back = lv_timer_create(back_to_face, 350, NULL);
        lv_timer_set_repeat_count(s_back, 1);
    }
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

void muse_care_build(lv_obj_t *tile)
{
    s_page = tile;
    const bui_theme_t *t = bui_theme();
    lv_obj_set_scrollbar_mode(tile, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(tile, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);

    s_state = bui_text(tile, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_state, LV_ALIGN_TOP_MID, 0, 46);

    for (int i = 0; i < M_COUNT; i++) {
        lv_obj_t *m = lv_arc_create(tile);
        lv_obj_remove_style_all(m);
        lv_obj_set_size(m, METER_D, METER_D);
        lv_obj_align(m, LV_ALIGN_TOP_MID, (int)((i - (M_COUNT - 1) / 2.0f) * METER_PITCH), METER_Y - METER_D / 2);
        lv_obj_remove_flag(m, LV_OBJ_FLAG_CLICKABLE);
        lv_arc_set_bg_angles(m, 0, 360);
        lv_arc_set_rotation(m, 270);
        lv_arc_set_range(m, 0, 100);
        lv_obj_set_style_arc_width(m, 4, LV_PART_MAIN);
        lv_obj_set_style_arc_color(m, lv_color_hex(0x2c2c2e), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(m, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_arc_width(m, 4, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(m, lv_color_hex(METERS[i].color), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(m, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(m, true, LV_PART_INDICATOR);
        lv_image_set_scale(icon(m, METERS[i].glyph, METERS[i].color), 180);
        s_meter[i] = m;
    }

    for (int i = 0; i < A_COUNT; i++) {
        int col = i % 3, y = i < 3 ? ROW1_Y : ROW2_Y;
        lv_obj_t *b = lv_button_create(tile);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, BTN_D, BTN_D);
        lv_obj_align(b, LV_ALIGN_TOP_MID, (col - 1) * BTN_PITCH, y);
        lv_obj_set_style_radius(b, 28, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x1c1c1e), 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_opa(b, LV_OPA_60, LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(b, 6);
        lv_obj_add_event_cb(b, on_action, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_btn_icon[i] = icon(b, ACTIONS[i].glyph, ACTIONS[i].color);
        lv_obj_align(s_btn_icon[i], LV_ALIGN_CENTER, 0, -10);
        s_btn_label[i] = bui_text(b, BUI_CAPTION, t->label, ACTIONS[i].name);
        lv_obj_align(s_btn_label[i], LV_ALIGN_BOTTOM_MID, 0, -10);
        s_btn[i] = b;
    }
    muse_care_tick();
}

void muse_care_tick(void)
{
    if (!s_page) return;
    muse_pet_needs_t n;
    muse_pet_needs(&n);
    const float v[M_COUNT] = { n.food, n.water, n.fun, n.energy, n.clean, n.love };
    for (int i = 0; i < M_COUNT; i++) {
        if (lv_arc_get_value(s_meter[i]) != (int)v[i]) lv_arc_set_value(s_meter[i], (int)v[i]);
    }
    /* How it is, in a word or two. */
    char st[48];
    snprintf(st, sizeof(st), "%s", n.sick ? "Not feeling well"
                                  : n.asleep ? "Asleep"
                                  : n.poop ? "Needs cleaning up"
                                  : n.food < 25 ? "Hungry"
                                  : n.water < 25 ? "Thirsty"
                                  : n.fun < 25 ? "Bored"
                                  : n.energy < 20 ? "Tired"
                                  : n.love > 70 && n.fun > 60 ? "Happy" : "Doing fine");
    if (strcmp(lv_label_get_text(s_state), st)) lv_label_set_text(s_state, st);
    /* Medicine only means something when it's sick; Clean glows when there's a mess. */
    lv_obj_set_style_opa(s_btn[A_MEDICINE], n.sick ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_set_style_bg_color(s_btn[A_CLEAN], lv_color_hex(n.poop ? 0x0b3a4a : 0x1c1c1e), 0);
    lv_image_set_src(s_btn_icon[A_LIGHTS], n.lights_off ? &bui_glyph_sun : &bui_glyph_moon);
    const char *lt = n.lights_off ? "Lights on" : "Lights off";
    if (strcmp(lv_label_get_text(s_btn_label[A_LIGHTS]), lt)) lv_label_set_text(s_btn_label[A_LIGHTS], lt);
}

/*
 * Editing the face, the way a watch does it: over the live home screen,
 * one category at a time.
 *
 *   swipe left / right   the next or previous category (dots at the top)
 *   swipe up / down      the next or previous choice in it
 *   tap the value        the next choice
 *   Done, or Home        back to the face
 *
 * Every change is saved and shown at once on the real face underneath: the
 * avatar, its colour and motion; the home style and the voice glow, which
 * plays while its categories are up; the theme, accent and font, with the
 * status line shown so they can be seen. An outline marks what the category
 * changes, and an arc on the right edge says where the choice sits in its
 * list.
 */
#include "muse_face_edit.h"

#include <stdio.h>
#include <string.h>

#include "buddy_avatar.h"
#include "buddy_ui.h"
#include "muse_drawer.h"
#include "muse_pixel_buddy.h"
#include "muse_settings.h"
#include "muse_ui.h"
#include "src/misc/lv_area_private.h"   /* lv_area_is_point_on */

typedef enum { FOCUS_AVATAR, FOCUS_RIM, FOCUS_STATUS } focus_t;

typedef struct {
    const char *name;
    int (*count)(void);
    int (*get)(void);
    void (*set)(int);
    const char *(*label)(int i, char *buf, size_t n);
    uint32_t (*swatch)(int i);      /* a colour to show beside the value, or NULL */
    focus_t focus;
    bool glow;                      /* play the voice glow while this is up */
    bool chrome;                    /* show the status line and controls */
    bool restyle;                   /* theme, accent or font: everything restyles */
} category_t;

/* ---- the categories ---- */

static int n_avatar(void) { return buddy_avatar_type_count() + 1; }
static const char *l_avatar(int i, char *b, size_t n)
{
    (void)b; (void)n;
    return i < buddy_avatar_type_count() ? buddy_avatar_type_name(i) : "Muse";
}

static int n_accent(void) { return bui_accent_count(); }
static const char *l_avatar_colour(int i, char *b, size_t n)
{
    (void)b; (void)n;
    return i == 0 ? "Its own" : bui_accent_name(i);
}
static uint32_t c_avatar_colour(int i)
{
    int av = muse_settings_avatar();
    if (i == 0) return av < buddy_avatar_type_count() ? buddy_avatar_type_color(av) : 0x8c8c8c;
    return bui_accent_color(i);
}

static int n_motion(void) { return BUDDY_MOVE_COUNT; }
static const char *l_motion(int i, char *b, size_t n) { (void)b; (void)n; return buddy_avatar_motion_name(i); }

static int n_skin(void) { return 2; }
static const char *l_skin(int i, char *b, size_t n) { (void)b; (void)n; return buddy_avatar_skin_name(i); }

/* Settings that follow the theme at 0 show what the theme picks. */
static const char *theme_pick(char *b, size_t n, const char *picked)
{
    snprintf(b, n, "Theme · %s", picked);
    return b;
}

static int n_home(void) { return BUI_HOME_COUNT + 1; }
static const char *l_home(int i, char *b, size_t n)
{
    return i == 0 ? theme_pick(b, n, bui_home_name(bui_theme()->home)) : bui_home_name(i - 1);
}

static int n_glow(void) { return BUI_GLOW_STYLE_COUNT + 1; }
static const char *l_glow(int i, char *b, size_t n)
{
    return i == 0 ? theme_pick(b, n, bui_glow_style_name(bui_theme()->glow_style)) : bui_glow_style_name(i - 1);
}

static int n_glow_colour(void) { return BUI_GLOW_PALETTE_COUNT + 1; }
static const char *l_glow_colour(int i, char *b, size_t n)
{
    return i == 0 ? theme_pick(b, n, bui_glow_palette_name(bui_theme()->glow_palette)) : bui_glow_palette_name(i - 1);
}

static int n_theme(void) { return bui_theme_count(); }
static const char *l_theme(int i, char *b, size_t n) { (void)b; (void)n; return bui_theme_name(i); }

static const char *l_accent(int i, char *b, size_t n) { (void)b; (void)n; return bui_accent_name(i); }
static uint32_t c_accent(int i) { return bui_accent_color(i); }

static int n_font(void) { return bui_family_count() + 1; }
static const char *l_font(int i, char *b, size_t n) { (void)b; (void)n; return i == 0 ? "Theme" : bui_family_name(i - 1); }

#define CAT(n, cnt, g, st, lbl, sw, f, gl, ch, rs) \
    { .name = n, .count = cnt, .get = g, .set = st, .label = lbl, .swatch = sw, .focus = f, .glow = gl, .chrome = ch, \
      .restyle = rs }
static const category_t CATS[] = {
    CAT("Avatar", n_avatar, muse_settings_avatar, muse_settings_set_avatar, l_avatar, NULL, FOCUS_AVATAR, false, false, false),
    CAT("Colour", n_accent, muse_settings_avatar_color, muse_settings_set_avatar_color, l_avatar_colour, c_avatar_colour,
        FOCUS_AVATAR, false, false, false),
    CAT("Motion", n_motion, muse_settings_avatar_motion, muse_settings_set_avatar_motion, l_motion, NULL, FOCUS_AVATAR,
        false, false, false),
    CAT("Skin", n_skin, muse_settings_avatar_skin, muse_settings_set_avatar_skin, l_skin, NULL, FOCUS_AVATAR, false, false,
        false),
    CAT("Home", n_home, muse_settings_home, muse_settings_set_home, l_home, NULL, FOCUS_RIM, true, true, false),
    CAT("Glow", n_glow, muse_settings_glow_style, muse_settings_set_glow_style, l_glow, NULL, FOCUS_RIM, true, false, false),
    CAT("Glow colour", n_glow_colour, muse_settings_glow_palette, muse_settings_set_glow_palette, l_glow_colour, NULL,
        FOCUS_RIM, true, false, false),
    CAT("Theme", n_theme, muse_settings_theme, muse_settings_set_theme, l_theme, NULL, FOCUS_STATUS, false, true, true),
    CAT("Accent", n_accent, muse_settings_accent, muse_settings_set_accent, l_accent, c_accent, FOCUS_STATUS, false, true,
        true),
    CAT("Font", n_font, muse_settings_font, muse_settings_set_font, l_font, NULL, FOCUS_STATUS, false, true, true),
};
#define CAT_COUNT (int)(sizeof(CATS) / sizeof(CATS[0]))

/* ---- the overlay ---- */

static lv_obj_t *s_up, *s_down;
static lv_obj_t *s_root, *s_title, *s_dots[CAT_COUNT], *s_pill, *s_value, *s_swatch, *s_done, *s_outline, *s_crown;
static int s_cat;

static void apply(const category_t *c)
{
    if (c->restyle) {
        bui_configure(muse_settings_theme(), muse_settings_accent(), muse_settings_font() - 1);
    }
    muse_pixel_apply();
    if (c->restyle) {
        muse_ui_theme_changed();
    }
}

static void style_text(void)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_set_style_text_color(s_title, lv_color_hex(bui_accent()), 0);
    lv_obj_set_style_text_font(s_title, bui_font(BUI_FOOTNOTE), 0);
    lv_obj_set_style_text_font(s_value, bui_font(BUI_HEADLINE), 0);
    lv_obj_set_style_text_color(s_value, lv_color_hex(t->label), 0);
    lv_obj_set_style_text_font(lv_obj_get_child(s_done, 0), bui_font(BUI_HEADLINE), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_done, 0), lv_color_hex(bui_accent()), 0);
    lv_obj_set_style_border_color(s_outline, lv_color_hex(bui_accent()), 0);
    lv_obj_set_style_arc_color(s_crown, lv_color_hex(t->label), LV_PART_INDICATOR);
}

/* The outline round what this category changes. */
static void place_outline(const category_t *c)
{
    lv_obj_t *canvas = muse_ui_canvas();
    if (c->focus == FOCUS_AVATAR && canvas) {
        int x0, y0, x1, y1;
        lv_area_t a;
        lv_obj_get_coords(canvas, &a);
        if (muse_pixel_smooth()) {
            muse_pixel_bbox(&x0, &y0, &x1, &y1);
        } else {
            x0 = y0 = 0;
            x1 = y1 = lv_area_get_width(&a) - 1;
        }
        /* Square, centred on the avatar, with room for it to move. */
        int cx = a.x1 + (x0 + x1) / 2, cy = a.y1 + (y0 + y1) / 2;
        int half = LV_MAX(x1 - x0, y1 - y0) / 2 + 12;
        lv_obj_set_style_radius(s_outline, 44, 0);
        lv_obj_set_size(s_outline, 2 * half, 2 * half);
        lv_obj_set_pos(s_outline, cx - half, cy - half);
        lv_obj_remove_flag(s_outline, LV_OBJ_FLAG_HIDDEN);
    } else {
        /* The rim is lit; the theme shows in the editor's own type and colour. */
        lv_obj_add_flag(s_outline, LV_OBJ_FLAG_HIDDEN);
    }
}

static void rise(void *obj, int32_t v) { lv_obj_set_style_translate_y(obj, v, 0); }

static void show(bool slide)
{
    const category_t *c = &CATS[s_cat];
    char buf[48];
    int n = c->count(), v = c->get();
    if (v < 0 || v >= n) v = 0;
    lv_label_set_text(s_title, c->name);
    lv_label_set_text(s_value, c->label(v, buf, sizeof(buf)));
    if (c->swatch) {
        lv_obj_set_style_bg_color(s_swatch, lv_color_hex(c->swatch(v)), 0);
        lv_obj_remove_flag(s_swatch, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_swatch, LV_OBJ_FLAG_HIDDEN);
    }
    for (int i = 0; i < CAT_COUNT; i++) {
        lv_obj_set_style_bg_opa(s_dots[i], i == s_cat ? LV_OPA_COVER : LV_OPA_30, 0);
        lv_obj_set_width(s_dots[i], i == s_cat ? 14 : 6);
    }
    /* The crown's arc: this choice's place among the category's. */
    int span = 64, seg = LV_MAX(8, span / LV_MAX(n, 1));
    int start = 360 - span / 2 + (n > 1 ? (span - seg) * v / (n - 1) : (span - seg) / 2);
    lv_arc_set_angles(s_crown, start % 360, (start + seg) % 360);
    place_outline(c);
    muse_ui_edit_state(true, c->chrome, c->glow);
    style_text();
    if (slide) {
        /* A short rise into place for what changed. */
        lv_obj_set_style_translate_y(s_value, 8, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_value);
        lv_anim_set_values(&a, 8, 0);
        lv_anim_set_duration(&a, 160);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&a, rise);
        lv_anim_start(&a);
    }
}

static void step_value(int d)
{
    const category_t *c = &CATS[s_cat];
    int n = c->count(), v = c->get();
    v = ((v + d) % n + n) % n;
    c->set(v);
    apply(c);
    show(true);
}

static void step_cat(int d)
{
    s_cat = ((s_cat + d) % CAT_COUNT + CAT_COUNT) % CAT_COUNT;
    show(true);
}

/* Swipes are measured here, from where the finger went down to where it
 * lifted, rather than by LVGL's gesture: that wants the finger still moving
 * fast at every read, and a slow or hesitant swipe never counts. */
#define SWIPE_PX 36
static lv_point_t s_down_at;

static void on_touch(lv_event_t *e)
{
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(in, &s_down_at);
        return;
    }
    if (code != LV_EVENT_RELEASED) return;
    lv_point_t up;
    lv_indev_get_point(in, &up);
    int dx = up.x - s_down_at.x, dy = up.y - s_down_at.y;
    if (LV_ABS(dx) < SWIPE_PX && LV_ABS(dy) < SWIPE_PX) {
        /* A tap: on the value, the next choice. */
        lv_area_t a;
        lv_obj_get_coords(s_pill, &a);
        lv_area_increase(&a, 12, 12);
        if (lv_area_is_point_on(&a, &up, 0)) step_value(1);
        return;
    }
    if (LV_ABS(dx) > LV_ABS(dy)) step_cat(dx < 0 ? 1 : -1);   /* swipe left: the next category */
    else step_value(dy < 0 ? 1 : -1);                        /* swipe up: the next choice */
}

static void on_done(lv_event_t *e) { (void)e; muse_face_edit_close(); }

static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

bool muse_face_edit_active(void) { return s_root != NULL; }

void muse_face_edit_open(void)
{
    lv_obj_t *face = muse_ui_face();
    if (s_root || !face) return;
    muse_drawer_close_app();
    muse_ui_show_face();
    muse_ui_set_swipe_enabled(false);

    s_root = plain(face);
    lv_obj_set_size(s_root, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_event_cb(s_root, on_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_root, on_touch, LV_EVENT_RELEASED, NULL);
    int w = lv_obj_get_width(face);

    s_outline = plain(s_root);
    lv_obj_set_style_border_width(s_outline, 3, 0);
    lv_obj_set_style_border_opa(s_outline, LV_OPA_COVER, 0);

    /* Category name, small and spaced, over a row of dots. */
    s_title = lv_label_create(s_root);
    lv_obj_set_style_text_letter_space(s_title, 1, 0);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 50);
    lv_obj_t *row = plain(s_root);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 6);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 5, 0);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 78);
    for (int i = 0; i < CAT_COUNT; i++) {
        s_dots[i] = plain(row);
        lv_obj_set_size(s_dots[i], 6, 6);
        lv_obj_set_style_radius(s_dots[i], 3, 0);
        lv_obj_set_style_bg_color(s_dots[i], lv_color_white(), 0);
    }

    /* The value, on a translucent pill a finger can tap. */
    s_pill = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_pill);
    lv_obj_set_size(s_pill, LV_SIZE_CONTENT, 48);
    lv_obj_set_style_pad_hor(s_pill, 20, 0);
    lv_obj_set_style_radius(s_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(0x2a2a2a), 0);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_80, 0);
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(0x444444), LV_STATE_PRESSED);
    lv_obj_set_flex_flow(s_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_pill, 10, 0);
    lv_obj_align(s_pill, LV_ALIGN_BOTTOM_MID, 0, -80);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_swatch = plain(s_pill);
    lv_obj_set_size(s_swatch, 18, 18);
    lv_obj_set_style_radius(s_swatch, 9, 0);
    lv_obj_set_style_bg_opa(s_swatch, LV_OPA_COVER, 0);
    s_value = lv_label_create(s_pill);

    /* A stacked up/down chevron at the pill's end, as a picker has: swipe up or down. */
    lv_obj_t *col = plain(s_pill);
    lv_obj_set_size(col, 16, 28);
    s_up = lv_label_create(col);
    lv_label_set_text(s_up, LV_SYMBOL_UP);
    lv_obj_align(s_up, LV_ALIGN_TOP_MID, 0, -3);
    s_down = lv_label_create(col);
    lv_label_set_text(s_down, LV_SYMBOL_DOWN);
    lv_obj_align(s_down, LV_ALIGN_BOTTOM_MID, 0, 3);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *c = i ? s_down : s_up;
        lv_obj_set_style_text_font(c, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(c, lv_color_hex(0x8c8c8c), 0);
    }

    s_done = lv_button_create(s_root);
    lv_obj_remove_style_all(s_done);
    lv_obj_set_size(s_done, 120, 44);
    lv_obj_align(s_done, LV_ALIGN_BOTTOM_MID, 0, -30);
    lv_obj_set_style_opa(s_done, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_t *dl = lv_label_create(s_done);
    lv_label_set_text(dl, "Done");
    lv_obj_center(dl);
    lv_obj_add_event_cb(s_done, on_done, LV_EVENT_CLICKED, NULL);

    /* The crown's indicator: a thin arc on the right edge. */
    s_crown = lv_arc_create(s_root);
    lv_obj_set_size(s_crown, w - 20, w - 20);
    lv_obj_center(s_crown);
    lv_obj_remove_style(s_crown, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s_crown, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(s_crown, 328, 32);
    lv_obj_set_style_arc_width(s_crown, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_crown, lv_color_hex(0x393939), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_crown, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_crown, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_crown, true, LV_PART_MAIN);

    s_cat = 0;
    show(false);
}

void muse_face_edit_close(void)
{
    if (!s_root) return;
    lv_obj_delete(s_root);
    s_root = NULL;
    muse_ui_edit_state(false, false, false);
    muse_ui_set_swipe_enabled(true);
}

void muse_face_edit_tick(void)
{
    /* The avatar moves; keep its outline with it. */
    if (s_root && CATS[s_cat].focus == FOCUS_AVATAR) {
        place_outline(&CATS[s_cat]);
    }
}

void muse_face_edit_bench(const char *cmd)
{
    if (!strcmp(cmd, "open")) muse_face_edit_open();
    else if (!strcmp(cmd, "close")) muse_face_edit_close();
    else if (!strcmp(cmd, "next")) step_cat(1);
    else if (!strcmp(cmd, "prev")) step_cat(-1);
    else if (!strcmp(cmd, "up")) step_value(1);
    else if (!strcmp(cmd, "down")) step_value(-1);
}

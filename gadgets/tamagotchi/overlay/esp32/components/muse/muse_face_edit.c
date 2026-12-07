/*
 * Editing the face, the way a watch does it: over the live home screen,
 * one category at a time, everything moved by swipes that follow the finger.
 *
 *   swipe left / right   the next or previous category: the names along the
 *                        top slide like a ribbon, the next one peeking in
 *   swipe up / down      the next or previous choice: the avatar itself slides
 *                        out and the next one in, over a wheel of the choices
 *                        with its neighbours faint above and below
 *   tap a faint choice   go to it
 *   Done, or Home        back to the face
 *
 * Theme comes first and stands apart: it's a preset, and picking one sets
 * the home, glow, accent and font to that theme's. The categories after it
 * then change one thing each and list only real choices, never "Theme".
 *
 * Every change is saved and shown at once on the real face underneath. An
 * outline marks what the category changes, and an arc on the right edge says
 * where the choice sits in its list.
 */
#include "muse_face_edit.h"

#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#include "buddy_avatar.h"
#include "buddy_ui.h"
#include "muse_drawer.h"
#include "muse_pixel_buddy.h"
#include "muse_settings.h"
#include "muse_ui.h"
#include "src/misc/lv_anim_private.h"   /* finishing an animation early */
#include "src/misc/lv_area_private.h"   /* lv_area_is_point_on */

typedef enum { FOCUS_AVATAR, FOCUS_RIM, FOCUS_STATUS } focus_t;

typedef struct {
    const char *name;
    int (*count)(void);
    int (*get)(void);
    void (*set)(int);
    const char *(*label)(int i, char *buf, size_t n);
    uint32_t (*swatch)(int i);      /* a colour to show beside the choice, or NULL */
    focus_t focus;
    bool glow;                      /* play the voice glow while this is up */
    bool chrome;                    /* show the status line and controls */
    bool restyle;                   /* theme, accent or font: everything restyles */
} category_t;

/* ---- the categories ---- */

/* Theme: a preset. Picking one drops the changes made on top of the last. */
static int n_theme(void) { return bui_theme_count(); }
static const char *l_theme(int i, char *b, size_t n) { (void)b; (void)n; return bui_theme_name(i); }
static uint32_t c_theme(int i)
{
    int was = muse_settings_theme();
    bui_configure(i, 0, -1);
    uint32_t c = bui_theme()->tint;
    bui_configure(was, muse_settings_accent(), muse_settings_font() - 1);
    return c;
}
static void s_theme(int i)
{
    muse_settings_set_theme(i);
    muse_settings_set_home(0);
    muse_settings_set_glow_style(0);
    muse_settings_set_glow_palette(0);
    muse_settings_set_accent(0);
    muse_settings_set_font(0);
}

static int n_avatar(void) { return muse_pixel_dot_avatar() + 1; }   /* the shapes, the stock Muse, then Dot */
static const char *l_avatar(int i, char *b, size_t n)
{
    (void)b; (void)n;
    return i < buddy_avatar_type_count() ? buddy_avatar_type_name(i) : i == muse_pixel_dot_avatar() ? "Dot" : "Muse";
}

static int n_av_colour(void) { return bui_accent_count(); }
static const char *l_av_colour(int i, char *b, size_t n)
{
    (void)b; (void)n;
    return i == 0 ? "Its own" : bui_accent_name(i);
}
static uint32_t c_av_colour(int i)
{
    int av = muse_settings_avatar();
    if (i == 0) return av < buddy_avatar_type_count() ? buddy_avatar_type_color(av) : 0x8c8c8c;
    return bui_accent_color(i);
}

static int n_motion(void) { return BUDDY_MOVE_COUNT; }
static const char *l_motion(int i, char *b, size_t n) { (void)b; (void)n; return buddy_avatar_motion_name(i); }

static int n_skin(void) { return 2; }
static const char *l_skin(int i, char *b, size_t n) { (void)b; (void)n; return buddy_avatar_skin_name(i); }

static int n_tilt(void) { return 3; }
static const char *l_tilt(int i, char *b, size_t n)
{
    (void)b; (void)n;
    static const char *const N[] = { "Stay still", "Stay centred", "Roll around" };
    return N[i < 0 || i > 2 ? 0 : i];
}

static int n_charge(void) { return 3; }
static const char *l_charge(int i, char *b, size_t n)
{
    (void)b; (void)n;
    static const char *const N[] = { "Off", "Waves", "Glow bar" };
    return N[i < 0 || i > 2 ? 0 : i];
}

static int n_clock(void) { return 4; }
static const char *l_clock(int i, char *b, size_t n)
{
    (void)b; (void)n;
    static const char *const N[] = { "Off", "Time", "Time and date", "Date" };
    return N[i < 0 || i > 3 ? 0 : i];
}

static int n_onoff(void) { return 2; }
static const char *l_onoff(int i, char *b, size_t n) { (void)b; (void)n; return i ? "On" : "Off"; }

/* Settings stored as 0 = the theme's, else 1 + the choice: shown and picked
 * as the choice itself, the theme's standing in for 0. */
static int n_home(void) { return BUI_HOME_COUNT; }
static int g_home(void) { int v = muse_settings_home(); return v ? v - 1 : bui_theme()->home; }
static void s_home(int i) { muse_settings_set_home(i + 1); }
static const char *l_home(int i, char *b, size_t n) { (void)b; (void)n; return bui_home_name(i); }

static int n_glow(void) { return BUI_GLOW_STYLE_COUNT; }
static int g_glow(void) { int v = muse_settings_glow_style(); return v ? v - 1 : bui_theme()->glow_style; }
static void s_glow(int i) { muse_settings_set_glow_style(i + 1); }
static const char *l_glow(int i, char *b, size_t n) { (void)b; (void)n; return bui_glow_style_name(i); }

static int n_glow_colour(void) { return BUI_GLOW_PALETTE_COUNT; }
static int g_glow_colour(void) { int v = muse_settings_glow_palette(); return v ? v - 1 : bui_theme()->glow_palette; }
static void s_glow_colour(int i) { muse_settings_set_glow_palette(i + 1); }
static const char *l_glow_colour(int i, char *b, size_t n) { (void)b; (void)n; return bui_glow_palette_name(i); }

static int n_font(void) { return bui_family_count(); }
static int g_font(void) { int v = muse_settings_font(); return v ? v - 1 : bui_theme()->family; }
static void s_font(int i) { muse_settings_set_font(i + 1); }
static const char *l_font(int i, char *b, size_t n) { (void)b; (void)n; return bui_family_name(i); }

/* Accents: the named ones, after the theme's own tint when it isn't one of them. */
static int named_tint(void)
{
    for (int i = 1; i < bui_accent_count(); i++) {
        if (bui_accent_color(i) == bui_theme()->tint) return i;
    }
    return 0;
}
static int accent_of(int choice) { return named_tint() ? choice + 1 : choice; }
static int n_accent(void) { return bui_accent_count() - (named_tint() ? 1 : 0); }
static int g_accent(void)
{
    int a = muse_settings_accent(), t = named_tint();
    if (a == 0) a = t;
    return t ? a - 1 : a;
}
static void s_accent(int i) { muse_settings_set_accent(accent_of(i)); }
static const char *l_accent(int i, char *b, size_t n)
{
    (void)b; (void)n;
    int a = accent_of(i);
    return a == 0 ? bui_theme()->tint_name : bui_accent_name(a);
}
static uint32_t c_accent(int i) { return bui_accent_color(accent_of(i)); }

#define CAT(n, cnt, g, st, lbl, sw, f, gl, ch, rs) \
    { .name = n, .count = cnt, .get = g, .set = st, .label = lbl, .swatch = sw, .focus = f, .glow = gl, .chrome = ch, \
      .restyle = rs }
static const category_t CATS[] = {
    CAT("Theme", n_theme, muse_settings_theme, s_theme, l_theme, c_theme, FOCUS_STATUS, true, false, true),
    CAT("Avatar", n_avatar, muse_settings_avatar, muse_settings_set_avatar, l_avatar, NULL, FOCUS_AVATAR, false, false, false),
    CAT("Colour", n_av_colour, muse_settings_avatar_color, muse_settings_set_avatar_color, l_av_colour, c_av_colour,
        FOCUS_AVATAR, false, false, false),
    CAT("Motion", n_motion, muse_settings_avatar_motion, muse_settings_set_avatar_motion, l_motion, NULL, FOCUS_AVATAR,
        false, false, false),
    CAT("Skin", n_skin, muse_settings_avatar_skin, muse_settings_set_avatar_skin, l_skin, NULL, FOCUS_AVATAR, false, false,
        false),
    CAT("Tilting", n_tilt, muse_settings_avatar_tilt, muse_settings_set_avatar_tilt, l_tilt, NULL, FOCUS_AVATAR, false,
        false, false),
    CAT("Clock", n_clock, muse_settings_clock, muse_settings_set_clock, l_clock, NULL, FOCUS_STATUS, false, false, false),
    CAT("Weather", n_onoff, muse_settings_wx_comp, muse_settings_set_wx_comp, l_onoff, NULL, FOCUS_STATUS, false, false,
        false),
    CAT("Home", n_home, g_home, s_home, l_home, NULL, FOCUS_RIM, true, true, false),
    CAT("Glow", n_glow, g_glow, s_glow, l_glow, NULL, FOCUS_RIM, true, false, false),
    CAT("Glow colour", n_glow_colour, g_glow_colour, s_glow_colour, l_glow_colour, NULL, FOCUS_RIM, true, false, false),
    CAT("Charging", n_charge, muse_settings_charge_view, muse_settings_set_charge_view, l_charge, NULL, FOCUS_STATUS,
        false, false, false),
    CAT("Accent", n_accent, g_accent, s_accent, l_accent, c_accent, FOCUS_STATUS, false, true, true),
    CAT("Font", n_font, g_font, s_font, l_font, NULL, FOCUS_STATUS, false, true, true),
};
#define CAT_COUNT (int)(sizeof(CATS) / sizeof(CATS[0]))
#define FIRST_CAT 1           /* opens on Avatar; Theme waits to its left */

/* ---- the overlay ---- */

#define RIB_Y 36              /* the category names along the top */
#define RIB_GAP 150           /* from one name to the next */
#define DOTS_Y 64
#define WHEEL_Y 320           /* the middle of the choice wheel */
#define ROW 30                /* from one choice to the next */
#define WHEEL_ROWS 5          /* two each side, so one slides in as it turns */
#define AV_TRAVEL 120         /* how far the avatar slides for a change */
#define PANE_TRAVEL 90        /* how far the wheel slides for a new category */
#define STEP_PX 110           /* finger travel for a whole step */
#define SWIPE_PX 36           /* finger travel that commits one */
#define AXIS_PX 8             /* finger travel before a swipe picks its axis */

typedef struct {
    lv_obj_t *row, *swatch, *label;
    bool shown;
} wheel_row_t;

static lv_obj_t *s_root, *s_names[CAT_COUNT], *s_dots[CAT_COUNT], *s_hint, *s_done, *s_outline, *s_crown;
static wheel_row_t s_rows[WHEEL_ROWS];
static int s_cat, s_v;        /* the category, and the choice the wheel's middle shows */

/* What's on screen, moved by the finger or an animation: */
static int32_t s_rib;         /* the ribbon's place, in 1/256 categories */
static int32_t s_wheel_dy;    /* the wheel's turn, px */
static int32_t s_av_dy;       /* the avatar's slide, px */
static int32_t s_pane_dx;     /* the wheel's slide sideways, px */
static int32_t s_nudge;       /* the opening nudge, degrees of a half sine */
static int s_turn, s_page;    /* a step under way: -1 or 1 */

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

static bool moves_avatar(void) { return CATS[s_cat].focus == FOCUS_AVATAR; }

static void style_text(void)
{
    const bui_theme_t *t = bui_theme();
    for (int i = 0; i < CAT_COUNT; i++) {
        lv_obj_set_style_text_color(s_names[i], lv_color_hex(bui_accent()), 0);
        lv_obj_set_style_text_font(s_names[i], bui_font(BUI_FOOTNOTE), 0);
        lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(i == 0 ? bui_accent() : 0xffffff), 0);
    }
    lv_obj_set_style_text_font(s_hint, bui_font(BUI_FOOTNOTE), 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(t->secondary_label), 0);
    for (int k = 0; k < WHEEL_ROWS; k++) {
        lv_obj_set_style_text_font(s_rows[k].label, bui_font(BUI_HEADLINE), 0);
        lv_obj_set_style_text_color(s_rows[k].label, lv_color_hex(t->label), 0);
    }
    /* Done: a filled pill in the accent, its label dark or light to suit. */
    uint32_t acc = bui_accent();
    int luma = ((acc >> 16 & 0xff) * 3 + (acc >> 8 & 0xff) * 6 + (acc & 0xff)) / 10;
    lv_obj_set_style_bg_color(s_done, lv_color_hex(acc), 0);
    lv_obj_set_style_text_font(lv_obj_get_child(s_done, 0), bui_font(BUI_HEADLINE), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_done, 0), lv_color_hex(luma > 150 ? 0x000000 : 0xffffff), 0);
    lv_obj_set_style_border_color(s_outline, lv_color_hex(bui_accent()), 0);
    lv_obj_set_style_arc_color(s_crown, lv_color_hex(t->label), LV_PART_INDICATOR);
}

/* The outline round what this category changes: still while the avatar slides. */
static int64_t s_outline_due;

static void place_outline(void)
{
    s_outline_due = esp_timer_get_time() + 400000;   /* again once it has settled */
    lv_obj_t *canvas = muse_ui_canvas();
    if (moves_avatar() && canvas) {
        int x0, y0, x1, y1, ox, oy, px;
        lv_area_t a;
        lv_obj_get_coords(canvas, &a);
        muse_ui_avatar_origin(&ox, &oy, &px);
        lv_area_move(&a, ox, oy);
        if (muse_pixel_smooth()) {
            muse_pixel_bbox(&x0, &y0, &x1, &y1);
        } else {
            x0 = y0 = 0;
            x1 = y1 = px - 1;
        }
        int cx = a.x1 + (x0 + x1) / 2, cy = a.y1 - s_av_dy + (y0 + y1) / 2;
        int half = LV_MAX(x1 - x0, y1 - y0) / 2 + 12;
        lv_obj_set_style_radius(s_outline, 44, 0);
        lv_obj_set_size(s_outline, 2 * half, 2 * half);
        lv_obj_set_pos(s_outline, cx - half, cy - half);
        lv_obj_remove_flag(s_outline, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_outline, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---- layout, from the state above ---- */

static void layout_ribbon(void)
{
    for (int i = 0; i < CAT_COUNT; i++) {
        int x = (i * 256 - s_rib) * RIB_GAP / 256;
        if (i == 0) x -= 16;   /* Theme stands a little apart */
        int ax = LV_ABS(x);
        bool far = ax > RIB_GAP * 3 / 2;
        lv_obj_set_flag(s_names[i], LV_OBJ_FLAG_HIDDEN, far);
        if (far) continue;
        lv_obj_set_style_translate_x(s_names[i], x, 0);
        lv_obj_set_style_opa(s_names[i], 255 - LV_MIN(ax, RIB_GAP) * 140 / RIB_GAP, 0);
    }
}

static void layout_wheel(void)
{
    int fade = 255 - LV_MIN(LV_ABS(s_pane_dx) * 255 / PANE_TRAVEL, 255);
    for (int k = 0; k < WHEEL_ROWS; k++) {
        wheel_row_t *r = &s_rows[k];
        if (!r->shown) continue;
        int y = (k - WHEEL_ROWS / 2) * ROW + s_wheel_dy;
        int d = LV_ABS(y) * 256 / ROW;   /* rows from the middle, in 1/256 */
        int opa = d <= 256 ? 255 - 180 * d / 256 : d < 512 ? 75 * (512 - d) / 256 : 0;
        lv_obj_set_style_translate_y(r->row, y, 0);
        lv_obj_set_style_translate_x(r->row, s_pane_dx, 0);
        lv_obj_set_style_opa(r->row, opa * fade / 255, 0);
    }
    lv_obj_set_style_translate_x(s_hint, s_pane_dx, 0);
    lv_obj_set_style_opa(s_hint, fade, 0);
}

static void layout_avatar(void)
{
    lv_obj_t *cv = muse_ui_canvas();
    if (!cv) return;
    int a = LV_ABS(s_av_dy);
    lv_obj_set_style_translate_y(cv, s_av_dy, 0);
    lv_obj_set_style_opa(cv, a >= AV_TRAVEL ? 0 : 255 - a * 255 / AV_TRAVEL, 0);
}

static void fill_wheel(void)
{
    const category_t *c = &CATS[s_cat];
    int n = c->count();
    char buf[48];
    for (int k = 0; k < WHEEL_ROWS; k++) {
        wheel_row_t *r = &s_rows[k];
        int v = s_v + k - WHEEL_ROWS / 2;
        r->shown = v >= 0 && v < n;
        lv_obj_set_flag(r->row, LV_OBJ_FLAG_HIDDEN, !r->shown);
        if (!r->shown) continue;
        lv_label_set_text(r->label, c->label(v, buf, sizeof(buf)));
        if (c->swatch) {
            lv_obj_set_style_bg_color(r->swatch, lv_color_hex(c->swatch(v)), 0);
            lv_obj_remove_flag(r->swatch, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(r->swatch, LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* The crown's arc: this choice's place among the category's. */
    int span = 64, seg = LV_MAX(8, span / LV_MAX(n, 1));
    int start = 360 - span / 2 + (n > 1 ? (span - seg) * s_v / (n - 1) : (span - seg) / 2);
    lv_arc_set_angles(s_crown, start % 360, (start + seg) % 360);
}

/* The category's own things: the wheel at its choice, dots, outline, what plays. */
static void show_category(void)
{
    const category_t *c = &CATS[s_cat];
    int n = c->count();
    s_v = c->get();
    if (s_v < 0 || s_v >= n) s_v = 0;
    s_wheel_dy = 0;
    for (int i = 0; i < CAT_COUNT; i++) {
        lv_obj_set_style_bg_opa(s_dots[i], i == s_cat ? LV_OPA_COVER : LV_OPA_30, 0);
        lv_obj_set_width(s_dots[i], i == s_cat ? 14 : 6);
    }
    lv_obj_set_flag(s_hint, LV_OBJ_FLAG_HIDDEN, s_cat != 0);
    muse_ui_edit_state(true, c->chrome, c->glow);
    style_text();
    fill_wheel();
    layout_wheel();
    place_outline();
}

/* ---- animation ---- */

static void set_var(void *var, int32_t v)
{
    *(int32_t *)var = v;
    if (var == &s_rib) layout_ribbon();
    else if (var == &s_av_dy) layout_avatar();
    else layout_wheel();
}

static void tween(int32_t *var, int32_t to, uint32_t ms, lv_anim_path_cb_t path, lv_anim_completed_cb_t done)
{
    lv_anim_delete(var, set_var);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, set_var);
    lv_anim_set_values(&a, *var, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, path);
    if (done) lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

/* Jumps an animation (and whatever it starts when done) to its end. */
static void finish(int32_t *var)
{
    lv_anim_t *a;
    while ((a = lv_anim_get(var, set_var)) != NULL) {
        lv_anim_t copy = *a;
        lv_anim_delete(var, set_var);
        set_var(var, copy.end_value);
        if (copy.completed_cb) copy.completed_cb(&copy);
    }
}

static void stop_nudge(void);

static void finish_all(void)
{
    stop_nudge();
    finish(&s_pane_dx);   /* a new category first: it resets the wheel */
    finish(&s_rib);
    finish(&s_wheel_dy);
    finish(&s_av_dy);
}

/* The wheel has turned a row: the choice changes under it, and the avatar,
 * gone out one side, comes in from the other as the new one. */
static void turned(lv_anim_t *a)
{
    (void)a;
    const category_t *c = &CATS[s_cat];
    int d = s_turn;
    s_turn = 0;
    s_v += d;
    c->set(s_v);
    apply(c);
    if (c->restyle) style_text();
    s_wheel_dy = 0;
    fill_wheel();
    layout_wheel();
    if (moves_avatar()) {
        lv_anim_delete(&s_av_dy, set_var);
        s_av_dy = d * AV_TRAVEL;
        layout_avatar();
        tween(&s_av_dy, 0, 300, lv_anim_path_ease_out, NULL);
    }
}

/* One choice on (d = 1, a swipe up) or back (-1), from wherever the drag left it. */
static void turn(int d)
{
    int n = CATS[s_cat].count();
    if (s_turn || s_v + d < 0 || s_v + d >= n) {
        tween(&s_wheel_dy, 0, 260, lv_anim_path_overshoot, NULL);   /* the end: spring back */
        if (moves_avatar()) tween(&s_av_dy, 0, 260, lv_anim_path_overshoot, NULL);
        return;
    }
    s_turn = d;
    if (moves_avatar()) tween(&s_av_dy, -d * AV_TRAVEL, 150, lv_anim_path_ease_in, NULL);
    tween(&s_wheel_dy, -d * ROW, 150, lv_anim_path_ease_out, turned);
}

/* The wheel, gone out one side, comes back in from the other with the new category. */
static void paged(lv_anim_t *a)
{
    (void)a;
    int d = s_page;
    s_page = 0;
    s_cat += d;
    show_category();
    s_pane_dx = d * PANE_TRAVEL;
    layout_wheel();
    tween(&s_pane_dx, 0, 240, lv_anim_path_ease_out, NULL);
}

/* The next category (d = 1, a swipe left) or the last. */
static void page(int d)
{
    if (s_page || s_cat + d < 0 || s_cat + d >= CAT_COUNT) {
        tween(&s_rib, s_cat * 256, 280, lv_anim_path_overshoot, NULL);
        tween(&s_pane_dx, 0, 280, lv_anim_path_overshoot, NULL);
        return;
    }
    s_page = d;
    tween(&s_rib, (s_cat + d) * 256, 300, lv_anim_path_ease_out, NULL);
    tween(&s_pane_dx, -d * PANE_TRAVEL, 120, lv_anim_path_ease_in, paged);
}

/* On opening: the avatar and wheel bob up a little and settle, to show they move. */
static void nudge_exec(void *var, int32_t deg)
{
    (void)var;
    int32_t s = lv_trigo_sin((int16_t)deg);   /* 0..32767 */
    s_nudge = deg;
    s_wheel_dy = -(s * 8) / 32767;
    layout_wheel();
    if (moves_avatar()) {
        s_av_dy = -(s * 18) / 32767;
        layout_avatar();
    }
}

static void stop_nudge(void)
{
    if (lv_anim_delete(&s_nudge, nudge_exec)) {
        nudge_exec(&s_nudge, 0);
    }
}

static void start_nudge(void)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_nudge);
    lv_anim_set_exec_cb(&a, nudge_exec);
    lv_anim_set_values(&a, 0, 180);
    lv_anim_set_delay(&a, 500);
    lv_anim_set_duration(&a, 700);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* ---- touch ---- */

/* Swipes are measured here, from where the finger went down, rather than by
 * LVGL's gesture: that wants the finger still moving fast at every read, so a
 * slow or hesitant swipe never counts, and it can't follow the finger. */
static lv_point_t s_down_at;
static char s_axis;           /* 0 until the finger has gone one way: 'h' or 'v' */

/* Past the ends, the drag gives a quarter as much. */
static int32_t resist(int32_t moved, bool more)
{
    return more ? moved : moved / 4;
}

static void on_touch(lv_event_t *e)
{
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if (code == LV_EVENT_PRESSED) {
        finish_all();
        s_down_at = p;
        s_axis = 0;
        return;
    }
    int dx = p.x - s_down_at.x, dy = p.y - s_down_at.y;
    if (code == LV_EVENT_PRESSING) {
        if (!s_axis && LV_MAX(LV_ABS(dx), LV_ABS(dy)) >= AXIS_PX) s_axis = LV_ABS(dx) > LV_ABS(dy) ? 'h' : 'v';
        if (s_axis == 'h') {
            bool more = dx < 0 ? s_cat + 1 < CAT_COUNT : s_cat > 0;
            int32_t m = resist(dx, more);
            s_rib = s_cat * 256 - m * 256 / RIB_GAP;
            s_pane_dx = LV_CLAMP(-PANE_TRAVEL, m * PANE_TRAVEL / STEP_PX, PANE_TRAVEL);
            layout_ribbon();
            layout_wheel();
        } else if (s_axis == 'v') {
            bool more = dy < 0 ? s_v + 1 < CATS[s_cat].count() : s_v > 0;
            int32_t m = LV_CLAMP(-STEP_PX, resist(dy, more), STEP_PX);
            s_wheel_dy = m * ROW / STEP_PX;
            layout_wheel();
            if (moves_avatar()) {
                s_av_dy = m * AV_TRAVEL / STEP_PX;
                layout_avatar();
            }
        }
        return;
    }
    if (code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return;
    char axis = s_axis;
    s_axis = 0;
    if (axis == 'h') {
        if (LV_ABS(dx) >= SWIPE_PX) page(dx < 0 ? 1 : -1);
        else page(0);
    } else if (axis == 'v') {
        if (LV_ABS(dy) >= SWIPE_PX) turn(dy < 0 ? 1 : -1);
        else turn(0);
    } else if (code == LV_EVENT_RELEASED) {
        /* A tap on a faint choice above or below goes to it. */
        for (int k = WHEEL_ROWS / 2 - 1; k <= WHEEL_ROWS / 2 + 1; k += 2) {
            lv_area_t a;
            if (!s_rows[k].shown) continue;
            lv_obj_get_coords(s_rows[k].row, &a);
            lv_area_increase(&a, 16, 2);
            if (lv_area_is_point_on(&a, &p, 0)) {
                turn(k > WHEEL_ROWS / 2 ? 1 : -1);
                break;
            }
        }
    }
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
    lv_obj_add_event_cb(s_root, on_touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_root, on_touch, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_root, on_touch, LV_EVENT_PRESS_LOST, NULL);
    int w = lv_obj_get_width(face);

    s_outline = plain(s_root);
    lv_obj_set_style_border_width(s_outline, 3, 0);
    lv_obj_set_style_border_opa(s_outline, LV_OPA_COVER, 0);

    /* The category names, a ribbon along the top. */
    for (int i = 0; i < CAT_COUNT; i++) {
        s_names[i] = lv_label_create(s_root);
        lv_label_set_text(s_names[i], CATS[i].name);
        lv_obj_set_width(s_names[i], RIB_GAP - 8);
        lv_obj_set_style_text_align(s_names[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_letter_space(s_names[i], 1, 0);
        lv_label_set_long_mode(s_names[i], LV_LABEL_LONG_MODE_CLIP);
        lv_obj_align(s_names[i], LV_ALIGN_TOP_MID, 0, RIB_Y);
    }
    /* Dots under them, Theme's a little apart and in the accent. */
    lv_obj_t *row = plain(s_root);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 6);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 5, 0);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, DOTS_Y);
    for (int i = 0; i < CAT_COUNT; i++) {
        s_dots[i] = plain(row);
        lv_obj_set_size(s_dots[i], 6, 6);
        lv_obj_set_style_radius(s_dots[i], 3, 0);
        if (i == 1) lv_obj_set_style_margin_left(s_dots[i], 7, 0);
    }
    s_hint = lv_label_create(s_root);
    lv_label_set_text(s_hint, "A preset: home, glow, accent, font");
    lv_obj_align(s_hint, LV_ALIGN_TOP_MID, 0, DOTS_Y + 14);

    /* The choice wheel. */
    for (int k = 0; k < WHEEL_ROWS; k++) {
        wheel_row_t *r = &s_rows[k];
        r->row = plain(s_root);
        lv_obj_set_size(r->row, LV_SIZE_CONTENT, ROW - 2);
        lv_obj_set_flex_flow(r->row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r->row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(r->row, 8, 0);
        lv_obj_align(r->row, LV_ALIGN_TOP_MID, 0, WHEEL_Y - (ROW - 2) / 2);
        r->swatch = plain(r->row);
        lv_obj_set_size(r->swatch, 14, 14);
        lv_obj_set_style_radius(r->swatch, 7, 0);
        lv_obj_set_style_bg_opa(r->swatch, LV_OPA_COVER, 0);
        r->label = lv_label_create(r->row);
    }

    s_done = lv_button_create(s_root);
    lv_obj_remove_style_all(s_done);
    lv_obj_set_size(s_done, 136, 44);
    lv_obj_align(s_done, LV_ALIGN_BOTTOM_MID, 0, -36);
    lv_obj_set_style_radius(s_done, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_done, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_done, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(s_done, 10);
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

    s_cat = FIRST_CAT;
    s_rib = s_cat * 256;
    s_av_dy = s_pane_dx = 0;
    s_turn = s_page = 0;
    s_axis = 0;
    show_category();
    layout_ribbon();
    start_nudge();
}

void muse_face_edit_close(void)
{
    if (!s_root) return;
    lv_anim_delete(&s_nudge, NULL);
    lv_anim_delete(&s_rib, NULL);
    lv_anim_delete(&s_wheel_dy, NULL);
    lv_anim_delete(&s_pane_dx, NULL);
    lv_anim_delete(&s_av_dy, NULL);
    if (s_turn) {
        /* Mid-turn: the choice was being made; make it. */
        turned(NULL);
        lv_anim_delete(&s_av_dy, NULL);
    }
    s_turn = s_page = 0;
    s_av_dy = 0;
    layout_avatar();
    lv_obj_delete(s_root);
    s_root = NULL;
    muse_ui_edit_state(false, false, false);
    muse_ui_set_swipe_enabled(true);
}

/* The outline is placed when a category or choice changes and once more when
 * the new avatar has settled, then stays put: breathing and dancing don't
 * move the box. */
void muse_face_edit_tick(void)
{
    if (s_root && moves_avatar() && s_outline_due && esp_timer_get_time() >= s_outline_due) {
        place_outline();
        s_outline_due = 0;   /* settled: no more till the next change */
    }
}

void muse_face_edit_bench(const char *cmd)
{
    if (!strcmp(cmd, "open")) muse_face_edit_open();
    else if (!strcmp(cmd, "close")) muse_face_edit_close();
    else if (!s_root) return;
    else if (!strcmp(cmd, "next")) { finish_all(); page(1); }
    else if (!strcmp(cmd, "prev")) { finish_all(); page(-1); }
    else if (!strcmp(cmd, "up")) { finish_all(); turn(1); }
    else if (!strcmp(cmd, "down")) { finish_all(); turn(-1); }
    else if (!strcmp(cmd, "state")) {
        char buf[48];
        finish_all();
        printf("@edit cat=%s value=%s (%d/%d)\n", CATS[s_cat].name, CATS[s_cat].label(s_v, buf, sizeof(buf)), s_v,
               CATS[s_cat].count());
        fflush(stdout);
    }
}

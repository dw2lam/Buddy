/*
 * A keyboard for the round screen, as easy to hit as a watch's can be: half
 * of a QWERTY at a time, so every key is twice the width of a full row's
 * (~87 px, a phone's key). The arrow key, or a swipe across the keys, turns
 * to the other half.
 *
 *     q w e r t        |      y u i o p
 *     a s d f g        |      h j k l ,
 *     ⇧ z x c v        |      b n m  ⌫
 *    123 space →       |     ← space .
 *
 *           ( Done )
 *
 * The rows step in where the circle narrows. A key types when the finger
 * lifts, not when it lands, so a finger that lands a key off slides onto the
 * right one; a bubble over the finger shows which. A touch goes to the
 * nearest key in the nearest row, so there are no dead gaps. Done is apart,
 * a pill at the bottom where the face editor has its Done, so it's never hit
 * by a key that missed.
 * Shift is for one letter, twice quickly locks capitals; delete repeats while
 * held; two spaces make a full stop. 123 and #+= hold digits and symbols.
 */
#include "muse_qwerty.h"

#include <string.h>

#include "buddy_ui.h"
#include "src/misc/lv_area_private.h"   /* lv_area_is_point_on */

#define W 436           /* the keyboard's width; 20 units across */
#define ROW_PITCH 60
#define KEY_H 54
#define GAP 4
#define ROWS 4
#define MAX_KEYS 12
#define REPEAT_DELAY_MS 420
#define REPEAT_MS 80
#define DOUBLE_TAP_MS 350

enum { M_LOWER, M_UPPER, M_DIGITS, M_SYMBOLS, M_COUNT };

/* What a key does when it isn't plain text. */
enum { K_TEXT, K_SPACER, K_SHIFT, K_BACK, K_DIGITS, K_SYMBOLS, K_LETTERS, K_SPACE, K_DONE, K_HALF };

typedef struct {
    const char *text;   /* typed, and shown */
    uint8_t kind;
    uint8_t units;      /* width, in twentieths of the keyboard */
} key_t;

#define T(s) { s, K_TEXT, 2 }
#define SP(u) { NULL, K_SPACER, u }
#define END { NULL, 0, 0 }


/* Halves: keys of 4 units (a fifth of the width). */
#define H(s) { s, K_TEXT, 4 }
#define FLIP(t) { t, K_HALF, 4 }
static const key_t HALVES[M_COUNT][2][ROWS][MAX_KEYS] = {
    [M_LOWER] = {
        { { H("q"), H("w"), H("e"), H("r"), H("t"), END },
          { H("a"), H("s"), H("d"), H("f"), H("g"), END },
          { { NULL, K_SHIFT, 4 }, H("z"), H("x"), H("c"), H("v"), END },
          { SP(1), { "123", K_DIGITS, 4 }, { "space", K_SPACE, 10 }, FLIP(LV_SYMBOL_RIGHT), SP(1), END } },
        { { H("y"), H("u"), H("i"), H("o"), H("p"), END },
          { H("h"), H("j"), H("k"), H("l"), H(","), END },
          { H("b"), H("n"), H("m"), { NULL, K_BACK, 8 }, END },
          { SP(1), FLIP(LV_SYMBOL_LEFT), { "space", K_SPACE, 10 }, H("."), SP(1), END } },
    },
    [M_UPPER] = {
        { { H("Q"), H("W"), H("E"), H("R"), H("T"), END },
          { H("A"), H("S"), H("D"), H("F"), H("G"), END },
          { { NULL, K_SHIFT, 4 }, H("Z"), H("X"), H("C"), H("V"), END },
          { SP(1), { "123", K_DIGITS, 4 }, { "space", K_SPACE, 10 }, FLIP(LV_SYMBOL_RIGHT), SP(1), END } },
        { { H("Y"), H("U"), H("I"), H("O"), H("P"), END },
          { H("H"), H("J"), H("K"), H("L"), H(","), END },
          { H("B"), H("N"), H("M"), { NULL, K_BACK, 8 }, END },
          { SP(1), FLIP(LV_SYMBOL_LEFT), { "space", K_SPACE, 10 }, H("."), SP(1), END } },
    },
    [M_DIGITS] = {
        { { H("1"), H("2"), H("3"), H("4"), H("5"), END },
          { H("-"), H("/"), H(":"), H(";"), H("("), END },
          { { "#+=", K_SYMBOLS, 4 }, H("."), H(","), H("?"), H("!"), END },
          { SP(1), { "ABC", K_LETTERS, 4 }, { "space", K_SPACE, 10 }, FLIP(LV_SYMBOL_RIGHT), SP(1), END } },
        { { H("6"), H("7"), H("8"), H("9"), H("0"), END },
          { H(")"), H("$"), H("&"), H("@"), H("\""), END },
          { H("'"), H("_"), H("%"), { NULL, K_BACK, 8 }, END },
          { SP(1), FLIP(LV_SYMBOL_LEFT), { "space", K_SPACE, 10 }, H("."), SP(1), END } },
    },
    [M_SYMBOLS] = {
        { { H("["), H("]"), H("{"), H("}"), H("#"), END },
          { H("_"), H("\\"), H("|"), H("~"), H("<"), END },
          { { "123", K_DIGITS, 4 }, H("^"), H("*"), H("+"), H("="), END },
          { SP(1), { "ABC", K_LETTERS, 4 }, { "space", K_SPACE, 10 }, FLIP(LV_SYMBOL_RIGHT), SP(1), END } },
        { { H(">"), H("`"), H("\xC2\xB0"), H("\xE2\x80\xA2"), H("="), END },
          { H("@"), H("!"), H("?"), H("'"), H("\""), END },
          { H("."), H(","), H("%"), { NULL, K_BACK, 8 }, END },
          { SP(1), FLIP(LV_SYMBOL_LEFT), { "space", K_SPACE, 10 }, H("."), SP(1), END } },
    },
};

typedef struct {
    lv_obj_t *obj, *label;
    const key_t *key;
    int16_t cx, cy;     /* centre, in the keyboard */
} slot_t;

static lv_obj_t *s_kb, *s_ta, *s_bubble, *s_bubble_lbl, *s_done;
static slot_t s_slots[ROWS][MAX_KEYS];
static int s_count[ROWS];
static int s_mode, s_half;          /* the half showing: 0 left, 1 right */
static lv_point_t s_press_at;
static bool s_swiped;               /* this press turned the half: it types nothing */
static bool s_shift_once, s_caps, s_password;
static uint32_t s_shift_ms, s_space_ms;
static slot_t *s_down;          /* under the finger now */
static lv_timer_t *s_repeat;

static const uint32_t KEY = 0x3a3a3c, FUNC = 0x2a2a2c, LIT = 0x5c5c60;

static void paint(slot_t *s, bool pressed)
{
    const key_t *k = s->key;
    uint32_t bg = k->kind == K_TEXT || k->kind == K_SPACE ? KEY : FUNC;
    uint32_t fg = 0xffffff;
    if (k->kind == K_DONE) bg = bui_accent();
    if (k->kind == K_SHIFT && (s_shift_once || s_caps)) {
        bg = 0xf2f2f7;
        fg = 0x000000;
    }
    if (pressed) bg = k->kind == K_DONE ? bg : LIT;
    lv_obj_set_style_bg_color(s->obj, lv_color_hex(bg), 0);
    lv_obj_set_style_opa(s->obj, pressed && k->kind == K_DONE ? LV_OPA_70 : LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s->label, lv_color_hex(fg), 0);
}

static void build_mode(int mode)
{
    s_mode = mode;
    lv_obj_clean(s_kb);
    s_bubble = NULL;
    s_down = NULL;
    float unit = (float)W / 20;
    for (int r = 0; r < ROWS; r++) {
        int n = 0;
        float x = 0;
        int cy = r * ROW_PITCH + ROW_PITCH / 2;
        for (const key_t *k = HALVES[mode][s_half][r]; k->units; k++) {
            float w = k->units * unit;
            if (k->kind != K_SPACER) {
                slot_t *s = &s_slots[r][n++];
                s->key = k;
                s->cx = (int16_t)(x + w / 2);
                s->cy = (int16_t)cy;
                s->obj = lv_obj_create(s_kb);
                lv_obj_remove_style_all(s->obj);
                lv_obj_remove_flag(s->obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_set_size(s->obj, (int32_t)w - GAP, KEY_H);
                lv_obj_set_pos(s->obj, (int32_t)(x + GAP / 2.0f), cy - KEY_H / 2);
                lv_obj_set_style_radius(s->obj, 10, 0);
                lv_obj_set_style_bg_opa(s->obj, LV_OPA_COVER, 0);
                s->label = lv_label_create(s->obj);
                const char *t = k->text;
                if (k->kind == K_SHIFT) t = s_caps ? LV_SYMBOL_UP LV_SYMBOL_UP : LV_SYMBOL_UP;
                if (k->kind == K_BACK) t = LV_SYMBOL_BACKSPACE;
                lv_label_set_text(s->label, t);
                bool small = k->kind != K_TEXT && k->kind != K_HALF;
                lv_obj_set_style_text_font(s->label, bui_font(small ? BUI_SUBHEADLINE : BUI_TITLE), 0);
                lv_obj_center(s->label);
                paint(s, false);
            }
            x += w;
        }
        s_count[r] = n;
    }
    /* The bubble over the finger: the key, bigger. */
    s_bubble = lv_obj_create(s_kb);
    lv_obj_remove_style_all(s_bubble);
    lv_obj_remove_flag(s_bubble, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_bubble, 58, 66);
    lv_obj_set_style_radius(s_bubble, 14, 0);
    lv_obj_set_style_bg_color(s_bubble, lv_color_hex(0x636366), 0);
    lv_obj_set_style_bg_opa(s_bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_bubble, 18, 0);
    lv_obj_set_style_shadow_opa(s_bubble, LV_OPA_50, 0);
    lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_IGNORE_LAYOUT);
    s_bubble_lbl = lv_label_create(s_bubble);
    lv_obj_set_style_text_font(s_bubble_lbl, bui_font(BUI_LARGE_TITLE), 0);
    lv_obj_set_style_text_color(s_bubble_lbl, lv_color_white(), 0);
    lv_obj_center(s_bubble_lbl);
}

/* The nearest key to a point: the nearest row, then the nearest key in it. */
static slot_t *key_at(const lv_point_t *p)
{
    lv_area_t a;
    lv_obj_get_coords(s_kb, &a);
    int x = p->x - a.x1, y = p->y - a.y1;
    int r = y / ROW_PITCH;
    r = r < 0 ? 0 : r >= ROWS ? ROWS - 1 : r;
    slot_t *best = NULL;
    int bd = 1 << 30;
    for (int i = 0; i < s_count[r]; i++) {
        int d = LV_ABS(s_slots[r][i].cx - x);
        if (d < bd) {
            bd = d;
            best = &s_slots[r][i];
        }
    }
    /* Done ends the typing: only a touch on it counts, not one near it. */
    if (best && best->key->kind == K_DONE) {
        lv_area_t d;
        lv_obj_get_coords(best->obj, &d);
        if (!lv_area_is_point_on(&d, p, 0)) best = NULL;
    }
    return best;
}

static void show_bubble(slot_t *s)
{
    if (!s || s->key->kind != K_TEXT) {
        lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text(s_bubble_lbl, s->key->text);
    lv_obj_set_pos(s_bubble, s->cx - 29, s->cy - KEY_H / 2 - 66 + 8);
    lv_obj_remove_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_bubble);
}

static void backspace(void) { lv_textarea_delete_char(s_ta); }

static void on_repeat(lv_timer_t *t)
{
    (void)t;
    if (s_down && s_down->key->kind == K_BACK) {
        backspace();
        lv_timer_set_period(s_repeat, REPEAT_MS);
    } else {
        lv_timer_pause(s_repeat);
    }
}

static void set_mode_keep(int mode)
{
    build_mode(mode);
}

static void type(slot_t *s)
{
    const key_t *k = s->key;
    uint32_t now = lv_tick_get();
    switch (k->kind) {
    case K_TEXT:
        lv_textarea_add_text(s_ta, k->text);
        if (s_shift_once && !s_caps) {
            s_shift_once = false;
            set_mode_keep(M_LOWER);
        }
        break;
    case K_SPACE: {
        /* Two spaces quickly after a word: a full stop and a space. */
        const char *txt = lv_textarea_get_text(s_ta);
        size_t n = strlen(txt);
        if (!s_password && now - s_space_ms < 600 && n >= 2 && txt[n - 1] == ' ' && txt[n - 2] != ' ' &&
            txt[n - 2] != '.') {
            lv_textarea_delete_char(s_ta);
            lv_textarea_add_text(s_ta, ". ");
            s_space_ms = 0;
        } else {
            lv_textarea_add_char(s_ta, ' ');
            s_space_ms = now;
        }
        break;
    }
    case K_SHIFT:
        if (s_caps) {
            s_caps = s_shift_once = false;
            set_mode_keep(M_LOWER);
        } else if (s_shift_once && now - s_shift_ms < DOUBLE_TAP_MS) {
            s_caps = true;
            set_mode_keep(M_UPPER);
        } else {
            s_shift_once = !s_shift_once;
            set_mode_keep(s_shift_once ? M_UPPER : M_LOWER);
        }
        s_shift_ms = now;
        break;
    case K_DIGITS: set_mode_keep(M_DIGITS); break;
    case K_SYMBOLS: set_mode_keep(M_SYMBOLS); break;
    case K_LETTERS:
        s_shift_once = s_caps = false;
        set_mode_keep(M_LOWER);
        break;
    case K_DONE: lv_obj_send_event(s_kb, LV_EVENT_READY, NULL); break;
    case K_HALF:
        s_half ^= 1;
        build_mode(s_mode);
        break;
    default: break;
    }
}

static void on_touch(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if (code == LV_EVENT_PRESSED) {
        s_press_at = p;
        s_swiped = false;
    }
    if (code == LV_EVENT_PRESSING && !s_swiped) {
        int dx = p.x - s_press_at.x, dy = p.y - s_press_at.y;
        if (LV_ABS(dx) > 46 && LV_ABS(dx) > 2 * LV_ABS(dy)) {
            /* A swipe across the keys: the other half, typing nothing. */
            s_swiped = true;
            if (s_down) paint(s_down, false);
            s_down = NULL;
            lv_timer_pause(s_repeat);
            s_half = dx < 0 ? 1 : 0;
            build_mode(s_mode);
            return;
        }
    }
    if (s_swiped) {
        return;
    }
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        slot_t *s = key_at(&p);
        if (s == s_down) return;
        if (s_down) paint(s_down, false);
        s_down = s;
        if (!s) return;
        paint(s, true);
        show_bubble(s);
        if (s->key->kind == K_BACK && code == LV_EVENT_PRESSED) {
            /* Delete goes at once, and again and again while held. */
            backspace();
            lv_timer_set_period(s_repeat, REPEAT_DELAY_MS);
            lv_timer_reset(s_repeat);
            lv_timer_resume(s_repeat);
        }
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_swiped) return;
        slot_t *s = s_down;
        s_down = NULL;
        lv_timer_pause(s_repeat);
        lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
        if (!s) return;
        paint(s, false);
        if (code == LV_EVENT_RELEASED && s->key->kind != K_BACK) {
            type(s);   /* may rebuild the keys: s is stale after */
        }
    }
}

static void on_delete(lv_event_t *e)
{
    (void)e;
    if (s_repeat) lv_timer_delete(s_repeat);
    s_repeat = NULL;
    s_kb = NULL;
    s_done = NULL;
}

static void on_done(lv_event_t *e)
{
    (void)e;
    if (s_kb) lv_obj_send_event(s_kb, LV_EVENT_READY, NULL);
}

/* The face editor's Done: a filled pill in the accent, its label dark or
 * light to suit. */
static void style_done(void)
{
    uint32_t acc = bui_accent();
    int luma = ((acc >> 16 & 0xff) * 3 + (acc >> 8 & 0xff) * 6 + (acc & 0xff)) / 10;
    lv_obj_set_style_bg_color(s_done, lv_color_hex(acc), 0);
    lv_obj_t *l = lv_obj_get_child(s_done, 0);
    lv_obj_set_style_text_font(l, bui_font(BUI_HEADLINE), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(luma > 150 ? 0x000000 : 0xffffff), 0);
}

lv_obj_t *muse_qwerty_create(lv_obj_t *parent, lv_obj_t *ta)
{
    s_ta = ta;
    s_kb = lv_obj_create(parent);
    lv_obj_remove_style_all(s_kb);
    lv_obj_set_size(s_kb, W, ROWS * ROW_PITCH);
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_kb, on_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_kb, on_touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_kb, on_touch, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_kb, on_touch, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s_kb, on_delete, LV_EVENT_DELETE, NULL);
    s_repeat = lv_timer_create(on_repeat, REPEAT_DELAY_MS, NULL);
    lv_timer_pause(s_repeat);
    build_mode(M_LOWER);

    s_done = lv_button_create(parent);
    lv_obj_remove_style_all(s_done);
    lv_obj_set_size(s_done, 136, 44);
    lv_obj_align(s_done, LV_ALIGN_BOTTOM_MID, 0, -36);
    lv_obj_set_style_radius(s_done, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_done, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_done, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(s_done, 8);
    lv_obj_t *l = lv_label_create(s_done);
    lv_label_set_text(l, "Done");
    lv_obj_center(l);
    lv_obj_add_event_cb(s_done, on_done, LV_EVENT_CLICKED, NULL);
    style_done();
    return s_kb;
}

void muse_qwerty_set_done_text(const char *text)
{
    if (s_done && lv_obj_get_child_count(s_done)) lv_label_set_text(lv_obj_get_child(s_done, 0), text);
}

void muse_qwerty_reset(lv_obj_t *kb, bool password)
{
    (void)kb;
    s_password = password;
    s_shift_once = s_caps = false;
    s_space_ms = 0;
    s_half = 0;
    build_mode(M_LOWER);
}

void muse_qwerty_restyle(lv_obj_t *kb)
{
    (void)kb;
    build_mode(s_mode);
    if (s_done) style_done();
}

/*
 * A full keyboard for the round screen, as easy to hit as a watch's can be.
 *
 *      the   then   there          <- suggestions
 *   q w e r t y u i o p
 *    a s d f g h j k l
 *   ⇧  z x c v b n m  ⌫
 *       123   space   .
 *
 *           ( Done )
 *
 * The keys are small (a 466 px circle), so it reads what you meant rather
 * than what you hit, as a phone's does: every letter's touch point is kept,
 * and each word of the list (muse_words.c, 20,000 by frequency) is scored by
 * how near its letters' keys were to those points, and how common it is. The
 * best three show above the keys; space takes the best when what was typed
 * isn't a word (or is a far less likely one), a tap on any takes that one.
 *
 * The rows step in where the circle narrows. A key types when the finger
 * lifts, not when it lands, so a finger that lands a key off slides onto the
 * right one; a bubble over the finger shows which. A touch goes to the
 * nearest key in the nearest row, so there are no dead gaps. Done is apart,
 * a pill at the bottom where the face editor has its Done, so it's never hit
 * by a key that missed.
 * Shift is for one letter, twice quickly locks capitals; delete repeats while
 * held; two spaces make a full stop. 123 and #+= hold digits and symbols.
 *
 * Words can be swiped too, as on a phone: land on the first letter, glide
 * across the rest without lifting, lift on the last. A press that starts on a
 * letter and travels further than a sliding correction would (a key and a
 * half) becomes a swipe: the bubble and the lit key go, a short trail follows
 * the finger instead, and on lifting muse_swipe.c reads the path against the
 * word list. The likeliest word goes in with a space before it when it
 * needs one, so swipe after swipe makes a sentence; the next three wait
 * above the keys, and a tap on one swaps it in. Delete then takes the whole
 * swiped word, and a tapped letter starts a new word after a space. Not in a
 * password, nor on the digits or symbols.
 */
#include "muse_qwerty.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "muse_swipe.h"
#include "muse_words.h"

#include "buddy_ui.h"
#include "src/misc/lv_area_private.h"   /* lv_area_is_point_on */

#define W 436           /* the keyboard's width; 20 units across */
#define STRIP_H 34       /* the suggestions, above the keys */
#define ROW_PITCH 58
#define KEY_H 52
#define GAP 4
#define ROWS 4
#define MAX_KEYS 12
#define REPEAT_DELAY_MS 420
#define REPEAT_MS 80
#define DOUBLE_TAP_MS 350

enum { M_LOWER, M_UPPER, M_DIGITS, M_SYMBOLS, M_COUNT };

/* What a key does when it isn't plain text. */
enum { K_TEXT, K_SPACER, K_SHIFT, K_BACK, K_DIGITS, K_SYMBOLS, K_LETTERS, K_SPACE, K_DONE };

typedef struct {
    const char *text;   /* typed, and shown */
    uint8_t kind;
    uint8_t units;      /* width, in twentieths of the keyboard */
} key_t;

#define T(s) { s, K_TEXT, 2 }
#define SP(u) { NULL, K_SPACER, u }
#define END { NULL, 0, 0 }


static const key_t MAPS[M_COUNT][ROWS][MAX_KEYS] = {
    [M_LOWER] = {
        { T("q"), T("w"), T("e"), T("r"), T("t"), T("y"), T("u"), T("i"), T("o"), T("p"), END },
        { SP(1), T("a"), T("s"), T("d"), T("f"), T("g"), T("h"), T("j"), T("k"), T("l"), SP(1), END },
        { { NULL, K_SHIFT, 3 }, T("z"), T("x"), T("c"), T("v"), T("b"), T("n"), T("m"), { NULL, K_BACK, 3 }, END },
        { SP(3), { "123", K_DIGITS, 3 }, { "space", K_SPACE, 9 }, T("."), SP(3), END },
    },
    [M_UPPER] = {
        { T("Q"), T("W"), T("E"), T("R"), T("T"), T("Y"), T("U"), T("I"), T("O"), T("P"), END },
        { SP(1), T("A"), T("S"), T("D"), T("F"), T("G"), T("H"), T("J"), T("K"), T("L"), SP(1), END },
        { { NULL, K_SHIFT, 3 }, T("Z"), T("X"), T("C"), T("V"), T("B"), T("N"), T("M"), { NULL, K_BACK, 3 }, END },
        { SP(3), { "123", K_DIGITS, 3 }, { "space", K_SPACE, 9 }, T("."), SP(3), END },
    },
    [M_DIGITS] = {
        { T("1"), T("2"), T("3"), T("4"), T("5"), T("6"), T("7"), T("8"), T("9"), T("0"), END },
        { SP(1), T("-"), T("/"), T(":"), T(";"), T("("), T(")"), T("$"), T("&"), T("@"), SP(1), END },
        { { "#+=", K_SYMBOLS, 3 }, T("."), T(","), T("?"), T("!"), T("'"), T("\""), T("_"), { NULL, K_BACK, 3 }, END },
        { SP(3), { "ABC", K_LETTERS, 3 }, { "space", K_SPACE, 9 }, T("."), SP(3), END },
    },
    [M_SYMBOLS] = {
        { T("["), T("]"), T("{"), T("}"), T("#"), T("%"), T("^"), T("*"), T("+"), T("="), END },
        { SP(1), T("_"), T("\\"), T("|"), T("~"), T("<"), T(">"), T("`"), T("\xC2\xB0"), T("\xE2\x80\xA2"), SP(1), END },
        { { "123", K_DIGITS, 3 }, T("."), T(","), T("?"), T("!"), T("'"), T("\""), T("@"), { NULL, K_BACK, 3 }, END },
        { SP(3), { "ABC", K_LETTERS, 3 }, { "space", K_SPACE, 9 }, T("."), SP(3), END },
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
static int s_mode;
static lv_point_t s_release_at;     /* where the finger lifted: the letter's touch point */

/* The word being typed: its letters' touch points (keyboard coordinates). */
#define WORD_MAX 14
static int16_t s_tx[WORD_MAX], s_ty[WORD_MAX];
static int s_ntaps;
static bool s_word_cap;             /* it began with a capital */
static bool s_word_caps;            /* all of it in capitals (a word swiped under caps lock) */
static swipe_pt_t s_key[26];        /* each letter key's centre */
static lv_obj_t *s_strip, *s_sugg[3];
static char s_sugg_word[3][WORD_MAX + 1];
static bool s_shift_once, s_caps, s_password;
static uint32_t s_shift_ms, s_space_ms;
static slot_t *s_down;          /* under the finger now */
static lv_timer_t *s_repeat;

/* Swiping. The path is kept from the moment a letter is pressed, so a swipe
 * has its start; a long one is thinned to every other point when it fills. */
#define SWIPE_START (W / 10 * 3 / 2)   /* px from the landing: a key and a half, 64 */
#define SWIPE_PATH_N 128
#define PATH_STEP 3                    /* px the finger moves before a new point */
#define TRAIL_N 14                     /* the trail: the path's last few points */
static swipe_pt_t s_path[SWIPE_PATH_N];
static int s_npath;                 /* 0: this press can't become a swipe */
static bool s_swiping;              /* it has */
static int s_swiped;                /* the swiped word's length, while it's the last thing typed */
static char s_swipe_alt[3][WORD_MAX + 1];   /* its candidates, the one put in first */
static const int SWIPE_SLOT[3] = { 2, 0, 1 };   /* the strip's buttons, left to right: which candidate */
static lv_obj_t *s_trail;
static lv_point_precise_t s_trail_pts[TRAIL_N];
static swipe_pt_t s_trail_ring[TRAIL_N];
static int s_trail_n;

static void build_strip(void);
static void suggest(void);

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
        int cy = STRIP_H + r * ROW_PITCH + ROW_PITCH / 2;
        for (const key_t *k = MAPS[mode][r]; k->units; k++) {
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
                bool small = k->kind != K_TEXT;
                lv_obj_set_style_text_font(s->label, bui_font(small ? BUI_SUBHEADLINE : BUI_TITLE), 0);
                lv_obj_center(s->label);
                paint(s, false);
            }
            x += w;
        }
        s_count[r] = n;
    }
    build_strip();
    suggest();
    /* A swipe's trail: only its last few points, and the line placed at their
     * corner, so each move redraws a small patch of keys, not all of them. */
    s_trail = lv_line_create(s_kb);
    lv_obj_remove_flag(s_trail, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_trail, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_style_line_width(s_trail, 8, 0);
    lv_obj_set_style_line_rounded(s_trail, true, 0);
    lv_obj_set_style_line_color(s_trail, lv_color_hex(bui_accent()), 0);
    lv_obj_set_style_line_opa(s_trail, LV_OPA_60, 0);
    s_swiping = false;
    s_npath = 0;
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
    if (y < STRIP_H - 4) return NULL;   /* the suggestions' own */
    int r = (y - STRIP_H) / ROW_PITCH;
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

/* ---- what was meant: the word list against the touch points ---- */

static int16_t s_cost[WORD_MAX][26];   /* each tap's distance to each letter's key, squared, scaled */
static char s_best[WORD_MAX + 1];      /* the likeliest word the length of what's typed */
static int s_best_score, s_typed_score;   /* and the typed letters' own score (INT32_MIN: not a word) */

#define FREQ_W 6        /* a point of Zipf frequency x10 against the distance cost */
#define LONGER_COST 70  /* each letter a completion runs past what's typed */

static void letter_centres(void)
{
    float unit = (float)W / 20, x = 0;
    for (int r = 0; r < 3; r++) {
        x = 0;
        for (const key_t *k = MAPS[M_LOWER][r]; k->units; k++) {
            float w = k->units * unit;
            if (k->kind == K_TEXT && k->text && k->text[0] >= 'a' && k->text[0] <= 'z' && !k->text[1]) {
                s_key[k->text[0] - 'a'].x = x + w / 2;
                s_key[k->text[0] - 'a'].y = STRIP_H + r * ROW_PITCH + ROW_PITCH / 2;
            }
            x += w;
        }
    }
}

static void note_tap(int16_t x, int16_t y)
{
    if (s_ntaps >= WORD_MAX) return;
    const float kw = (float)W / 10;
    for (int c = 0; c < 26; c++) {
        float dx = (x - s_key[c].x) / kw, dy = (y - s_key[c].y) / ROW_PITCH;
        float d = (dx * dx + dy * dy) * 220;
        s_cost[s_ntaps][c] = (int16_t)(d > 30000 ? 30000 : d);
    }
    s_tx[s_ntaps] = x;
    s_ty[s_ntaps] = y;
    s_ntaps++;
}

/* The last s_ntaps characters of the field: the word as typed, lower case. */
static void typed_word(char *out)
{
    const char *t = lv_textarea_get_text(s_ta);
    size_t n = strlen(t), k = (size_t)s_ntaps <= n ? (size_t)s_ntaps : n;
    for (size_t i = 0; i < k; i++) out[i] = (char)tolower((unsigned char)t[n - k + i]);
    out[k] = '\0';
}

static void show_word(lv_obj_t *b, const char *w)
{
    lv_label_set_text(lv_obj_get_child(b, 0), w);
    lv_obj_set_flag(b, LV_OBJ_FLAG_HIDDEN, !w[0]);
}

/* Scores every word against the taps; the best three go above the keys.
 * After a swipe, its own candidates stay there instead: the one put in in
 * the middle, the others either side. */
static void suggest(void)
{
    if (s_swiped) {
        s_best[0] = '\0';
        s_best_score = s_typed_score = INT32_MIN;
        for (int i = 0; i < 3; i++) {
            snprintf(s_sugg_word[i], sizeof(s_sugg_word[i]), "%s", s_swipe_alt[SWIPE_SLOT[i]]);
            if (s_sugg[i]) show_word(s_sugg[i], s_sugg_word[i]);
        }
        return;
    }
    char top[3][WORD_MAX + 1] = { "", "", "" };
    int top_s[3] = { INT32_MIN, INT32_MIN, INT32_MIN };
    char typed[WORD_MAX + 1];
    typed_word(typed);
    s_best[0] = '\0';
    s_best_score = s_typed_score = INT32_MIN;
    int n = s_ntaps;
    if (n > 0 && !s_password) {
        for (int len = n; len <= MUSE_WORDS_MAXLEN && len <= n + (n >= 2 ? 4 : 0); len++) {
            const muse_words_t *set = &MUSE_WORDS[len];
            for (int i = 0; i < set->count; i++) {
                const char *w = set->words + (size_t)i * len;
                int sc = set->freq[i] * FREQ_W - (len - n) * LONGER_COST;
                for (int k = 0; k < n && sc > top_s[2]; k++) sc -= s_cost[k][w[k] - 'a'];
                if (len == n && !memcmp(w, typed, (size_t)n)) s_typed_score = sc;
                if (len == n && sc > s_best_score) {
                    s_best_score = sc;
                    memcpy(s_best, w, (size_t)len);
                    s_best[len] = '\0';
                }
                if (sc <= top_s[2]) continue;
                int at = sc > top_s[0] ? 0 : sc > top_s[1] ? 1 : 2;
                for (int j = 2; j > at; j--) {
                    top_s[j] = top_s[j - 1];
                    memcpy(top[j], top[j - 1], sizeof(top[j]));
                }
                top_s[at] = sc;
                memcpy(top[at], w, (size_t)len);
                top[at][len] = '\0';
            }
        }
    }
    /* Shown: the best in the middle, the next on the right, on the left what
     * was typed (quoted) when it isn't the best, else the third. */
    char left[WORD_MAX + 3];
    if (n > 0 && strcmp(typed, top[0])) snprintf(left, sizeof(left), "\"%s\"", typed);
    else snprintf(left, sizeof(left), "%s", top[2]);
    snprintf(s_sugg_word[0], sizeof(s_sugg_word[0]), "%s", n > 0 && strcmp(typed, top[0]) ? typed : top[2]);
    snprintf(s_sugg_word[1], sizeof(s_sugg_word[1]), "%s", top[0]);
    snprintf(s_sugg_word[2], sizeof(s_sugg_word[2]), "%s", top[1]);
    if (!s_sugg[0]) return;
    show_word(s_sugg[0], n > 0 ? left : "");
    show_word(s_sugg[1], n > 0 ? top[0] : "");
    show_word(s_sugg[2], n > 0 ? top[1] : "");
}

static void forget_word(void)
{
    s_ntaps = 0;
    suggest();
}

/* The word being typed becomes w (its first letter a capital if it began
 * with one), and a space. A swiped word is swapped for w instead, and stays
 * the swiped word, without a space: its candidates stay up, and the next
 * swipe brings its own space. */
static void put_word(const char *w, bool space)
{
    for (int i = s_swiped ? s_swiped : s_ntaps; i > 0; i--) lv_textarea_delete_char(s_ta);
    char b[WORD_MAX + 2];
    snprintf(b, sizeof(b), "%s", w);
    if (s_word_caps)
        for (char *c = b; *c; c++) *c = (char)toupper((unsigned char)*c);
    else if (s_word_cap)
        b[0] = (char)toupper((unsigned char)b[0]);
    size_t before = strlen(lv_textarea_get_text(s_ta));
    lv_textarea_add_text(s_ta, b);
    if (s_swiped) {
        s_swiped = (int)(strlen(lv_textarea_get_text(s_ta)) - before);   /* what went in, if the field was nearly full */
        suggest();
        return;
    }
    if (space) lv_textarea_add_char(s_ta, ' ');
    forget_word();
}

/* At a space: the typed letters give way to the likeliest word when they
 * aren't one, or are a much less likely one. */
static void autocorrect(void)
{
    if (s_password || s_ntaps < 2 || !s_best[0]) return;
    char typed[WORD_MAX + 1];
    typed_word(typed);
    if (!strcmp(typed, s_best)) return;
    bool better = s_typed_score == INT32_MIN || s_best_score - s_typed_score > 160;
    if (better) put_word(s_best, false);
}

static void on_sugg(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (!s_sugg_word[i][0]) return;
    if (s_swiped) {
        /* The chosen candidate goes in and to the middle; the one it
         * replaced moves beside it, to go back to. */
        int c = SWIPE_SLOT[i];
        char w[WORD_MAX + 1];
        memcpy(w, s_swipe_alt[c], sizeof(w));
        for (int j = c; j > 0; j--) memcpy(s_swipe_alt[j], s_swipe_alt[j - 1], sizeof(w));
        memcpy(s_swipe_alt[0], w, sizeof(w));
        put_word(w, false);
    } else if (s_ntaps) {
        put_word(s_sugg_word[i], true);
    }
}

static void build_strip(void)
{
    s_strip = lv_obj_create(s_kb);
    lv_obj_remove_style_all(s_strip);
    lv_obj_set_size(s_strip, W, STRIP_H - 4);
    lv_obj_set_pos(s_strip, 0, 0);
    lv_obj_remove_flag(s_strip, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = s_sugg[i] = lv_button_create(s_strip);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, W / 3 - 8, STRIP_H - 4);
        lv_obj_set_pos(b, i * W / 3 + 4, 0);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x2c2c2e), 0);
        lv_obj_set_style_bg_opa(b, i == 1 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(b, on_sugg, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_obj_set_style_text_font(l, bui_font(BUI_HEADLINE), 0);
        lv_obj_set_style_text_color(l, lv_color_white(), 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(l, W / 3 - 14);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    }
}

static void backspace(void)
{
    if (s_swiped) {
        /* A swiped word goes as it came, whole. */
        for (int i = s_swiped; i > 0; i--) lv_textarea_delete_char(s_ta);
        s_swiped = 0;
        suggest();
        return;
    }
    lv_textarea_delete_char(s_ta);
    if (s_ntaps > 0) {
        s_ntaps--;
        suggest();
    }
}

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
    case K_TEXT: {
        char c = k->text[0];
        bool letter = isalpha((unsigned char)c) && !k->text[1];
        if (s_swiped) {
            /* After a swiped word a letter starts the next one; a mark
             * follows it. */
            if (letter) lv_textarea_add_char(s_ta, ' ');
            s_swiped = 0;
        }
        if (letter) {
            if (!s_ntaps) {
                s_word_cap = isupper((unsigned char)c);
                s_word_caps = false;
            }
            note_tap((int16_t)s_release_at.x, (int16_t)s_release_at.y);
        } else {
            s_ntaps = 0;   /* a digit or a mark ends the word */
        }
        lv_textarea_add_text(s_ta, k->text);
        suggest();
        if (s_shift_once && !s_caps) {
            s_shift_once = false;
            set_mode_keep(M_LOWER);
        }
        break;
    }
    case K_SPACE: {
        s_swiped = 0;
        autocorrect();
        s_ntaps = 0;
        suggest();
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
    default: break;
    }
}

/* ---- swiping ---- */

/* Only a letter starts a swipe, and only where letters are what's typed. */
static bool can_swipe(const slot_t *s)
{
    return s && !s_password && (s_mode == M_LOWER || s_mode == M_UPPER) && s->key->kind == K_TEXT &&
           isalpha((unsigned char)s->key->text[0]) && !s->key->text[1];
}

/* The trail through its last points, the line moved to their corner. */
static void trail_show(void)
{
    float x0 = s_trail_ring[0].x, y0 = s_trail_ring[0].y;
    for (int i = 1; i < s_trail_n; i++) {
        if (s_trail_ring[i].x < x0) x0 = s_trail_ring[i].x;
        if (s_trail_ring[i].y < y0) y0 = s_trail_ring[i].y;
    }
    for (int i = 0; i < s_trail_n; i++) {
        s_trail_pts[i].x = (lv_value_precise_t)(int32_t)(s_trail_ring[i].x - x0);
        s_trail_pts[i].y = (lv_value_precise_t)(int32_t)(s_trail_ring[i].y - y0);
    }
    lv_obj_set_pos(s_trail, (int32_t)x0, (int32_t)y0);
    lv_line_set_points(s_trail, s_trail_pts, (uint32_t)s_trail_n);
    lv_obj_remove_flag(s_trail, LV_OBJ_FLAG_HIDDEN);
}

static void trail_add(swipe_pt_t p)
{
    if (s_trail_n == TRAIL_N) memmove(s_trail_ring, s_trail_ring + 1, sizeof(s_trail_ring[0]) * (TRAIL_N - 1));
    else s_trail_n++;
    s_trail_ring[s_trail_n - 1] = p;
}

/* Where the finger is now (keyboard coordinates). Returns true once the press
 * is a swipe, when the keys under the finger no longer matter. */
static bool swipe_track(swipe_pt_t p)
{
    if (!s_npath) return false;
    const swipe_pt_t *last = &s_path[s_npath - 1];
    float dx = p.x - last->x, dy = p.y - last->y;
    bool moved = dx * dx + dy * dy >= PATH_STEP * PATH_STEP;
    if (moved) {
        if (s_npath == SWIPE_PATH_N) {
            for (int i = 0; i < SWIPE_PATH_N / 2; i++) s_path[i] = s_path[2 * i];
            s_npath = SWIPE_PATH_N / 2;
        }
        s_path[s_npath++] = p;
    }
    if (!s_swiping) {
        float sx = p.x - s_path[0].x, sy = p.y - s_path[0].y;
        if (sx * sx + sy * sy < SWIPE_START * SWIPE_START) return false;
        /* Too far for a sliding correction: a swipe. */
        s_swiping = true;
        if (s_down) paint(s_down, false);
        s_down = NULL;
        lv_obj_add_flag(s_bubble, LV_OBJ_FLAG_HIDDEN);
        s_trail_n = 0;
        for (int i = s_npath > TRAIL_N ? s_npath - TRAIL_N : 0; i < s_npath; i++) trail_add(s_path[i]);
        trail_show();
    } else if (moved) {
        trail_add(p);
        trail_show();
    }
    return true;
}

/* The finger lifted: the likeliest word goes in, the next ones above the keys. */
static void swipe_done(void)
{
    char out[MUSE_SWIPE_TOP][MUSE_WORDS_MAXLEN + 1];
    int n = muse_swipe_decode(s_path, s_npath, s_key, (float)W / 10, out, NULL);
    if (!n) return;   /* no word goes that way: nothing typed */
    /* A word being tapped out ends here, as at a space. */
    s_swiped = 0;
    autocorrect();
    s_ntaps = 0;
    /* A space between it and what's before, unless the field or line is new,
     * or there's a space or an opening mark already. */
    const char *t = lv_textarea_get_text(s_ta);
    size_t len = strlen(t);
    if (len && !strchr(" \n([{/@#-", t[len - 1])) lv_textarea_add_char(s_ta, ' ');
    for (int i = 0; i < 3; i++) snprintf(s_swipe_alt[i], sizeof(s_swipe_alt[i]), "%s", i < n ? out[i] : "");
    s_word_cap = s_mode == M_UPPER;
    s_word_caps = s_caps;
    size_t before = strlen(lv_textarea_get_text(s_ta));
    put_word(out[0], false);   /* as a tapped word with nothing typed yet: deletes nothing */
    s_swiped = (int)(strlen(lv_textarea_get_text(s_ta)) - before);
    suggest();
    if (s_shift_once && !s_caps) {
        s_shift_once = false;
        set_mode_keep(M_LOWER);
    }
}

static void on_touch(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_area_t a;
    lv_obj_get_coords(s_kb, &a);
    swipe_pt_t at = { (float)(p.x - a.x1), (float)(p.y - a.y1) };
    if (code == LV_EVENT_PRESSED) {
        /* Every press on a letter might turn into a swipe: keep its path. */
        s_swiping = false;
        s_npath = 0;
        if (can_swipe(key_at(&p))) s_path[s_npath++] = at;
    }
    if (code == LV_EVENT_PRESSING && swipe_track(at)) return;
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
        if (s_swiping) {
            if (code == LV_EVENT_RELEASED) swipe_track(at);   /* where it lifted */
            s_swiping = false;
            lv_obj_add_flag(s_trail, LV_OBJ_FLAG_HIDDEN);
            if (code == LV_EVENT_RELEASED) swipe_done();   /* may rebuild the keys */
            s_npath = 0;
            return;
        }
        s_npath = 0;
        s_release_at = (lv_point_t){ p.x - a.x1, p.y - a.y1 };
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
    /* A page holding an old keyboard can be deleted (asynchronously) after
     * the next keyboard is made, as when a username's Done opens the
     * password: only the current keyboard's going clears the state. */
    if (lv_event_get_current_target(e) != s_kb) return;
    if (s_repeat) lv_timer_delete(s_repeat);
    s_repeat = NULL;
    s_kb = NULL;
    s_done = NULL;
    s_strip = NULL;
    s_trail = NULL;
    s_npath = 0;
    s_swiping = false;
    s_swiped = 0;
    memset(s_sugg, 0, sizeof(s_sugg));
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
    s_ntaps = 0;
    s_swiped = 0;
    letter_centres();
    /* An old keyboard still waiting to be deleted no longer owns the timer. */
    if (s_repeat) lv_timer_delete(s_repeat);
    s_repeat = NULL;
    s_down = NULL;
    s_npath = 0;
    s_swiping = false;
    s_kb = lv_obj_create(parent);
    lv_obj_remove_style_all(s_kb);
    lv_obj_set_size(s_kb, W, STRIP_H + ROWS * ROW_PITCH);
    /* A drag on the keys is a sliding correction or a swipe, never a scroll
     * of what the keyboard is on (Settings' pages, say). */
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN);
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
    s_ntaps = 0;
    s_swiped = 0;
    build_mode(M_LOWER);
}

void muse_qwerty_restyle(lv_obj_t *kb)
{
    (void)kb;
    build_mode(s_mode);
    if (s_done) style_done();
}

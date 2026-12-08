/*
 * Muse's replies on the face, and typing to Muse.
 *
 * When a turn ends, its whole reply stays up as a card (Muse speaks or
 * captions it as it comes; this is for reading it after), opening from the
 * middle of the screen, in big type, until Clear. Reply offers the two ways
 * to answer: hold the mic to talk, or the keyboard. A tap on the mic beside
 * the side button opens the same keyboard. A typed message goes through the
 * voice task like a voice note, so its reply plays and captions the same way.
 *
 *              MUSE
 *        the reply, in the
 *        middle, scrolling
 *        ( Reply )  ( Clear )   ->   (mic)  (keys)  (x)
 */
#include "muse_reply.h"

#include <string.h>

#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include "muse_chat.h"
#include "muse_input.h"
#include "muse_qwerty.h"
#include "muse_settings_ui.h"
#include "muse_state.h"
#include "muse_voice.h"

#define REPLY_MAX (6 * 1024)
#define TEXT_W 340
#define PILL_W 132
#define PILL_H 44

#define SCROLL_H 300   /* down to just above Reply and Clear */
#define ROUND 68

static lv_obj_t *s_title;
static lv_obj_t *s_dots;   /* still answering: three dots breathing where Reply and Clear will be */
static lv_obj_t *s_card, *s_scroll, *s_text, *s_sheet, *s_ta, *s_actions, *s_answer, *s_mic, *s_keys;
static bool s_talking;   /* the card's mic is held */
static bool s_rec_live;  /* ... and the voice task has started recording */
static uint32_t s_seen;
static char *s_buf;

static lv_obj_t *round_btn(lv_obj_t *parent, const lv_image_dsc_t *glyph, uint32_t bg, int x)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, ROUND, ROUND);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(b, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, x, -24);
    lv_obj_t *i = lv_image_create(b);
    lv_image_set_src(i, glyph);
    lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(i, lv_color_white(), 0);
    lv_obj_center(i);
    return b;
}

static lv_obj_t *pill(lv_obj_t *parent, const char *text, uint32_t bg, int x, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, PILL_W, PILL_H);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(b, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, x, -36);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(b, BUI_HEADLINE, 0xffffff, text));
    return b;
}

static void hide_card(void)
{
    if (s_card) lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
}

static void show_actions(bool answering)
{
    lv_obj_set_flag(s_actions, LV_OBJ_FLAG_HIDDEN, answering);
    lv_obj_set_flag(s_answer, LV_OBJ_FLAG_HIDDEN, !answering);
}

/* The reply in the biggest type it fits the card in without scrolling,
 * down to the subheadline; only past that does it scroll. Short replies sit
 * centred in the big type, longer ones read from the left. */
static void fit_text(void)
{
    static const bui_text_style_t SIZES[] = { BUI_TITLE, BUI_HEADLINE, BUI_BODY, BUI_SUBHEADLINE };
    int room = SCROLL_H - 24;   /* the scroll's bottom padding */
    for (size_t i = 0; i < sizeof(SIZES) / sizeof(SIZES[0]); i++) {
        lv_obj_set_style_text_font(s_text, bui_font(SIZES[i]), 0);
        lv_obj_set_style_text_align(s_text, i == 0 ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_update_layout(s_scroll);
        if (lv_obj_get_height(s_text) <= room) return;
    }
}

static void dot_opa(void *obj, int32_t v) { lv_obj_set_style_bg_opa(obj, (lv_opa_t)v, 0); }

static void show_dots(bool on)
{
    if (s_dots) lv_obj_set_flag(s_dots, LV_OBJ_FLAG_HIDDEN, !on);
}

/* The reply in the middle of its space while it's short, from the top once it scrolls. */
static void place_text(void)
{
    fit_text();
    lv_obj_update_layout(s_scroll);
    int h = lv_obj_get_height(s_text);
    lv_obj_set_y(s_text, h < SCROLL_H ? (SCROLL_H - h) / 2 - 12 : 0);
    lv_obj_scroll_to_y(s_scroll, 0, LV_ANIM_OFF);
}

static void grow(void *obj, int32_t v)
{
    lv_obj_set_style_transform_scale(obj, v, 0);
    lv_obj_set_style_opa(obj, (lv_opa_t)LV_CLAMP(0, (v - 160) * 255 / 96, 255), 0);
}

/* Opening from the middle: the text grows into place as it fades in. */
static void open_card(void)
{
    show_actions(false);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_card);
    lv_obj_set_style_transform_pivot_x(s_scroll, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(s_scroll, lv_pct(50), 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_scroll);
    lv_anim_set_exec_cb(&a, grow);
    lv_anim_set_values(&a, 160, 256);
    lv_anim_set_duration(&a, 320);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

#define REC_RED 0xff453a
static int64_t s_rec_start_us;   /* when the card's mic started recording */
static int s_rec_shown = -1;     /* seconds shown */

static void stop_talking(void)
{
    s_talking = false;
    s_rec_live = false;
    muse_input_talk_now(false);
    lv_obj_set_style_bg_color(s_mic, lv_color_hex(bui_accent()), 0);
    lv_obj_set_style_text_color(s_text, lv_color_white(), 0);
    lv_obj_remove_state(s_keys, LV_STATE_DISABLED);
    hide_card();   /* the face shows Muse thinking; its reply comes back here */
}

/* Tap to start recording, tap again to send; or hold, and let go to send. */
static void on_mic(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) {
        if (s_talking) {
            stop_talking();
            return;
        }
        s_talking = true;
        s_rec_live = false;
        s_rec_start_us = esp_timer_get_time();
        s_rec_shown = -1;
        lv_obj_add_state(s_keys, LV_STATE_DISABLED);   /* the keyboard waits till the note is sent */
        lv_obj_set_style_bg_color(s_mic, lv_color_hex(REC_RED), 0);
        lv_obj_set_style_text_align(s_text, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(s_text, lv_color_hex(REC_RED), 0);
        lv_obj_set_style_text_font(s_text, bui_font(BUI_TITLE), 0);
        muse_input_talk_now(true);
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        /* Held a while: push to talk, so letting go sends. */
        if (s_talking && esp_timer_get_time() - s_rec_start_us > 800000) stop_talking();
    }
}

static void on_keys(lv_event_t *e)
{
    (void)e;
    if (s_talking) return;   /* recording: the mic still had the card, and the note kept going */
    hide_card();
    muse_reply_compose();
}

static void on_clear(lv_event_t *e)
{
    (void)e;
    hide_card();
}

static void on_reply(lv_event_t *e)
{
    (void)e;
    show_actions(true);
}

/* Answering, a tap off the buttons goes back to Reply and Clear: there was
 * no way out of the mic and the keys but to talk or type. */
static void on_card_tap(lv_event_t *e)
{
    (void)e;
    lv_indev_t *in = lv_indev_active();
    if (in && (lv_indev_get_gesture_dir(in) != LV_DIR_NONE || lv_indev_get_press_moved(in))) return;   /* a swipe */
    if (!s_talking && !lv_obj_has_flag(s_answer, LV_OBJ_FLAG_HIDDEN)) show_actions(false);
}

void muse_reply_build(lv_obj_t *face)
{
    s_card = lv_obj_create(face);
    lv_obj_remove_style_all(s_card);
    lv_obj_set_size(s_card, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_card, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(s_card, on_card_tap, LV_EVENT_CLICKED, NULL);

    s_title = bui_text(s_card, BUI_FOOTNOTE, bui_accent(), "MUSE");
    lv_obj_set_style_text_letter_space(s_title, 2, 0);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 40);

    s_scroll = lv_obj_create(s_card);
    lv_obj_remove_style_all(s_scroll);
    lv_obj_set_size(s_scroll, TEXT_W, SCROLL_H);
    lv_obj_align(s_scroll, LV_ALIGN_TOP_MID, 0, 70);
    lv_obj_set_scroll_dir(s_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_scroll, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_style_pad_bottom(s_scroll, 24, 0);
    lv_obj_add_event_cb(s_scroll, on_card_tap, LV_EVENT_CLICKED, NULL);
    s_text = bui_text(s_scroll, BUI_TITLE, 0xffffff, "");
    lv_obj_set_width(s_text, TEXT_W);
    lv_label_set_long_mode(s_text, LV_LABEL_LONG_MODE_WRAP);

    s_actions = lv_obj_create(s_card);
    lv_obj_remove_style_all(s_actions);
    lv_obj_set_size(s_actions, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_actions, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    pill(s_actions, "Reply", bui_accent(), -(PILL_W / 2 + 8), on_reply);
    pill(s_actions, "Clear", 0x2c2c2e, PILL_W / 2 + 8, on_clear);

    s_dots = lv_obj_create(s_card);
    lv_obj_remove_style_all(s_dots);
    lv_obj_set_size(s_dots, 3 * 12 + 2 * 10, 12);
    lv_obj_align(s_dots, LV_ALIGN_BOTTOM_MID, 0, -52);
    lv_obj_remove_flag(s_dots, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_dots, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *d = lv_obj_create(s_dots);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 12, 12);
        lv_obj_set_pos(d, i * 22, 0);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(bui_accent()), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_30, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, d);
        lv_anim_set_exec_cb(&a, dot_opa);
        lv_anim_set_values(&a, LV_OPA_20, LV_OPA_COVER);
        lv_anim_set_duration(&a, 450);
        lv_anim_set_playback_duration(&a, 450);
        lv_anim_set_delay(&a, i * 180);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }

    /* Answering: hold the mic to talk, or type. */
    s_answer = lv_obj_create(s_card);
    lv_obj_remove_style_all(s_answer);
    lv_obj_set_size(s_answer, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_answer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_answer, LV_OBJ_FLAG_HIDDEN);
    s_mic = round_btn(s_answer, &bui_glyph_mic_line, bui_accent(), -(ROUND / 2 + 10));
    lv_obj_add_event_cb(s_mic, on_mic, LV_EVENT_ALL, NULL);
    s_keys = round_btn(s_answer, &bui_glyph_keyboard, 0x2c2c2e, ROUND / 2 + 10);
    lv_obj_set_style_opa(s_keys, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_add_event_cb(s_keys, on_keys, LV_EVENT_CLICKED, NULL);
    s_seen = muse_hatch_last_reply(NULL, 0);
}

void muse_reply_tick(void)
{
    if (!s_card) return;
    muse_mode_t mode = muse_state_mode(NULL);
    /* The note ended without a tap (the voice task's own limit, or an error):
     * stop counting, and let the turn show as any other. */
    if (s_talking && mode == MUSE_MODE_LISTENING) s_rec_live = true;
    else if (s_talking && s_rec_live) stop_talking();
    if (s_talking) {
        int secs = (int)((esp_timer_get_time() - s_rec_start_us) / 1000000);
        if (secs != s_rec_shown) {
            s_rec_shown = secs;
            char b[64];
            snprintf(b, sizeof(b), LV_SYMBOL_STOP "  Recording %d:%02d\nTap the mic to send", secs / 60, secs % 60);
            lv_label_set_text(s_text, b);
            place_text();
        }
        if (secs >= 60) stop_talking();   /* a voice note's limit */
        return;
    }
    bool shown = !lv_obj_has_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    /* One view for a reply: the card opens the moment Muse starts speaking,
     * showing the words as they're spoken (on the board the text streams in
     * while it speaks), then the whole reply once it's done, with Reply and
     * Clear. Only a new turn takes it down. */
    static bool live;            /* showing the spoken caption, not yet the whole reply */
    static uint32_t cap_ver;
    if (shown && (mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING)) {
        hide_card();   /* a new turn: the face shows it */
        live = false;
        return;
    }
    bool speaking = mode == MUSE_MODE_SPEAKING;
    if (speaking && !shown) {
        open_card();
        lv_obj_add_flag(s_actions, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_answer, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_text, "");
        lv_obj_set_style_text_font(s_text, bui_font(BUI_TITLE), 0);
        lv_obj_set_style_text_align(s_text, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(s_text, lv_color_white(), 0);
        live = true;
        cap_ver = 0;
        shown = true;
    }
    show_dots(shown && speaking);   /* still coming: dots; done: Reply and Clear */
    if (shown) {
        const char *t = "MUSE";   /* the dots say it's still coming; there may be no speech */
        if (strcmp(lv_label_get_text(s_title), t)) lv_label_set_text(s_title, t);
        bool acts = lv_obj_has_flag(s_actions, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(s_answer, LV_OBJ_FLAG_HIDDEN);
        if (!speaking && acts) show_actions(false);
    }
    if (live && speaking) {
        char cap[MUSE_CAPTION_MAX];
        if (muse_state_caption(cap, sizeof(cap), &cap_ver) && cap[0]) {
            lv_label_set_text(s_text, cap);
            place_text();
        }
    }
    uint32_t v = muse_hatch_last_reply(NULL, 0);
    if (v == s_seen || (mode != MUSE_MODE_IDLE && !speaking)) return;
    s_seen = v;
    if (!s_buf) s_buf = heap_caps_malloc(REPLY_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) return;
    muse_hatch_last_reply(s_buf, REPLY_MAX);
    if (!s_buf[0]) return;
    live = false;
    lv_label_set_text(s_text, s_buf);   /* place_text() fits its size */
    lv_obj_set_style_text_color(s_text, lv_color_white(), 0);
    place_text();
    if (!shown) open_card();   /* a typed turn's reply, or one that came while away */
    if (speaking) lv_obj_add_flag(s_actions, LV_OBJ_FLAG_HIDDEN);   /* Reply and Clear once it's done */
}

/* ---- the keyboard ---- */

static void close_sheet(void)
{
    if (!s_sheet) return;
    lv_obj_t *sheet = s_sheet;
    s_sheet = s_ta = NULL;
    lv_obj_delete_async(sheet);   /* from the keyboard's own event */
}

static void on_send(lv_event_t *e)
{
    (void)e;
    const char *text = s_ta ? lv_textarea_get_text(s_ta) : "";
    while (*text == ' ') text++;
    if (*text) muse_voice_send_text(text);
    close_sheet();
}

static void on_cancel(lv_event_t *e)
{
    (void)e;
    close_sheet();
}

void muse_reply_compose(void)
{
    if (s_sheet) return;
    muse_settings_ui_drop_text();   /* the keyboard is one at a time */
    /* Over everything on the screen (not the top layer, which screenshots
     * leave out); a child of the screen, so drags on it don't move pages. */
    s_sheet = lv_obj_create(lv_screen_active());
    ESP_LOGI("muse_reply", "keyboard open");
    lv_obj_remove_style_all(s_sheet);
    lv_obj_set_size(s_sheet, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_COVER, 0);

    lv_obj_t *x = lv_button_create(s_sheet);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 44, 44);
    lv_obj_set_ext_click_area(x, 8);
    lv_obj_align(x, LV_ALIGN_TOP_MID, 0, 22);
    lv_obj_add_event_cb(x, on_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = lv_label_create(x);
    lv_label_set_text(xl, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(xl, lv_color_hex(0x8e8e93), 0);
    lv_obj_center(xl);

    s_ta = lv_textarea_create(s_sheet);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_max_length(s_ta, 500);
    lv_textarea_set_placeholder_text(s_ta, "Message Muse");
    lv_obj_set_size(s_ta, TEXT_W, 48);
    lv_obj_align(s_ta, LV_ALIGN_TOP_MID, 0, 56);
    lv_obj_set_style_text_font(s_ta, bui_font(BUI_BODY), 0);
    lv_obj_set_style_text_color(s_ta, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_ta, lv_color_hex(0x8e8e93), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(s_ta, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ta, 0, 0);
    lv_obj_set_style_radius(s_ta, 24, 0);
    lv_obj_set_style_pad_hor(s_ta, 18, 0);
    /* Padding to the font's own line, so the line has exactly its room: a
     * taller line scrolled up and down as the cursor moved (the field jumped). */
    lv_obj_set_style_pad_ver(s_ta, (48 - lv_font_get_line_height(bui_font(BUI_BODY))) / 2, 0);
    lv_obj_set_style_text_font(s_ta, bui_font(BUI_BODY), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_scroll_dir(s_ta, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_ta, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_state(s_ta, LV_STATE_FOCUSED);

    lv_obj_t *kb = muse_qwerty_create(s_sheet, s_ta);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 108);   /* suggestions, then the keys, clear of Send */
    lv_obj_add_event_cb(kb, on_send, LV_EVENT_READY, NULL);
    muse_qwerty_reset(kb, false);
    muse_qwerty_set_done_text("Send");
}

bool muse_reply_showing(void)
{
    return s_sheet || (s_card && !lv_obj_has_flag(s_card, LV_OBJ_FLAG_HIDDEN));
}

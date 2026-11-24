/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * "How to use" (muse_guide.h). One overlay on lv_layer_top: a tileview of
 * pages, and over it the chrome that stays put (Skip, the page dots, Back and
 * Next). Built when opened, deleted when closed, so it costs nothing between.
 *
 * Everything said here is what the firmware does (2026-11): the swipes are
 * muse_ui.c's tiles and muse_care.c's, PWR is muse_input.c's aux_button,
 * BOOT its talk_button (held 2 s), the case's buttons are read live from
 * muse_buttons.c's map, voice memos go to the card (muse_apps.c), location
 * is muse_locate.c (BeaconDB) and muse_weather.c (Open-Meteo), spoken
 * replies muse_tts.c (Fish Audio, only with a key).
 *
 * The 466 px screen is round: text stays inside a 330 px column, and nothing
 * sits where the circle narrows (above y 12 or below y 412, and those only
 * in the middle).
 */

#include "muse_guide.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "buddy_ui.h"
#include "esp_log.h"
#include "lvgl.h"
#include "muse_board.h"
#include "muse_buttons.h"
#include "muse_state.h"

static const char *TAG = "muse_guide";

#define MAX_PAGES 20
#define COL_W 330          /* the text column, centred */
#define DOTS_Y 344
#define NAV_Y 362
#define NAV_H 50
#define NAV_W 118
#define AWAKE_MS 4000      /* keep the screen on while someone reads */
#define AWAKE_FOR_MS 120000   /* ... for this long after the last touch */

static lv_obj_t *s_root, *s_tv, *s_skip, *s_back, *s_next, *s_next_lbl, *s_dots_row;
static lv_obj_t *s_dots[MAX_PAGES];
static int s_pages, s_page;
static lv_timer_t *s_awake;
static uint32_t s_touched;
static volatile bool s_open;

/* ---------- small pieces ---------- */

static void no_input(lv_obj_t *o)
{
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    no_input(o);
    return o;
}

/* Wrapped, centred text. */
static lv_obj_t *para(lv_obj_t *parent, bui_text_style_t style, uint32_t color, const char *text, int w)
{
    lv_obj_t *l = bui_text(parent, style, color, text);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

/* A page's text: a column from y down, children stacked. */
static lv_obj_t *column(lv_obj_t *page, int y, int gap)
{
    lv_obj_t *c = box(page);
    lv_obj_set_size(c, COL_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(c, gap, 0);
    lv_obj_align(c, LV_ALIGN_TOP_MID, 0, y);
    return c;
}

/* An action's look: a glyph or a symbol on its coloured plate. */
static lv_obj_t *mini_plate(lv_obj_t *parent, const lv_image_dsc_t *glyph, const char *symbol, uint32_t color, int d)
{
    lv_obj_t *p;
    if (glyph) {
        p = bui_glyph_plate(parent, glyph, color, d);
        /* The plate scales for 48 px glyphs; the 28 px line ones came out tiny. */
        lv_obj_t *img = lv_obj_get_child(p, 0);
        if (img && glyph->header.w) lv_image_set_scale(img, (uint32_t)(256 * d * 62 / 100 / glyph->header.w));
    } else {
        p = bui_icon_plate(parent, symbol, color, d);
        lv_obj_t *l = lv_obj_get_child(p, 0);
        if (l) lv_obj_set_style_text_font(l, d >= 44 ? &lv_font_montserrat_28 : &lv_font_montserrat_16, 0);
    }
    no_input(p);
    return p;
}

/* A row: an icon, a short grey key, and what it does. */
static void row(lv_obj_t *col, const lv_image_dsc_t *glyph, const char *symbol, uint32_t color, const char *key,
                int key_w, const char *value)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_t *r = box(col);
    lv_obj_set_size(r, COL_W, 34);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 12, 0);
    mini_plate(r, glyph, symbol, color, 32);
    lv_obj_t *k = bui_text(r, BUI_SUBHEADLINE, t->secondary_label, key);
    lv_obj_set_width(k, key_w);
    lv_obj_t *v = bui_text(r, BUI_BODY, t->label, value);
    lv_obj_set_flex_grow(v, 1);
    lv_obj_set_height(v, lv_font_get_line_height(bui_font(BUI_BODY)));   /* one line, cut short if it must be */
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
}

/* ---------- the case, drawn small ---------- */

/* Front view of the case (simulator/ws175/src/sim_case_geom.h, from the CAD),
 * in mm, centred on the screen, +y up: the outline every 10 degrees or so. */
static const float OUTLINE[][2] = {
    { 0.0f, 35.8f },   { 6.9f, 34.9f },   { 13.3f, 32.4f },  { 18.9f, 28.5f },  { 23.5f, 23.8f },  { 27.2f, 18.6f },
    { 30.0f, 13.1f },  { 32.0f, 7.4f },   { 33.2f, 1.6f },   { 33.5f, -4.2f },  { 33.0f, -10.1f }, { 32.0f, -15.9f },
    { 30.3f, -21.8f }, { 27.8f, -27.5f }, { 24.0f, -32.9f }, { 19.0f, -37.2f }, { 13.1f, -40.2f }, { 6.6f, -41.8f },
    { 0.0f, -42.3f },  { -6.6f, -41.8f }, { -13.1f, -40.2f }, { -19.0f, -37.2f }, { -24.0f, -32.9f }, { -27.8f, -27.5f },
    { -30.3f, -21.8f }, { -32.0f, -15.9f }, { -33.0f, -10.1f }, { -33.5f, -4.2f }, { -33.2f, 1.6f }, { -32.0f, 7.4f },
    { -30.0f, 13.1f }, { -27.2f, 18.6f }, { -23.5f, 23.8f }, { -18.9f, 28.5f }, { -13.3f, 32.4f }, { -6.9f, 34.9f },
};
#define OUTLINE_N (int)(sizeof(OUTLINE) / sizeof(OUTLINE[0]))
static const float BUTTONS_MM[3][2] = { { -12.5f, -29.76f }, { 0.0f, -32.28f }, { 12.5f, -29.76f } };
#define PWR_ANG 33.65f
#define PWR_R 32.91f
#define BOOT_ANG -33.9f
#define BOOT_R 36.99f
#define USB_R 33.33f
#define WINDOW_D 49.26f

#define K 1.3f                       /* px per mm */
#define CASE_W 220                   /* room beside it for the PWR, BOOT and USB-C tags */
#define CASE_H 106
#define CASE_CX (CASE_W / 2)
#define CASE_CY 49                   /* 35.8 mm above the screen's centre, and a little */

enum { HL_A = 1, HL_B = 2, HL_C = 4, HL_PWR = 8, HL_BOOT = 16, HL_USB = 32, HL_SCREEN = 64 };

static lv_point_precise_t s_outline_px[OUTLINE_N + 1];   /* shared by every drawing: lv_line keeps the pointer */

static int px_x(float mm) { return CASE_CX + (int)lroundf(mm * K); }
static int px_y(float mm) { return CASE_CY - (int)lroundf(mm * K); }

static lv_obj_t *dot(lv_obj_t *parent, int cx, int cy, int d, uint32_t fill, bool ring)
{
    lv_obj_t *o = box(parent);
    lv_obj_set_size(o, d, d);
    lv_obj_set_pos(o, cx - d / 2, cy - d / 2);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(fill), 0);
    if (ring) {
        lv_obj_set_style_outline_width(o, 3, 0);
        lv_obj_set_style_outline_pad(o, 2, 0);
        lv_obj_set_style_outline_color(o, lv_color_hex(fill), 0);
        lv_obj_set_style_outline_opa(o, LV_OPA_50, 0);
    }
    return o;
}

static lv_obj_t *tag(lv_obj_t *c, const char *text)
{
    lv_obj_t *l = bui_text(c, BUI_FOOTNOTE, bui_accent(), text);
    lv_obj_update_layout(l);
    return l;
}

static lv_obj_t *case_drawing(lv_obj_t *page, int y, unsigned hl)
{
    const bui_theme_t *t = bui_theme();
    uint32_t accent = bui_accent(), line = t->secondary_label, idle = t->fill;
    if (s_outline_px[0].x == 0) {
        for (int i = 0; i <= OUTLINE_N; i++) {
            const float *p = OUTLINE[i % OUTLINE_N];
            s_outline_px[i].x = px_x(p[0]);
            s_outline_px[i].y = px_y(p[1]);
        }
    }
    lv_obj_t *c = box(page);
    lv_obj_set_size(c, CASE_W, CASE_H);
    lv_obj_align(c, LV_ALIGN_TOP_MID, 0, y);

    lv_obj_t *ln = lv_line_create(c);
    lv_line_set_points(ln, s_outline_px, OUTLINE_N + 1);
    lv_obj_set_style_line_width(ln, 2, 0);
    lv_obj_set_style_line_color(ln, lv_color_hex(line), 0);
    lv_obj_set_style_line_rounded(ln, true, 0);
    no_input(ln);

    /* The screen's window. */
    lv_obj_t *w = dot(c, CASE_CX, px_y(0), (int)(WINDOW_D * K), 0x000000, false);
    lv_obj_set_style_border_width(w, 2, 0);
    lv_obj_set_style_border_color(w, lv_color_hex(hl & HL_SCREEN ? accent : line), 0);
    if (hl & HL_SCREEN) {
        lv_obj_set_style_bg_color(w, lv_color_hex(accent), 0);
        lv_obj_set_style_bg_opa(w, LV_OPA_30, 0);
    }

    /* A, B, C: one, two and three dents. */
    for (int i = 0; i < 3; i++) {
        bool on = hl & (HL_A << i);
        dot(c, px_x(BUTTONS_MM[i][0]), px_y(BUTTONS_MM[i][1]), 11, on ? accent : idle, on);
    }
    /* PWR and BOOT stand out of the right side; USB-C opens on the left. */
    for (int i = 0; i < 2; i++) {
        bool pwr = i == 0, on = hl & (pwr ? HL_PWR : HL_BOOT);
        float a = (pwr ? PWR_ANG : BOOT_ANG) * (float)M_PI / 180.0f, r = (pwr ? PWR_R : BOOT_R) + 1.8f;
        int x = px_x(r * cosf(a)), yy = px_y(r * sinf(a));
        dot(c, x, yy, 9, on ? accent : idle, on);
        if (on) {
            lv_obj_t *l = tag(c, pwr ? "PWR" : "BOOT");
            lv_obj_set_pos(l, x + 12, yy - lv_obj_get_height(l) / 2);
        }
    }
    {
        bool on = hl & HL_USB;
        lv_obj_t *u = box(c);
        lv_obj_set_size(u, 5, 12);
        lv_obj_set_pos(u, px_x(-USB_R) - 4, px_y(0) - 6);
        lv_obj_set_style_radius(u, 2, 0);
        lv_obj_set_style_bg_opa(u, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(u, lv_color_hex(on ? accent : idle), 0);
        if (on) {
            lv_obj_t *l = tag(c, "USB-C");
            lv_obj_set_pos(l, px_x(-USB_R) - 12 - lv_obj_get_width(l), px_y(0) - lv_obj_get_height(l) / 2);
        }
    }
    return c;
}

/* A page's picture when it isn't the case: one big plate. */
static void plate_art(lv_obj_t *page, const lv_image_dsc_t *glyph, const char *symbol, uint32_t color)
{
    lv_obj_t *p = mini_plate(page, glyph, symbol, color, 76);
    lv_obj_align(p, LV_ALIGN_TOP_MID, 0, 54);
}

/* ---------- pages ---------- */

static lv_obj_t *new_page(void)
{
    lv_obj_t *p = lv_tileview_add_tile(s_tv, s_pages, 0, LV_DIR_HOR);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    s_pages++;
    return p;
}

static void title_at(lv_obj_t *page, const char *text, int y)
{
    lv_obj_t *l = para(page, BUI_TITLE, bui_theme()->label, text, COL_W);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
}

/* The usual page: a picture at the top (added after), a title, at most three
 * lines, a two-line footnote. */
static lv_obj_t *simple_page(const char *title, const char *body, const char *note)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_t *p = new_page();
    title_at(p, title, 146);
    lv_obj_t *c = column(p, 188, 8);
    if (body) para(c, BUI_BODY, t->label, body, COL_W);
    if (note) para(c, BUI_SUBHEADLINE, t->secondary_label, note, COL_W - 10);
    return p;
}

static const char *const BTN_DENTS[3] = { "One dent, on the left", "Two dents, in the middle", "Three dents, on the right" };
static const char *const GESTURE[MUSE_GESTURE_COUNT] = { "Press", "Double press", "Triple press", "Hold" };

static int talk_action_id(void)
{
    for (int a = 1; a < muse_buttons_action_count(); a++) {
        if (!strcmp(muse_buttons_action(a)->name, "Talk")) return a;
    }
    return -1;
}

static void button_page(int b)
{
    const bui_theme_t *t = bui_theme();
    char title[16];
    snprintf(title, sizeof(title), "Button %c", 'A' + b);
    lv_obj_t *p = new_page();
    case_drawing(p, 36, HL_A << b);
    title_at(p, title, 140);
    lv_obj_t *sub = para(p, BUI_SUBHEADLINE, t->secondary_label, BTN_DENTS[b], COL_W);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 174);
    lv_obj_t *c = column(p, 198, 2);
    int shown = 0;
    for (int g = 0; g < MUSE_GESTURE_COUNT; g++) {
        int id = muse_buttons_get(MUSE_BTN_EVERYDAY, b, g);
        if (id <= 0) continue;
        const muse_btn_action_t *a = muse_buttons_action(id);
        row(c, a->glyph, a->symbol, a->color, GESTURE[g], 124, a->name);
        shown++;
    }
    if (!shown) para(c, BUI_BODY, t->secondary_label, "Not set up yet. Change it in Settings > Buttons.", COL_W);
}

static bool care_differs(void)
{
    for (int b = 0; b < MUSE_BTN_COUNT; b++) {
        for (int g = 0; g < MUSE_GESTURE_COUNT; g++) {
            if (muse_buttons_get(MUSE_BTN_CARE, b, g) != muse_buttons_get(MUSE_BTN_EVERYDAY, b, g)) return true;
        }
    }
    return false;
}

static const char *const TINY_GESTURE[MUSE_GESTURE_COUNT] = { "Press", "Double", "Triple", "Hold" };

/* While Care is open the buttons have their own map: three columns, A B C. */
static void care_buttons_page(void)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_t *p = new_page();
    title_at(p, "Buttons in Care", 56);
    lv_obj_t *sub = para(p, BUI_SUBHEADLINE, t->secondary_label, "While Care is open, they do this:", COL_W);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 94);
    lv_obj_t *cols = box(p);
    lv_obj_set_size(cols, COL_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cols, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cols, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_align(cols, LV_ALIGN_TOP_MID, 0, 126);
    for (int b = 0; b < MUSE_BTN_COUNT; b++) {
        lv_obj_t *c = box(cols);
        lv_obj_set_size(c, 104, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(c, 1, 0);
        char letter[2] = { (char)('A' + b), 0 };
        lv_obj_t *badge = bui_icon_plate(c, NULL, bui_accent(), 34);
        lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_margin_bottom(badge, 6, 0);
        lv_obj_t *bl = bui_text(badge, BUI_HEADLINE, t->background, letter);
        lv_obj_center(bl);
        for (int g = 0; g < MUSE_GESTURE_COUNT; g++) {
            int id = muse_buttons_get(MUSE_BTN_CARE, b, g);
            if (id <= 0) continue;
            bui_text(c, BUI_CAPTION, t->secondary_label, TINY_GESTURE[g]);
            lv_obj_t *v = para(c, BUI_SUBHEADLINE, t->label, muse_buttons_action(id)->name, 104);
            lv_obj_set_style_margin_bottom(v, 5, 0);
        }
    }
}

static void build_pages(void)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_t *p;

    /* 1. What it is. */
    p = simple_page("Meet Muse",
                    "A little AI buddy you can talk to, with a pet to look after and a few handy apps.",
                    "Swipe, or tap Start, to learn the basics.");
    case_drawing(p, 36, HL_SCREEN);

    /* 2. The screen. */
    p = new_page();
    title_at(p, "Getting around", 64);
    {
        lv_obj_t *c = column(p, 110, 4);
        row(c, NULL, LV_SYMBOL_UP, t->blue, "Swipe up", 104, "Apps, Settings");
        row(c, NULL, LV_SYMBOL_RIGHT, t->blue, "Swipe right", 104, "Quick controls");
        row(c, &bui_glyph_heart, NULL, 0xff2d55, "Swipe left", 104, "Care for pet");
        row(c, &bui_glyph_aod, NULL, 0x5e5ce6, "Hold face", 104, "Change its look");
        lv_obj_t *n = para(c, BUI_SUBHEADLINE, t->secondary_label, "Swipe right to go back.", COL_W);
        lv_obj_set_style_margin_top(n, 8, 0);
    }

    /* 3. The side buttons. */
    p = new_page();
    case_drawing(p, 36, HL_PWR | HL_BOOT);
    title_at(p, "Side buttons", 146);
    {
        lv_obj_t *c = column(p, 192, 4);
        row(c, &bui_glyph_power, NULL, 0x8e8e93, "PWR press", 104, "Screen off / on");
        row(c, NULL, LV_SYMBOL_REFRESH, t->red, "PWR hold", 104, "Power menu");
        row(c, &bui_glyph_mic_line, NULL, 0x30d158, "BOOT hold", 104, "Talk to Muse");
    }

    /* 4-6. A, B, C as mapped now. */
    for (int b = 0; b < MUSE_BTN_COUNT; b++) button_page(b);
    /* 7. And in Care, if that's different. */
    if (care_differs()) care_buttons_page();

    /* 8. Talking. BOOT always talks (muse_input.c); a case button may too. */
    {
        char note[160] = "";
        int talk = talk_action_id();
        for (int b = 0; talk > 0 && b < MUSE_BTN_COUNT && !note[0]; b++) {
            for (int g = 0; g < MUSE_GESTURE_COUNT && !note[0]; g++) {
                if (muse_buttons_get(MUSE_BTN_EVERYDAY, b, g) != talk) continue;
                static const char *const HOW[MUSE_GESTURE_COUNT] = { "press", "double-press", "triple-press", "hold" };
                if (g == MUSE_GESTURE_HOLD) {
                    snprintf(note, sizeof(note), "Holding button %c works the same way. ", 'A' + b);
                } else {
                    /* The same 2 s: a press starts it, the next one lets go (muse_buttons.c fire). */
                    snprintf(note, sizeof(note), "Or %s %c, speak after 2 seconds, then %s again to send. ", HOW[g],
                             'A' + b, HOW[g]);
                }
            }
        }
        strlcat(note, "Tap the mic on the face to type.", sizeof(note));
        p = simple_page("Talk to Muse", "Hold BOOT. After 2 seconds Muse is listening. Speak, then let go.", note);
        plate_art(p, &bui_glyph_mic, NULL, 0x30d158);
    }

    /* 9. The AI. */
    p = simple_page("About the AI", "Muse's replies are made by AI. They can be wrong, so check anything important.",
                    "Muse is not a person, and not for emergencies.");
    plate_art(p, &bui_glyph_chat, NULL, 0x0a84ff);

    /* 10. The pet. */
    p = simple_page("Your pet", "Swipe left on the face to open Care. Keep your pet fed, watered, played with and clean.",
                    "Medicine helps when it's sick. Lights off lets it sleep.");
    plate_art(p, &bui_glyph_heart, NULL, 0xff2d55);

    /* 11. Charging. */
    p = simple_page("Charging", "Plug a USB-C cable into the port on the side.",
                    "While it charges, the edge glows green and shows the battery level.");
    case_drawing(p, 36, HL_USB);

    /* 12-15. What's heard, sent and kept. */
    p = simple_page("The microphone", "It only listens while you hold to talk, or while a voice memo records.",
                    "The Sound settings page shows a live mic level. That stays on the device.");
    plate_art(p, &bui_glyph_mic_line, NULL, 0xff9f0a);
    p = simple_page("Where words go", "What you say or type goes over Wi-Fi to Muse's servers to make a reply.",
                    "If spoken replies are on, reply text also goes to a voice service (Fish Audio).");
    plate_art(p, &bui_glyph_cloud, NULL, 0x0a84ff);
    p = simple_page("Location", "Weather, Maps and Backtrack use where you are, from GPS or nearby Wi-Fi.",
                    "Nearby Wi-Fi signals may go to BeaconDB to find it, and your location to Open-Meteo for weather.");
    plate_art(p, &bui_glyph_map, NULL, 0x30d158);
    p = simple_page("On the device", "Voice memos are saved on the memory card in the device.", "Muse has no camera.");
    plate_art(p, &bui_glyph_folder, NULL, 0x8e8e93);

    /* 16. Done. */
    p = simple_page("You're all set", "Tap Got it to say you've read this guide.",
                    "You can open it again any time from Settings.");
    plate_art(p, NULL, LV_SYMBOL_OK, 0x30d158);
}

/* ---------- moving between them ---------- */

static void touched(void)
{
    s_touched = lv_tick_get();
    muse_state_poke();
}

static void close_now(void)
{
    if (s_awake) {
        lv_timer_delete(s_awake);
        s_awake = NULL;
    }
    if (s_root) {
        lv_obj_delete(s_root);
        s_root = NULL;
    }
    s_tv = s_skip = s_back = s_next = s_next_lbl = s_dots_row = NULL;
    memset(s_dots, 0, sizeof(s_dots));
    s_pages = s_page = 0;
    s_open = false;
}

static void update_chrome(void)
{
    const bui_theme_t *t = bui_theme();
    bool first = s_page == 0, last = s_page == s_pages - 1;
    for (int i = 0; i < s_pages && i < MAX_PAGES; i++) {
        lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(i == s_page ? bui_accent() : t->fill), 0);
        lv_obj_set_width(s_dots[i], i == s_page ? 18 : 8);
    }
    if (first) lv_obj_add_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    if (last) lv_obj_add_flag(s_skip, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_skip, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(s_next_lbl, last ? "Got it" : first ? "Start" : "Next");
}

static void show(int i)
{
    if (!s_tv || i < 0 || i >= s_pages) return;
    s_page = i;
    lv_tileview_set_tile_by_index(s_tv, (uint32_t)i, 0, LV_ANIM_ON);
    update_chrome();
}

static void on_tile(lv_event_t *e)
{
    (void)e;
    lv_obj_t *tile = lv_tileview_get_tile_active(s_tv);
    int i = tile ? (int)lv_obj_get_index(tile) : 0;
    touched();
    if (i != s_page) {
        s_page = i;
        update_chrome();
    }
}

static void on_next(lv_event_t *e)
{
    (void)e;
    touched();
    if (s_page >= s_pages - 1) {
        ESP_LOGI(TAG, "guide: done");
        close_now();
        return;
    }
    show(s_page + 1);
}

static void on_back(lv_event_t *e)
{
    (void)e;
    touched();
    show(s_page - 1);
}

static void on_skip(lv_event_t *e)
{
    (void)e;
    ESP_LOGI(TAG, "guide: skipped at page %d", s_page + 1);
    close_now();
}

static void on_any_press(lv_event_t *e)
{
    (void)e;
    touched();
}

/* Reading takes a while: the screen stays on, but not forever if it's left. */
static void on_awake(lv_timer_t *tm)
{
    (void)tm;
    if (lv_tick_elaps(s_touched) < AWAKE_FOR_MS && !muse_state_asleep()) muse_state_poke();
}

static lv_obj_t *nav_button(const char *text, bool prominent, lv_event_cb_t cb, lv_obj_t **label)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_t *b = lv_button_create(s_root);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, NAV_W, NAV_H);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(prominent ? bui_accent() : t->grouped), 0);
    lv_obj_set_style_opa(b, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 8);
    lv_obj_t *l = bui_text(b, BUI_HEADLINE, prominent ? t->background : t->label, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    if (label) *label = l;
    return b;
}

static void build(void *arg)
{
    (void)arg;
    if (s_root) return;
    const bui_theme_t *t = bui_theme();

    s_root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_root, lv_color_hex(t->background), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);   /* nothing reaches the screen under it */
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    s_tv = lv_tileview_create(s_root);
    lv_obj_set_size(s_tv, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(s_tv, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(s_tv, LV_OBJ_FLAG_SCROLL_ELASTIC);
    build_pages();
    lv_obj_add_event_cb(s_tv, on_tile, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_tv, on_any_press, LV_EVENT_PRESSED, NULL);

    /* Skip, at the top where the circle is still wide enough for it. */
    s_skip = bui_text(s_root, BUI_HEADLINE, t->secondary_label, "Skip");
    lv_obj_add_flag(s_skip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_skip, 14);
    lv_obj_align(s_skip, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_add_event_cb(s_skip, on_skip, LV_EVENT_CLICKED, NULL);

    s_dots_row = box(s_root);
    lv_obj_set_size(s_dots_row, LV_SIZE_CONTENT, 8);
    lv_obj_set_flex_flow(s_dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_dots_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_dots_row, 6, 0);
    lv_obj_align(s_dots_row, LV_ALIGN_TOP_MID, 0, DOTS_Y);
    for (int i = 0; i < s_pages && i < MAX_PAGES; i++) {
        lv_obj_t *d = box(s_dots_row);
        lv_obj_set_size(d, 8, 8);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        s_dots[i] = d;
    }

    s_back = nav_button("Back", false, on_back, NULL);
    lv_obj_align(s_back, LV_ALIGN_TOP_MID, -(NAV_W / 2 + 8), NAV_Y);
    s_next = nav_button("Next", true, on_next, &s_next_lbl);
    lv_obj_align(s_next, LV_ALIGN_TOP_MID, NAV_W / 2 + 8, NAV_Y);

    s_page = 0;
    lv_tileview_set_tile_by_index(s_tv, 0, 0, LV_ANIM_OFF);
    update_chrome();
    s_touched = lv_tick_get();
    s_awake = lv_timer_create(on_awake, AWAKE_MS, NULL);
    s_open = true;
    ESP_LOGI(TAG, "guide: open, %d pages", s_pages);
}

static void close_async(void *arg)
{
    (void)arg;
    if (s_root) ESP_LOGI(TAG, "guide: closed");
    close_now();
}

void muse_guide_open(void)
{
    s_open = true;   /* at once, so a caller checking right after sees it */
    muse_state_poke();
    muse_board->display_lock(-1);
    lv_async_call(build, NULL);
    muse_board->display_unlock();
}

void muse_guide_open_in_lvgl(void)
{
    s_open = true;
    muse_state_poke();
    lv_async_call(build, NULL);   /* after the tap that opened it has been handled */
}

void muse_guide_close(void)
{
    muse_board->display_lock(-1);
    lv_async_call(close_async, NULL);
    muse_board->display_unlock();
}

bool muse_guide_is_open(void) { return s_open; }

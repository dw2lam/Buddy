#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/*
 * Buddy UI: a small design system for LVGL, in the spirit of Apple's Human
 * Interface Guidelines and SwiftUI. Three layers:
 *
 *   Tokens      semantic colours, text styles, shape and motion, set by a theme
 *   Controls    NavigationStack, List, Section, Row, Toggle, Slider, Picker,
 *               Button, ProgressRing, Alert, IconPlate
 *   Themes      each a complete look: colours, type family, shape, motion
 *
 * Screens ask for roles ("body", "secondaryLabel"), never literal fonts or
 * colours, so a theme restyles everything. Runs in the LVGL task.
 */

/* Text styles, as SwiftUI's Font.TextStyle. */
typedef enum {
    BUI_CAPTION, BUI_FOOTNOTE, BUI_SUBHEADLINE, BUI_BODY, BUI_HEADLINE, BUI_TITLE, BUI_LARGE_TITLE,
    BUI_TEXT_STYLE_COUNT,
} bui_text_style_t;

/* How app icons sit on the home grid. */
typedef enum { BUI_ICON_CIRCLE, BUI_ICON_SQUIRCLE, BUI_ICON_SQUARE } bui_icon_shape_t;
/* How the home screen dresses the avatar. */
typedef enum {
    BUI_HOME_CLASSIC,   /* status, controls and the progress ring always shown */
    BUI_HOME_MINIMAL,   /* just the avatar; controls come up on a tap */
    BUI_HOME_GLOW,      /* minimal, with a fluid glow round the edge for voice */
    BUI_HOME_FIELD,     /* a wrist computer's green tube: tabs, phosphor, a status bar */
    BUI_HOME_POCKET,    /* a 90s pocket pet's LCD: ink dots on paper, care icons */
    BUI_HOME_BLOCKS,    /* a world of cubes: blocky Muse on the grass, a hotbar of care */
    BUI_HOME_REDLINE,   /* a street racer's dash at night: rev counter, neon road, gauges */
    BUI_HOME_COUNT
} bui_home_t;
/* The voice glow's look and colours (bui_glow_*). */
typedef enum { BUI_GLOW_FLOW, BUI_GLOW_BEAM, BUI_GLOW_COMET, BUI_GLOW_SWEEP, BUI_GLOW_PULSE, BUI_GLOW_WAVE,
               BUI_GLOW_STYLE_COUNT } bui_glow_style_t;
typedef enum { BUI_GLOW_ACCENT, BUI_GLOW_VIVID, BUI_GLOW_MONO, BUI_GLOW_OCEAN, BUI_GLOW_SUNSET, BUI_GLOW_GREEN,
               BUI_GLOW_PALETTE_COUNT } bui_glow_palette_t;

typedef struct {
    const char *name;
    /* Semantic colours, as UIColor's. */
    uint32_t background;            /* behind everything */
    uint32_t grouped;               /* a list row's platter */
    uint32_t grouped_pressed;
    uint32_t label, secondary_label, tertiary_label;
    uint32_t separator, fill;       /* fill: off switches, tracks */
    uint32_t red, orange, green, blue;
    uint32_t tint;                  /* default accent */
    const char *tint_name;          /* what to call it beside the named accents */
    uint32_t toggle_on;             /* 0: the accent */
    /* Shape */
    int16_t radius_row, radius_control;
    bui_icon_shape_t icon_shape;
    bool icon_gradient;
    /* Type */
    int8_t family;                  /* index into the font families */
    int8_t title_spacing;           /* letter spacing on titles */
    bool uppercase_headers;
    /* Motion */
    uint16_t push_ms;               /* page transitions; 0 cuts */
    uint16_t press_ms;
    /* Home */
    bui_home_t home;
    bui_glow_style_t glow_style;
    bui_glow_palette_t glow_palette;
} bui_theme_t;

/* Choose once at boot and whenever a setting changes. -1 keeps the theme's own. */
void bui_configure(int theme, int accent, int family);

const bui_theme_t *bui_theme(void);
int bui_theme_count(void);
const char *bui_theme_name(int i);

int bui_accent_count(void);
const char *bui_accent_name(int i);
uint32_t bui_accent_color(int i);
uint32_t bui_accent(void);

int bui_family_count(void);
/* Big light numerals (digits, sign, degree, %, :), for a reading at a glance. */
const lv_font_t *bui_numerals_font(void);     /* 92 px */
const lv_font_t *bui_numerals_font_m(void);   /* 56 px: a watch face's time */
const lv_font_t *bui_numerals_font_xl(void);  /* 168 px, digits and ':' only: a nightstand clock */
const char *bui_family_name(int i);
const lv_font_t *bui_font(bui_text_style_t style);
const lv_font_t *bui_family_font(int family, bui_text_style_t style);
/* The nearest style for a pixel size, for layouts written in sizes. */
const lv_font_t *bui_font_px(int px);

/* ---- Controls ---- */

typedef void (*bui_action_t)(void *arg);

/* Text in a role and colour. */
lv_obj_t *bui_text(lv_obj_t *parent, bui_text_style_t style, uint32_t color, const char *text);

/*
 * NavigationStack. bui_nav_push() opens a page with a centred title and a back
 * chevron, sliding it in over `parent`; swiping right or the chevron pops it.
 * Fill the returned page. on_pop runs before it goes.
 */
lv_obj_t *bui_nav_push(lv_obj_t *parent, const char *title, bui_action_t on_pop, void *arg);
void bui_nav_pop(void);
bool bui_nav_active(void);

/* List and rows, inside a page's round-safe column. */
lv_obj_t *bui_list(lv_obj_t *page);
lv_obj_t *bui_section(lv_obj_t *list, const char *header);
/* NavigationLink: a title, a dim value, and a chevron if it has an action. */
lv_obj_t *bui_row(lv_obj_t *list, const char *icon, const char *title, const char *value,
                  lv_event_cb_t action, void *arg);
/* The value label of a row built with one, to update it. */
lv_obj_t *bui_row_value(lv_obj_t *row);
lv_obj_t *bui_toggle(lv_obj_t *list, const char *title, bool on, lv_event_cb_t changed, void *arg);
lv_obj_t *bui_slider(lv_obj_t *list, const char *title, int min, int max, int value,
                     lv_event_cb_t changed, void *arg);
/* Segmented picker. changed gets the index through bui_picker_value(). */
lv_obj_t *bui_picker(lv_obj_t *list, const char *const *options, int count, int selected,
                     lv_event_cb_t changed, void *arg);
int bui_picker_value(lv_obj_t *picker);

typedef enum { BUI_BUTTON_PROMINENT, BUI_BUTTON_BORDERED, BUI_BUTTON_PLAIN, BUI_BUTTON_DESTRUCTIVE } bui_button_t;
lv_obj_t *bui_button(lv_obj_t *parent, const char *title, bui_button_t style, lv_event_cb_t action, void *arg);
/* A round glyph button: transport controls and the like. */
lv_obj_t *bui_round_button(lv_obj_t *parent, const char *icon, int diameter, uint32_t fill, uint32_t color,
                           lv_event_cb_t action, void *arg);

/* Progress as an arc, 0..1000. */
lv_obj_t *bui_ring(lv_obj_t *parent, int diameter, int width, uint32_t color);
void bui_ring_set(lv_obj_t *ring, int value);

/* A round or squared app icon on a coloured plate. */
lv_obj_t *bui_icon_plate(lv_obj_t *parent, const char *icon, uint32_t color, int diameter);
/* Buddy's own glyphs (scripts/gen_icons.py): 48 px A8 masks, tinted white on a plate. */
extern const lv_image_dsc_t bui_glyph_mic, bui_glyph_notes, bui_glyph_music, bui_glyph_map, bui_glyph_chat,
    bui_glyph_compass, bui_glyph_backtrack, bui_glyph_folder, bui_glyph_palette, bui_glyph_gear,
    bui_glyph_weather, bui_glyph_stream, bui_glyph_gauge, bui_glyph_photos;
/* 28 px line glyphs for a home screen's controls. */
extern const lv_image_dsc_t bui_glyph_speaker, bui_glyph_speaker_off, bui_glyph_mic_line, bui_glyph_power,
    bui_glyph_wifi, bui_glyph_moon, bui_glyph_airplay, bui_glyph_aod, bui_glyph_torch, bui_glyph_sun,
    bui_glyph_clock, bui_glyph_calendar, bui_glyph_cloud, bui_glyph_keyboard, bui_glyph_car,
    bui_glyph_walk, bui_glyph_bike, bui_glyph_search, bui_glyph_food, bui_glyph_ball, bui_glyph_drop,
    bui_glyph_bubbles, bui_glyph_pill, bui_glyph_heart, bui_glyph_cross;
lv_obj_t *bui_glyph_plate(lv_obj_t *parent, const lv_image_dsc_t *glyph, uint32_t color, int diameter);

/* Alert over the screen. Cancelling just closes it. */
void bui_alert(const char *title, const char *message, const char *confirm, bool destructive,
               bui_action_t on_confirm, void *arg);

const char *bui_home_name(int home);

/* ---- Glow: a fluid light round a round screen's edge, for voice ----
 * Rendered into its own RGB565 frame, only in a band at the rim, and drawn
 * by an LVGL object that touches nothing but that band. */
typedef enum { BUI_GLOW_OFF, BUI_GLOW_LISTEN, BUI_GLOW_THINK, BUI_GLOW_SPEAK } bui_glow_mode_t;
typedef struct bui_glow bui_glow_t;
/* diameter: the screen's; NULL if out of memory. Allocates in PSRAM. */
bui_glow_t *bui_glow_create(int diameter);
void bui_glow_set(bui_glow_t *g, bui_glow_mode_t mode, float level, uint32_t accent);
void bui_glow_set_look(bui_glow_t *g, bui_glow_style_t style, bui_glow_palette_t palette);
/* Light only the rim from the top, clockwise, this far round (0..1; 1 the whole
 * of it): a charge level. The rest keeps a faint track. */
void bui_glow_set_arc(bui_glow_t *g, float frac);
const char *bui_glow_style_name(int style);
const char *bui_glow_palette_name(int palette);
/* Advances it; true while there is anything lit (or it just went dark). */
bool bui_glow_step(bui_glow_t *g, float dt);
/* Pixels x1..x2, y1..y2 of this frame into dst (RGB565, stride in pixels). */
void bui_glow_render(const bui_glow_t *g, uint16_t *dst, int stride, int x1, int x2, int y1, int y2);
/* How far in from the rim it reaches this frame, px; 0 when dark. */
float bui_glow_reach(const bui_glow_t *g);
/* Build only one half's colours on the next step (0 top, 1 bottom), or both (2, the default). */
void bui_glow_set_half(bui_glow_t *g, int half);
float bui_glow_reach_half(const bui_glow_t *g, int half);
/* An object over parent's centre that shows it; call bui_glow_tick each frame. */
lv_obj_t *bui_glow_obj(lv_obj_t *parent, bui_glow_t *g);
void bui_glow_tick(lv_obj_t *obj, float dt);
/* Straight to the panel when nothing else shows on the rim (see bui_glow.c).
 * send draws n rectangles, rect[i] = {x1, y1, x2, y2} with ends exclusive,
 * calling fill with args[i] for rectangle i's rows in the panel's byte order,
 * and returns once all are sent; busy says a rectangle (inclusive) has
 * something else on it, so LVGL draws that one. */
typedef void (*bui_glow_fill_fn)(uint8_t *dst, int stride, int row, int rows, void *arg);
typedef void (*bui_glow_send_fn)(int n, const int (*rect)[4], bui_glow_fill_fn fill, void *const *args);
typedef bool (*bui_glow_busy_fn)(const lv_area_t *area);
bool bui_glow_set_direct(bui_glow_send_fn send, bui_glow_busy_fn busy);
void bui_glow_tick_ex(lv_obj_t *obj, float dt, bool direct);


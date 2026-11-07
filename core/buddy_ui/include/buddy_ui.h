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

/* Alert over the screen. Cancelling just closes it. */
void bui_alert(const char *title, const char *message, const char *confirm, bool destructive,
               bui_action_t on_confirm, void *arg);

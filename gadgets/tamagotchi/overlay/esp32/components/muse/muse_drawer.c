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

#include "muse_drawer.h"

#include <math.h>
#include <stdio.h>

#include "muse_apps.h"
#include "muse_board.h"
#include "muse_theme.h"
#include "muse_ui.h"

#define ICON_D 92
#define RING_R 138      /* centre of the panel to each outer icon */
#define LIST_W 330
#define LIST_TOP 92

static lv_obj_t *s_tile, *s_grid, *s_page;
static const muse_app_t *s_open;

lv_obj_t *muse_app_label(lv_obj_t *parent, int px, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, muse_font(px), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text ? text : "");
    return l;
}

lv_obj_t *muse_app_title(lv_obj_t *page, const char *title)
{
    lv_obj_t *t = muse_app_label(page, 20, COLOR_TEXT, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 46);
    return t;
}

lv_obj_t *muse_app_list(lv_obj_t *page)
{
    lv_obj_t *list = lv_obj_create(page);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, LIST_W, muse_board->height - LIST_TOP);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, LIST_TOP);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_style_pad_bottom(list, 110, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    return list;
}

lv_obj_t *muse_app_row(lv_obj_t *list, const char *text, const char *value, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *c = cb ? lv_button_create(list) : lv_obj_create(list);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, lv_pct(100), 58);
    lv_obj_set_style_radius(c, 18, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(COLOR_CARD), 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(COLOR_CARD_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_pad_hor(c, 16, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = muse_app_label(c, 16, COLOR_TEXT, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_flex_grow(l, 1);
    if (value) {
        muse_app_label(c, 14, COLOR_DIM, value);
    }
    if (cb) {
        lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, arg);
    }
    return c;
}

void muse_drawer_close_app(void)
{
    if (!s_page) {
        return;
    }
    if (s_open && s_open->close) {
        s_open->close();
    }
    lv_obj_delete_async(s_page);
    s_page = NULL;
    s_open = NULL;
    lv_obj_remove_flag(s_grid, LV_OBJ_FLAG_HIDDEN);
    muse_ui_set_swipe_enabled(true);
}

static void on_back(lv_event_t *e)
{
    (void)e;
    muse_drawer_close_app();
}

/* Swipe right to go back, as in Settings. */
static void on_gesture(lv_event_t *e)
{
    (void)e;
    if (lv_indev_get_gesture_dir(lv_indev_active()) == LV_DIR_RIGHT) {
        lv_indev_wait_release(lv_indev_active());
        muse_drawer_close_app();
    }
}

static void on_icon(lv_event_t *e)
{
    const muse_app_t *app = lv_event_get_user_data(e);
    if (app->open_only) {
        app->open_only();
        return;
    }
    s_page = lv_obj_create(s_tile);
    lv_obj_remove_style_all(s_page);
    lv_obj_set_size(s_page, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_page, on_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_flag(s_grid, LV_OBJ_FLAG_HIDDEN);
    s_open = app;
    muse_ui_set_swipe_enabled(false);
    app->build(s_page);

    lv_obj_t *b = lv_button_create(s_page);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 64, 64);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 66, 34);
    lv_obj_t *l = muse_app_label(b, 20, COLOR_ACCENT, LV_SYMBOL_LEFT);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, on_back, LV_EVENT_CLICKED, NULL);
}

static void add_icon(const muse_app_t *app, int x, int y)
{
    lv_obj_t *b = lv_button_create(s_grid);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, ICON_D, ICON_D);
    lv_obj_align(b, LV_ALIGN_CENTER, x, y);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(app->color), 0);
    lv_obj_set_style_transform_scale(b, 230, LV_STATE_PRESSED);
    lv_obj_set_style_transform_pivot_x(b, ICON_D / 2, 0);
    lv_obj_set_style_transform_pivot_y(b, ICON_D / 2, 0);
    lv_obj_t *i = muse_app_label(b, 28, 0xffffff, app->icon);
    lv_obj_set_style_text_font(i, &lv_font_montserrat_28, 0);   /* the symbols live here */
    lv_obj_align(i, LV_ALIGN_CENTER, 0, -8);
    lv_obj_t *n = muse_app_label(b, 12, 0xffffff, app->name);
    lv_obj_align(n, LV_ALIGN_CENTER, 0, 24);
    lv_obj_add_event_cb(b, on_icon, LV_EVENT_CLICKED, (void *)app);
}

static void build_grid(void)
{
    s_grid = lv_obj_create(s_tile);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_size(s_grid, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_grid, LV_OBJ_FLAG_SCROLLABLE);
    int n = 0;
    const muse_app_t *apps = muse_apps(&n);
    /* One in the middle, the rest spaced evenly around it, up to six. */
    if (n > 7) {
        n = 7;
    }
    for (int i = 0; i < n; i++) {
        if (i == 0) {
            add_icon(&apps[i], 0, 0);
        } else {
            float a = (float)(i - 1) * 2.0f * (float)M_PI / (float)(n - 1) - (float)M_PI / 2.0f;
            add_icon(&apps[i], (int)lroundf(RING_R * cosf(a)), (int)lroundf(RING_R * sinf(a)));
        }
    }
}

void muse_drawer_build(lv_obj_t *tile)
{
    s_tile = tile;
    lv_obj_set_scrollbar_mode(tile, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(tile, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    build_grid();
}

void muse_drawer_rebuild(void)
{
    muse_drawer_close_app();
    lv_obj_delete(s_grid);
    build_grid();
}

void muse_drawer_tick(void)
{
    if (s_open && s_open->tick) {
        s_open->tick();
    }
}

bool muse_drawer_in_app(void)
{
    return s_page != NULL;
}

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
#include <string.h>
#include <strings.h>

#include "muse_apps.h"
#include "muse_scroll.h"
#include "muse_board.h"
#include "muse_ui.h"

#define ICON_D 88
#define PITCH_X 100
#define PITCH_Y 106

static lv_obj_t *s_tile, *s_grid;
static const muse_app_t *s_open;

static void on_popped(void *arg)
{
    (void)arg;
    if (s_open && s_open->close) {
        s_open->close();
    }
    s_open = NULL;
    muse_apps_release();   /* a closed app keeps nothing */
    muse_ui_release_face(false);
    muse_ui_set_swipe_enabled(true);
}

void muse_drawer_open(const muse_app_t *app)
{
    if (app->open_only) {
        app->open_only();
        return;
    }
    if (s_open) {
        return;
    }
    s_open = app;
    muse_ui_set_swipe_enabled(false);
    lv_obj_t *page = bui_nav_push(s_tile, app->name, on_popped, NULL);
    /* The swipe pictures (~425 KB each) go now, not at the UI's next tick: Maps
     * takes 1.5 MB in its build and found it gone (2026-11-19). */
    muse_scroll_pause(true);
    muse_ui_release_face(true);   /* and the face's own buffers: ~400 KB more */
    app->build(page);
}

void muse_drawer_open_named(const char *name)
{
    int n;
    const muse_app_t *apps = muse_apps(&n);
    for (int i = 0; i < n; i++) {
        if (!strcasecmp(apps[i].name, name)) {
            muse_drawer_open(&apps[i]);
        }
    }
}

static void on_icon(lv_event_t *e) { muse_drawer_open(lv_event_get_user_data(e)); }

static void add_icon(const muse_app_t *app, int x, int y)
{
    lv_obj_t *b = lv_button_create(s_grid);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, ICON_D, ICON_D + 20);
    lv_obj_align(b, LV_ALIGN_CENTER, x, y);
    lv_obj_t *p = app->glyph ? bui_glyph_plate(b, app->glyph, app->color, ICON_D - 12)
                             : bui_icon_plate(b, app->icon, app->color, ICON_D - 12);
    lv_obj_align(p, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_opa(b, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_t *n = bui_text(b, BUI_CAPTION, bui_theme()->label, app->name);
    lv_obj_align(n, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_event_cb(b, on_icon, LV_EVENT_CLICKED, (void *)app);
}

/* Honeycomb rows of 3, 4 and 3: the widest row across the circle's middle.
 * More apps than that go on below, rows of 4 and 3 in turn, and the grid
 * scrolls up to them (pulled down at its top, it hands over to the face). */
static void build_grid(void)
{
    s_grid = lv_obj_create(s_tile);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_size(s_grid, lv_pct(100), lv_pct(100));
    int n = 0;
    const muse_app_t *apps = muse_apps(&n);
    int i = 0;
    for (int r = 0; i < n; r++) {
        int in_row = r % 2 ? 4 : 3;
        if (in_row > n - i) in_row = n - i;   /* a last row short of apps, centred */
        for (int c = 0; c < in_row && i < n; c++, i++) {
            add_icon(&apps[i], (int)((c - (in_row - 1) / 2.0f) * PITCH_X), (r - 1) * PITCH_Y + 2);
        }
    }
    if (n > 10) {
        lv_obj_set_scroll_dir(s_grid, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(s_grid, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_style_pad_bottom(s_grid, 120, 0);   /* the last row can come up to the middle */
        lv_obj_add_flag(s_grid, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    } else {
        lv_obj_remove_flag(s_grid, LV_OBJ_FLAG_SCROLLABLE);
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

bool muse_drawer_in_app(void) { return s_open != NULL; }

const char *muse_drawer_open_name(void) { return s_open ? s_open->name : NULL; }

void muse_drawer_close_app(void)
{
    /* All the way out: an app can have pages on top of its own. */
    while (bui_nav_active()) {
        bui_nav_pop();
    }
}

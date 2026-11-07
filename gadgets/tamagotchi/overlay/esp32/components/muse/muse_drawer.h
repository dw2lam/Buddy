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

#pragma once

#include <stdbool.h>

#include "lvgl.h"

/*
 * The app drawer: swipe up from Muse for a watch-style grid of round icons.
 * An app is one entry in APPS (muse_drawer.c) with a build function that fills
 * a full-screen page; the page is deleted when it closes, so only the open app
 * holds RAM. Runs in the LVGL task.
 */
typedef struct {
    const char *name;
    const char *icon;       /* an LV_SYMBOL_* */
    uint32_t color;         /* the icon's disc */
    /* Fills the page; NULL for an app that only navigates (open_only). */
    void (*build)(lv_obj_t *page);
    void (*tick)(void);     /* about twice a second while open; may be NULL */
    void (*close)(void);    /* before the page goes; may be NULL */
    void (*open_only)(void);
} muse_app_t;

void muse_drawer_build(lv_obj_t *tile);
void muse_drawer_rebuild(void);     /* after the theme changes */
void muse_drawer_tick(void);
bool muse_drawer_in_app(void);      /* the tileview must not steal swipes */
void muse_drawer_close_app(void);

/* For apps: a page title, and a label in the theme's font. */
lv_obj_t *muse_app_title(lv_obj_t *page, const char *title);
lv_obj_t *muse_app_label(lv_obj_t *parent, int px, uint32_t color, const char *text);
/* A scrolling column inside the round panel, below the title. */
lv_obj_t *muse_app_list(lv_obj_t *page);
lv_obj_t *muse_app_row(lv_obj_t *list, const char *text, const char *value, lv_event_cb_t cb, void *arg);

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

#include <stdint.h>

#include "lvgl.h"

/*
 * The UI's look in one place: colours, and the font family. Everything on
 * screen asks here rather than naming a colour or font, so the Appearance page
 * can change them while it runs. Runs in the LVGL task.
 */
typedef struct {
    const char *name;
    uint32_t card, card_pressed;    /* grouped rows */
    uint32_t text, dim;             /* primary and secondary labels */
    uint32_t rule, track;           /* separators; off switches and page dots */
    uint32_t ring_bg, meter_off;    /* the face's ring and level meter */
    uint32_t ok, warn, danger;
    uint32_t switch_on;             /* 0: the accent */
} muse_theme_t;

const muse_theme_t *muse_theme(void);
int muse_theme_count(void);
const char *muse_theme_name(int i);

int muse_accent_count(void);
const char *muse_accent_name(int i);
uint32_t muse_accent_color(int i);
uint32_t muse_accent(void);         /* the chosen one */
uint32_t muse_switch_on(void);

int muse_font_count(void);
const char *muse_font_name(int i);
/* The chosen family at 12, 14, 16, 20 or 28 px. */
const lv_font_t *muse_font(int px);
/* Family i at that size, for showing it on its own row. */
const lv_font_t *muse_font_family(int i, int px);

#define COLOR_TEXT          (muse_theme()->text)
#define COLOR_DIM           (muse_theme()->dim)
#define COLOR_CARD          (muse_theme()->card)
#define COLOR_CARD_PRESSED  (muse_theme()->card_pressed)
#define COLOR_SELECTED      (muse_theme()->card_pressed)
#define COLOR_RULE          (muse_theme()->rule)
#define COLOR_TRACK         (muse_theme()->track)
#define COLOR_DOT_OFF       (muse_theme()->track)
#define COLOR_RING_BG       (muse_theme()->ring_bg)
#define COLOR_METER_OFF     (muse_theme()->meter_off)
#define COLOR_CAPTION       (muse_theme()->text)
#define COLOR_LIT           (muse_theme()->text)
#define COLOR_OK            (muse_theme()->ok)
#define COLOR_WARN          (muse_theme()->warn)
#define COLOR_DANGER        (muse_theme()->danger)
#define COLOR_ACCENT        (muse_accent())

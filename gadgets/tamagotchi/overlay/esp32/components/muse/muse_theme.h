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

#include "buddy_ui.h"

/* The UI's colours and fonts, by the names the Muse screens use, from Buddy UI. */
#define muse_font(px)       bui_font_px(px)
#define muse_switch_on()    (bui_theme()->toggle_on ? bui_theme()->toggle_on : bui_accent())

#define COLOR_TEXT          (bui_theme()->label)
#define COLOR_DIM           (bui_theme()->secondary_label)
#define COLOR_CARD          (bui_theme()->grouped)
#define COLOR_CARD_PRESSED  (bui_theme()->grouped_pressed)
#define COLOR_SELECTED      (bui_theme()->grouped_pressed)
#define COLOR_RULE          (bui_theme()->separator)
#define COLOR_TRACK         (bui_theme()->fill)
#define COLOR_DOT_OFF       (bui_theme()->fill)
#define COLOR_RING_BG       (bui_theme()->grouped)
#define COLOR_METER_OFF     (bui_theme()->separator)
#define COLOR_CAPTION       (bui_theme()->label)
#define COLOR_LIT           (bui_theme()->label)
#define COLOR_OK            (bui_theme()->green)
#define COLOR_WARN          (bui_theme()->orange)
#define COLOR_DANGER        (bui_theme()->red)
#define COLOR_ACCENT        (bui_accent())

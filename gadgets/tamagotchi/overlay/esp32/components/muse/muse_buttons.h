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
 * The case's three buttons (A, B, C: one, two and three dents), each switching
 * to 3V3 (buddy_board's BUDDY_BUTTON_GPIO_*). Every button tells apart a press,
 * a double and a triple press and a hold, and each of those does whatever
 * Settings › Buttons maps it to: one map for every day, another while Care is
 * open on the face (feed it, play with it...).
 *
 * ">btn=a", ">btn=b.double", ">btn=c.hold" act as that gesture would now;
 * ">btn=Feed" runs an action by its name.
 */

enum { MUSE_BTN_A, MUSE_BTN_B, MUSE_BTN_C, MUSE_BTN_COUNT };
enum { MUSE_GESTURE_PRESS, MUSE_GESTURE_DOUBLE, MUSE_GESTURE_TRIPLE, MUSE_GESTURE_HOLD, MUSE_GESTURE_COUNT };
enum { MUSE_BTN_EVERYDAY, MUSE_BTN_CARE, MUSE_BTN_MODES };
/* The gallery's sections. */
enum { MUSE_BTN_GROUP_CARE, MUSE_BTN_GROUP_BUDDY, MUSE_BTN_GROUP_CONTROLS, MUSE_BTN_GROUP_APPS, MUSE_BTN_GROUPS };

typedef struct {
    const char *name;
    const lv_image_dsc_t *glyph;   /* or, if NULL, */
    const char *symbol;            /* an LV_SYMBOL */
    uint32_t color;
    uint8_t group;
} muse_btn_action_t;

void muse_buttons_start(void);
void muse_buttons_press(const char *name);

/* The gallery: actions by ID (0 is Nothing). IDs are saved, so they never change. */
int muse_buttons_action_count(void);
const muse_btn_action_t *muse_buttons_action(int id);
const char *muse_buttons_gesture_name(int gesture);
const char *muse_buttons_group_name(int group);
/* The map; set saves it. On the LVGL task. */
int muse_buttons_get(int mode, int button, int gesture);
void muse_buttons_set(int mode, int button, int gesture, int action);
void muse_buttons_reset(int mode);

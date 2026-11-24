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

/*
 * "How to use": a paged walkthrough over everything (lv_layer_top), for
 * showing someone new what the gadget does: the screen's swipes, the side
 * buttons, the case's A/B/C as Settings › Buttons maps them right now,
 * talking to Muse, the pet, charging, and what is listened to and sent where.
 * Swipe or tap Next/Back; Skip, or the last page's button, closes it.
 *
 * Any task may call these, the LVGL task included: the work is done on the
 * LVGL task (lv_async_call under the display lock, which is recursive).
 * ">ui.guide" opens it from the bench.
 */
void muse_guide_open(void);
/* The same, from the LVGL task itself (an event callback): takes no lock. */
void muse_guide_open_in_lvgl(void);
void muse_guide_close(void);
bool muse_guide_is_open(void);

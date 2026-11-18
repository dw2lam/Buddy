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

#include "muse_buttons.h"

#include <string.h>

#include "buddy_board/waveshare_s3_amoled_175.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "muse_apps.h"
#include "muse_board.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_face_edit.h"

static const char *const NAMES[] = { "home", "apps", "record" };
/* A, B, C on the case, left to right from the front; each switches to 3V3. */
static const int PINS[] = { BUDDY_BUTTON_GPIO_A, BUDDY_BUTTON_GPIO_B, BUDDY_BUTTON_GPIO_C };
#define COUNT 3

static muse_gpio_button_t s_btn[COUNT];

static void act(int i)
{
    ESP_LOGI("muse_btn", "%s", NAMES[i]);
    muse_state_poke();      /* wakes the screen */
    muse_board->display_lock(-1);
    if (i == 0) {
        muse_face_edit_close();
        muse_drawer_close_app();
        muse_ui_show_face();
    } else if (i == 1) {
        muse_ui_show_apps();
    } else {
        muse_apps_toggle_recorder();
    }
    muse_board->display_unlock();
}

void muse_buttons_press(const char *name)
{
    for (int i = 0; i < COUNT; i++) {
        if (!strcmp(name, NAMES[i])) {
            act(i);
        }
    }
}

static void button_task(void *arg)
{
    (void)arg;
    for (;;) {
        for (int i = 0; i < COUNT; i++) {
            if (muse_gpio_button_poll(&s_btn[i]) & MUSE_BTN_TALK_PRESS) {
                act(i);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void muse_buttons_start(void)
{
    for (int i = 0; i < COUNT; i++) {
        muse_gpio_button_init_high(&s_btn[i], (gpio_num_t)PINS[i]);   /* pressed: high */
    }
    xTaskCreateWithCaps(button_task, "muse_btn", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

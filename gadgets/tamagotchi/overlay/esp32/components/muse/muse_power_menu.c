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

#include "muse_power_menu.h"

#include <stdint.h>

#include "buddy_ui.h"
#include "esp_log.h"
#include "lvgl.h"
#include "muse_board.h"
#include "muse_input.h"
#include "muse_state.h"

static const char *TAG = "muse_power";

#define AUTO_CLOSE_MS 10000
#define BTN_D 128

static lv_obj_t *s_menu;
static lv_timer_t *s_timer;
static volatile bool s_open;

static void close_now(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_menu) {
        lv_obj_delete(s_menu);
        s_menu = NULL;
    }
    s_open = false;
}

static void on_timeout(lv_timer_t *t)
{
    (void)t;
    ESP_LOGI(TAG, "power menu: timed out");
    close_now();
}

static void on_cancel(lv_event_t *e)
{
    /* the dim backdrop: only a tap on it, not one that started on a button */
    if (lv_event_get_target(e) != lv_event_get_current_target(e)) return;
    ESP_LOGI(TAG, "power menu: cancel");
    close_now();
}

static void on_choice(lv_event_t *e)
{
    bool restart = (intptr_t)lv_event_get_user_data(e) != 0;
    ESP_LOGI(TAG, "power menu: %s", restart ? "restart" : "shut down");
    close_now();
    if (restart) {
        muse_input_request_restart();
    } else {
        muse_input_request_power_off();
    }
}

static lv_obj_t *choice(lv_obj_t *parent, const char *icon, uint32_t fill, const char *name, bool restart)
{
    lv_obj_t *col = lv_obj_create(parent);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, BTN_D + 20, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 14, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *b = bui_round_button(col, icon, BTN_D, fill, 0xffffff, on_choice, (void *)(intptr_t)restart);
    lv_obj_t *glyph = lv_obj_get_child(b, 0);
    if (glyph) {   /* the symbol at 28 px, drawn half as big again */
        lv_obj_set_style_text_font(glyph, &lv_font_montserrat_28, 0);
        lv_obj_update_layout(glyph);
        lv_obj_set_style_transform_pivot_x(glyph, lv_obj_get_width(glyph) / 2, 0);
        lv_obj_set_style_transform_pivot_y(glyph, lv_obj_get_height(glyph) / 2, 0);
        lv_obj_set_style_transform_scale(glyph, 400, 0);
    }
    bui_text(col, BUI_HEADLINE, 0xffffff, name);
    return col;
}

static void build(void *arg)
{
    (void)arg;
    if (s_menu) return;
    const bui_theme_t *t = bui_theme();
    s_menu = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_menu);
    lv_obj_set_size(s_menu, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_menu, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_menu, LV_OPA_90, 0);
    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_menu, on_cancel, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = bui_text(s_menu, BUI_TITLE, 0xffffff, "Power");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 66);

    lv_obj_t *row = lv_obj_create(s_menu);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 22, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, 4);
    choice(row, LV_SYMBOL_REFRESH, t->blue, "Restart", true);
    choice(row, LV_SYMBOL_POWER, t->red, "Shut down", false);

    lv_obj_t *cancel = bui_text(s_menu, BUI_BODY, 0xaeaeb2, "Tap outside to cancel");
    lv_obj_align(cancel, LV_ALIGN_BOTTOM_MID, 0, -70);
    lv_obj_remove_flag(cancel, LV_OBJ_FLAG_CLICKABLE);

    s_timer = lv_timer_create(on_timeout, AUTO_CLOSE_MS, NULL);
    lv_timer_set_repeat_count(s_timer, 1);
    s_open = true;
    ESP_LOGI(TAG, "power menu: open");
}

static void close_async(void *arg)
{
    (void)arg;
    if (s_menu) ESP_LOGI(TAG, "power menu: cancel (PWR)");
    close_now();
}

void muse_power_menu_open(void)
{
    s_open = true;   /* at once, so a PWR press right after cancels it */
    muse_state_poke();
    muse_board->display_lock(-1);
    lv_async_call(build, NULL);
    muse_board->display_unlock();
}

void muse_power_menu_close(void)
{
    muse_board->display_lock(-1);
    lv_async_call(close_async, NULL);
    muse_board->display_unlock();
}

bool muse_power_menu_is_open(void) { return s_open; }

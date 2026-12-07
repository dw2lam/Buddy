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
#include <strings.h>

#include "buddy_board/waveshare_s3_amoled_175.h"
#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include "muse_airplay.h"
#include "muse_apps.h"
#include "muse_board.h"
#include "muse_face_edit.h"
#include "muse_input.h"
#include "muse_pet.h"
#include "muse_quick.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_ui.h"

static const char *TAG = "muse_btn";

#define HOLD_MS 500     /* held this long: a hold, not a press */
#define GAP_MS 280      /* let go this long: no more presses coming */

/* Saved IDs: append only, never renumber. */
enum {
    ACT_NONE,
    ACT_FEED, ACT_WATER, ACT_PLAY, ACT_CLEAN, ACT_MEDICINE, ACT_LIGHTS, ACT_PET, ACT_CARE,
    ACT_FACE, ACT_APPS, ACT_SETTINGS, ACT_QUICK, ACT_TALK, ACT_MEMO, ACT_SCREEN_OFF,
    ACT_SILENT, ACT_TORCH, ACT_BRIGHTER, ACT_DIMMER, ACT_LOUDER, ACT_QUIETER, ACT_PLAYPAUSE, ACT_NEXT, ACT_PREV,
    ACT_MAPS, ACT_WEATHER, ACT_COMPASS, ACT_BACKTRACK, ACT_MUSIC, ACT_NOTES, ACT_REDLINE, ACT_FILES, ACT_SPOTIFY,
    ACT_COUNT
};

#define G_CARE MUSE_BTN_GROUP_CARE
#define G_BUDDY MUSE_BTN_GROUP_BUDDY
#define G_CTRL MUSE_BTN_GROUP_CONTROLS
#define G_APPS MUSE_BTN_GROUP_APPS

static const muse_btn_action_t ACTIONS[ACT_COUNT] = {
    [ACT_NONE] = { "Nothing", NULL, LV_SYMBOL_CLOSE, 0x48484a, G_BUDDY },
    /* Care's own six, in its colours, then petting and Care itself. */
    [ACT_FEED] = { "Feed", &bui_glyph_food, NULL, 0xff9f0a, G_CARE },
    [ACT_WATER] = { "Water", &bui_glyph_drop, NULL, 0x0a84ff, G_CARE },
    [ACT_PLAY] = { "Play", &bui_glyph_ball, NULL, 0x30d158, G_CARE },
    [ACT_CLEAN] = { "Clean", &bui_glyph_bubbles, NULL, 0x64d2ff, G_CARE },
    [ACT_MEDICINE] = { "Medicine", &bui_glyph_cross, NULL, 0xff453a, G_CARE },
    [ACT_LIGHTS] = { "Lights", &bui_glyph_moon, NULL, 0xbf5af2, G_CARE },
    [ACT_PET] = { "Pet", &bui_glyph_heart, NULL, 0xff375f, G_CARE },
    [ACT_CARE] = { "Care", &bui_glyph_heart, NULL, 0xff2d55, G_CARE },
    [ACT_FACE] = { "Face", &bui_glyph_aod, NULL, 0x5e5ce6, G_BUDDY },
    [ACT_APPS] = { "Apps", NULL, LV_SYMBOL_LIST, 0x0a84ff, G_BUDDY },
    [ACT_SETTINGS] = { "Settings", &bui_glyph_gear, NULL, 0x8e8e93, G_BUDDY },
    [ACT_QUICK] = { "Quick actions", NULL, LV_SYMBOL_BARS, 0x0a84ff, G_BUDDY },
    [ACT_TALK] = { "Talk", &bui_glyph_mic_line, NULL, 0x30d158, G_BUDDY },
    [ACT_MEMO] = { "Voice memo", &bui_glyph_mic, NULL, 0xff453a, G_BUDDY },
    [ACT_SCREEN_OFF] = { "Screen off", &bui_glyph_power, NULL, 0x8e8e93, G_BUDDY },
    [ACT_SILENT] = { "Silent", &bui_glyph_speaker_off, NULL, 0xff9f0a, G_CTRL },
    [ACT_TORCH] = { "Torch", &bui_glyph_torch, NULL, 0xffd60a, G_CTRL },
    [ACT_BRIGHTER] = { "Brighter", &bui_glyph_sun, NULL, 0xffd60a, G_CTRL },
    [ACT_DIMMER] = { "Dimmer", &bui_glyph_sun, NULL, 0x8e8e93, G_CTRL },
    [ACT_LOUDER] = { "Louder", NULL, LV_SYMBOL_VOLUME_MAX, 0x0a84ff, G_CTRL },
    [ACT_QUIETER] = { "Quieter", NULL, LV_SYMBOL_VOLUME_MID, 0x8e8e93, G_CTRL },
    [ACT_PLAYPAUSE] = { "Play/pause", NULL, LV_SYMBOL_PLAY, 0xff375f, G_CTRL },
    [ACT_NEXT] = { "Next song", NULL, LV_SYMBOL_NEXT, 0xff375f, G_CTRL },
    [ACT_PREV] = { "Last song", NULL, LV_SYMBOL_PREV, 0xff375f, G_CTRL },
    /* Apps, as the drawer names them (muse_apps.c). */
    [ACT_MAPS] = { "Maps", &bui_glyph_map, NULL, 0x30d158, G_APPS },
    [ACT_WEATHER] = { "Weather", &bui_glyph_weather, NULL, 0x0a84ff, G_APPS },
    [ACT_COMPASS] = { "Compass", &bui_glyph_compass, NULL, 0x0a84ff, G_APPS },
    [ACT_BACKTRACK] = { "Backtrack", &bui_glyph_backtrack, NULL, 0x40c8e0, G_APPS },
    [ACT_MUSIC] = { "Music", &bui_glyph_music, NULL, 0xff375f, G_APPS },
    [ACT_NOTES] = { "Notes", &bui_glyph_notes, NULL, 0xff9f0a, G_APPS },
    [ACT_REDLINE] = { "Redline", &bui_glyph_gauge, NULL, 0xff2d55, G_APPS },
    [ACT_FILES] = { "Files", &bui_glyph_folder, NULL, 0x8e8e93, G_APPS },
    [ACT_SPOTIFY] = { "Spotify", &bui_glyph_stream, NULL, 0x1ed760, G_APPS },
};

/* [mode][button][gesture]: press, double, triple, hold. */
static const uint8_t DEFAULTS[MUSE_BTN_MODES][MUSE_BTN_COUNT][MUSE_GESTURE_COUNT] = {
    [MUSE_BTN_EVERYDAY] = {
        { ACT_FACE, ACT_CARE, ACT_NONE, ACT_SCREEN_OFF },
        { ACT_APPS, ACT_QUICK, ACT_NONE, ACT_SETTINGS },
        { ACT_MEMO, ACT_NONE, ACT_NONE, ACT_TALK },
    },
    [MUSE_BTN_CARE] = {
        { ACT_FEED, ACT_WATER, ACT_NONE, ACT_CARE },
        { ACT_PLAY, ACT_PET, ACT_NONE, ACT_LIGHTS },
        { ACT_CLEAN, ACT_MEDICINE, ACT_NONE, ACT_TALK },
    },
};

#define MAP_KEY "btnmap"
#define MAP_VERSION 1
static struct {
    uint8_t version;
    uint8_t map[MUSE_BTN_MODES][MUSE_BTN_COUNT][MUSE_GESTURE_COUNT];
} s_saved;

static const char *const GESTURES[MUSE_GESTURE_COUNT] = { "Press", "Double press", "Triple press", "Hold" };
static const char *const GROUPS[MUSE_BTN_GROUPS] = { "Care", "Buddy", "Controls", "Apps" };

int muse_buttons_action_count(void) { return ACT_COUNT; }
const muse_btn_action_t *muse_buttons_action(int id) { return &ACTIONS[id > 0 && id < ACT_COUNT ? id : 0]; }
const char *muse_buttons_gesture_name(int g) { return GESTURES[g >= 0 && g < MUSE_GESTURE_COUNT ? g : 0]; }
const char *muse_buttons_group_name(int g) { return GROUPS[g >= 0 && g < MUSE_BTN_GROUPS ? g : 0]; }

static bool valid(int mode, int button, int gesture)
{
    return mode >= 0 && mode < MUSE_BTN_MODES && button >= 0 && button < MUSE_BTN_COUNT && gesture >= 0 &&
           gesture < MUSE_GESTURE_COUNT;
}

int muse_buttons_get(int mode, int button, int gesture)
{
    if (!valid(mode, button, gesture)) return ACT_NONE;
    int a = s_saved.map[mode][button][gesture];
    return a < ACT_COUNT ? a : ACT_NONE;
}

void muse_buttons_set(int mode, int button, int gesture, int action)
{
    if (!valid(mode, button, gesture) || action < 0 || action >= ACT_COUNT) return;
    s_saved.map[mode][button][gesture] = (uint8_t)action;
    muse_settings_blob_save(MAP_KEY, &s_saved, sizeof(s_saved));
}

void muse_buttons_reset(int mode)
{
    if (mode < 0 || mode >= MUSE_BTN_MODES) return;
    memcpy(s_saved.map[mode], DEFAULTS[mode], sizeof(DEFAULTS[mode]));
    muse_settings_blob_save(MAP_KEY, &s_saved, sizeof(s_saved));
}

/* ---------- doing an action, on the LVGL task ---------- */

static void care_do(int i)
{
    if (!muse_care_is_open()) {
        muse_face_edit_close();
        muse_drawer_close_app();
        muse_ui_show_care();
    }
    muse_care_act(i);
}

static const char *s_pending_app;

static void open_app_later(lv_timer_t *t)
{
    (void)t;
    if (s_pending_app && !muse_drawer_in_app()) {
        muse_drawer_open_named(s_pending_app);
    }
    s_pending_app = NULL;
}

static void open_app(const char *name)
{
    if (muse_care_is_open()) muse_care_close();
    muse_face_edit_close();
    muse_ui_show_apps();
    if (!muse_drawer_in_app()) {
        muse_drawer_open_named(name);
        return;
    }
    /* Out of the open one first; its page slides away before the next comes. */
    muse_drawer_close_app();
    s_pending_app = name;
    lv_timer_t *t = lv_timer_create(open_app_later, 400, NULL);
    lv_timer_set_repeat_count(t, 1);
}

static int step(int v, int by, int lo, int hi)
{
    v += by;
    return v < lo ? lo : v > hi ? hi : v;
}

static void music(int a)
{
    muse_airplay_status_t s;
    muse_airplay_status(&s);
    if (!s.connected) {
        ESP_LOGI(TAG, "nothing playing over AirPlay");
        return;
    }
    if (a == ACT_PLAYPAUSE) muse_airplay_play_pause();
    else if (a == ACT_NEXT) muse_airplay_next();
    else muse_airplay_prev();
}

static void run(int a)
{
    switch (a) {
    case ACT_FEED: case ACT_WATER: case ACT_PLAY: case ACT_CLEAN: case ACT_MEDICINE: case ACT_LIGHTS:
        care_do(a - ACT_FEED);   /* Care's order */
        break;
    case ACT_PET:
        if (!muse_care_is_open()) {
            muse_drawer_close_app();
            muse_ui_show_face();
        }
        muse_pet_tap();
        break;
    case ACT_CARE:
        if (muse_care_is_open()) {
            muse_care_close();
        } else {
            muse_face_edit_close();
            muse_drawer_close_app();
            muse_ui_show_care();
        }
        break;
    case ACT_FACE:
        if (muse_care_is_open()) muse_care_close();
        muse_face_edit_close();
        muse_drawer_close_app();
        muse_ui_show_face();
        break;
    case ACT_APPS:
        if (muse_care_is_open()) muse_care_close();
        muse_face_edit_close();   /* left open, it kept the page swipes off: the grid wouldn't swipe away */
        muse_drawer_close_app();  /* from an app, the grid: the press did nothing */
        muse_ui_show_apps();
        break;
    case ACT_SETTINGS:
        muse_face_edit_close();
        muse_ui_open_settings(NULL);
        break;
    case ACT_QUICK:
        muse_face_edit_close();
        muse_ui_show_quick();
        break;
    case ACT_MEMO: muse_apps_toggle_recorder(); break;
    case ACT_SCREEN_OFF: muse_state_set_asleep(true); break;
    case ACT_SILENT: muse_settings_set_speaker_on(!muse_settings_speaker_on()); break;
    case ACT_TORCH: muse_quick_torch(); break;
    case ACT_BRIGHTER: case ACT_DIMMER:
        muse_settings_set_brightness(step(muse_settings_brightness(), a == ACT_BRIGHTER ? 10 : -10, 10, 100));
        break;
    case ACT_LOUDER: case ACT_QUIETER:
        muse_settings_set_volume(step(muse_settings_volume(), a == ACT_LOUDER ? 10 : -10, 0, 100));
        break;
    case ACT_PLAYPAUSE: case ACT_NEXT: case ACT_PREV: music(a); break;
    case ACT_MAPS: case ACT_WEATHER: case ACT_COMPASS: case ACT_BACKTRACK: case ACT_MUSIC: case ACT_NOTES:
    case ACT_REDLINE: case ACT_FILES: case ACT_SPOTIFY:
        open_app(ACTIONS[a].name);
        break;
    default: break;
    }
}

static void run_async(void *arg) { run((int)(intptr_t)arg); }

/* From the button task: the LVGL task does it, with a stack made for drawing. */
static void dispatch(int a)
{
    if (a <= ACT_NONE || a >= ACT_COUNT) return;
    if (a != ACT_SCREEN_OFF) muse_state_poke();   /* wakes the screen */
    muse_board->display_lock(-1);
    lv_async_call(run_async, (void *)(intptr_t)a);
    muse_board->display_unlock();
}

/* ---------- telling gestures apart ---------- */

static const int PINS[MUSE_BTN_COUNT] = { BUDDY_BUTTON_GPIO_A, BUDDY_BUTTON_GPIO_B, BUDDY_BUTTON_GPIO_C };

typedef struct {
    muse_gpio_button_t io;
    bool down, held, ptt;
    int clicks;          /* presses so far; -1: this one is done, ignore its release */
    int mode;            /* as it was at the first press */
    int64_t t_down, t_up;
} btn_t;

static btn_t s_btn[MUSE_BTN_COUNT];
static bool s_talking;   /* Talk on a press: one press starts, the next ends */

static int mode_now(void) { return muse_care_is_open() ? MUSE_BTN_CARE : MUSE_BTN_EVERYDAY; }

static void fire(int i, int mode, int gesture)
{
    int a = muse_buttons_get(mode, i, gesture);
    ESP_LOGI(TAG, "%c %s%s: %s", 'A' + i, GESTURES[gesture], mode == MUSE_BTN_CARE ? " (Care)" : "", ACTIONS[a].name);
    if (a == ACT_TALK) {
        muse_state_poke();
        s_talking = !s_talking;
        muse_input_touch_talk(s_talking);
        return;
    }
    dispatch(a);
}

static bool mapped(const btn_t *b, int i, int gesture) { return muse_buttons_get(b->mode, i, gesture) != ACT_NONE; }

static void poll_one(int i, int64_t now)
{
    btn_t *b = &s_btn[i];
    unsigned ev = muse_gpio_button_poll(&b->io);
    if (ev & MUSE_BTN_TALK_PRESS) {
        if (b->clicks == 0) b->mode = mode_now();
        b->down = true;
        b->held = false;
        b->t_down = now;
        /* Only a press mapped: no waiting to see what else it is. */
        if (b->clicks == 0 && !mapped(b, i, MUSE_GESTURE_DOUBLE) && !mapped(b, i, MUSE_GESTURE_TRIPLE) &&
            !mapped(b, i, MUSE_GESTURE_HOLD)) {
            fire(i, b->mode, MUSE_GESTURE_PRESS);
            b->clicks = -1;
        }
    }
    if (ev & MUSE_BTN_TALK_RELEASE) {
        b->down = false;
        if (b->ptt) {
            muse_input_touch_talk(false);
            b->ptt = false;
        }
        if (b->held || b->clicks < 0) {
            b->clicks = 0;
            b->held = false;
        } else {
            b->clicks++;
            b->t_up = now;
            bool more = (b->clicks == 1 && (mapped(b, i, MUSE_GESTURE_DOUBLE) || mapped(b, i, MUSE_GESTURE_TRIPLE))) ||
                        (b->clicks == 2 && mapped(b, i, MUSE_GESTURE_TRIPLE));
            if (!more) {
                fire(i, b->mode, b->clicks == 1 ? MUSE_GESTURE_PRESS : b->clicks == 2 ? MUSE_GESTURE_DOUBLE : MUSE_GESTURE_TRIPLE);
                b->clicks = 0;
            }
        }
    }
    if (b->down && !b->held && b->clicks == 0 && now - b->t_down >= HOLD_MS && mapped(b, i, MUSE_GESTURE_HOLD)) {
        b->held = true;
        int a = muse_buttons_get(b->mode, i, MUSE_GESTURE_HOLD);
        if (a == ACT_TALK) {
            /* Hold to talk: listening until it's let go. */
            ESP_LOGI(TAG, "%c Hold: Talk (until let go)", 'A' + i);
            muse_state_poke();
            muse_input_touch_talk(true);
            b->ptt = true;
        } else {
            fire(i, b->mode, MUSE_GESTURE_HOLD);
        }
    }
    if (!b->down && b->clicks > 0 && now - b->t_up >= GAP_MS) {
        fire(i, b->mode, b->clicks == 1 ? MUSE_GESTURE_PRESS : b->clicks == 2 ? MUSE_GESTURE_DOUBLE : MUSE_GESTURE_TRIPLE);
        b->clicks = 0;
    }
}

static void button_task(void *arg)
{
    (void)arg;
    for (;;) {
        int64_t now = esp_timer_get_time() / 1000;
        for (int i = 0; i < MUSE_BTN_COUNT; i++) {
            poll_one(i, now);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ">btn=a", ">btn=b.double", ">btn=c.hold", or an action's name. */
void muse_buttons_press(const char *name)
{
    char c = name[0] | 0x20;
    if (c >= 'a' && c < 'a' + MUSE_BTN_COUNT && (name[1] == 0 || name[1] == '.')) {
        int g = MUSE_GESTURE_PRESS;
        const char *dot = strchr(name, '.');
        if (dot) {
            if (!strcasecmp(dot + 1, "double")) g = MUSE_GESTURE_DOUBLE;
            else if (!strcasecmp(dot + 1, "triple")) g = MUSE_GESTURE_TRIPLE;
            else if (!strcasecmp(dot + 1, "hold")) g = MUSE_GESTURE_HOLD;
        }
        fire(c - 'a', mode_now(), g);
        return;
    }
    for (int a = 1; a < ACT_COUNT; a++) {
        if (!strcasecmp(name, ACTIONS[a].name)) {
            dispatch(a);
            return;
        }
    }
    ESP_LOGW(TAG, "no button or action \"%s\"", name);
}

void muse_buttons_start(void)
{
    if (muse_settings_blob_load(MAP_KEY, &s_saved, sizeof(s_saved)) != sizeof(s_saved) || s_saved.version != MAP_VERSION) {
        s_saved.version = MAP_VERSION;
        memcpy(s_saved.map, DEFAULTS, sizeof(DEFAULTS));
    }
    for (int i = 0; i < MUSE_BTN_COUNT; i++) {
        muse_gpio_button_init_high(&s_btn[i].io, (gpio_num_t)PINS[i]);   /* pressed: high */
    }
    /* Actions run on the LVGL task (dispatch), so this one only watches the pins.
     * 3072 overflowed when it opened the apps itself (2026-11-19). */
    xTaskCreateWithCaps(button_task, "muse_btn", 4096, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

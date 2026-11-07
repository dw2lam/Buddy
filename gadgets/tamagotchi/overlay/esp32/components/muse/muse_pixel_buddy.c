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

#include "muse_pixel.h"

#include "buddy_avatar.h"
#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "muse_mem.h"
#include "muse_pixel_buddy.h"
#include "muse_settings.h"

/* The original pixel renderer, built under these names (CMakeLists.txt). */
uint32_t classic_pixel_accent(muse_mode_t mode);
void classic_pixel_render(const muse_pose_t *pose);
void classic_pixel_set_size(int px);
void classic_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1);

static buddy_avatar_t *s_av;
static int s_size = 320;
static bool s_classic;
static float s_last_t, s_last_happy;
static float s_dance_bpm, s_music_bpm;
static volatile uint32_t s_step_us;

static void *big(unsigned n) { return heap_caps_malloc(n, MUSE_BIG_CAPS); }

void muse_pixel_apply(void)
{
    int choice = muse_settings_avatar();
    s_classic = choice >= buddy_avatar_type_count();
    if (!s_av) {
        s_av = buddy_avatar_create(s_size, big, NULL);
    }
    if (s_av && !s_classic) {
        buddy_avatar_set_type(s_av, choice);
        int c = muse_settings_avatar_color();
        buddy_avatar_set_color(s_av, c ? bui_accent_color(c) : 0);
        buddy_avatar_set_motion(s_av, (buddy_av_motion_t)muse_settings_avatar_motion());
        buddy_avatar_set_skin(s_av, (buddy_av_skin_t)muse_settings_avatar_skin());
        s_dance_bpm = muse_settings_avatar_dance() ? 118 : 0;
        buddy_avatar_dance(s_av, s_music_bpm > 0 ? s_music_bpm : s_dance_bpm);
    }
}

void muse_pixel_music(float bpm, float level)
{
    s_music_bpm = bpm;
    if (s_av) {
        buddy_avatar_dance(s_av, bpm > 0 ? bpm : s_dance_bpm);
        if (bpm > 0) {
            buddy_avatar_set_level(s_av, level);
        }
    }
}

bool muse_pixel_smooth(void) { return !s_classic && s_av; }

void muse_pixel_bbox(int *x0, int *y0, int *x1, int *y1) { buddy_avatar_bbox(s_av, x0, y0, x1, y1); }

uint32_t muse_pixel_accent(muse_mode_t mode)
{
    if (s_classic) {
        return classic_pixel_accent(mode);
    }
    const bui_theme_t *t = bui_theme();
    switch (mode) {
    case MUSE_MODE_LISTENING: return t->green;
    case MUSE_MODE_THINKING: return t->orange;
    case MUSE_MODE_SPEAKING: return t->blue;
    case MUSE_MODE_ERROR: return t->red;
    case MUSE_MODE_OFF: return t->secondary_label;
    default: return bui_accent();
    }
}

void muse_pixel_render(const muse_pose_t *pose)
{
    if (!s_av) {
        muse_pixel_apply();
    }
    if (s_classic || !s_av) {
        classic_pixel_render(pose);
        return;
    }
    static const buddy_av_state_t STATES[MUSE_MODE_COUNT] = {
        [MUSE_MODE_BOOT] = BUDDY_AV_IDLE, [MUSE_MODE_IDLE] = BUDDY_AV_IDLE,
        [MUSE_MODE_LISTENING] = BUDDY_AV_LISTENING, [MUSE_MODE_THINKING] = BUDDY_AV_THINKING,
        [MUSE_MODE_SPEAKING] = BUDDY_AV_SPEAKING, [MUSE_MODE_ERROR] = BUDDY_AV_ERROR,
        [MUSE_MODE_OFF] = BUDDY_AV_SLEEPING,
    };
    buddy_avatar_set_state(s_av, pose->working > 0 ? BUDDY_AV_WORKING : STATES[pose->mode]);
    if (s_music_bpm <= 0) {
        buddy_avatar_set_level(s_av, pose->level);
    }
    if (pose->happy > s_last_happy + 0.2f) {
        buddy_avatar_poke(s_av);
    }
    s_last_happy = pose->happy;
    float dt = pose->t - s_last_t;
    s_last_t = pose->t;
    int64_t t0 = esp_timer_get_time();
    buddy_avatar_step(s_av, dt > 0 ? dt : 0);
    s_step_us += (uint32_t)(esp_timer_get_time() - t0);
}

void muse_pixel_set_size(int px)
{
    s_size = px;
    classic_pixel_set_size(px);
    if (s_av) {
        buddy_avatar_set_size(s_av, px);
    }
}

static volatile uint32_t s_draw_us;

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    if (s_classic || !s_av) {
        classic_pixel_scale(dst, stride_px, x0, x1, y0, y1);
    } else {
        int64_t t0 = esp_timer_get_time();
        buddy_avatar_draw(s_av, dst, stride_px, x0, x1, y0, y1);
        s_draw_us += (uint32_t)(esp_timer_get_time() - t0);
    }
}

void muse_pixel_stats(uint32_t *draw_us, uint32_t *step_us)
{
    *draw_us = s_draw_us;
    *step_us = s_step_us;
    s_draw_us = s_step_us = 0;
}

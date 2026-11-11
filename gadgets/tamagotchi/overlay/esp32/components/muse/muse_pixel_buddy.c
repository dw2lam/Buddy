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
#include "buddy_imu.h"
#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>
#include "muse_mem.h"
#include "muse_pixel_buddy.h"
#include "muse_ui.h"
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
static float s_music_bpm;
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
        /* It dances to music only; resting it never does. */
        buddy_avatar_dance(s_av, muse_settings_avatar_dance() ? s_music_bpm : 0);
        if (!muse_settings_avatar_tilt()) {
            buddy_avatar_set_lean(s_av, 0, 0);
        }
    }
}

void muse_pixel_music(float bpm, float level)
{
    s_music_bpm = bpm;
    if (s_av) {
        buddy_avatar_dance(s_av, muse_settings_avatar_dance() ? bpm : 0);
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

/* Chip axes to the screen's: x right, y down. The chip reads the push that
 * holds it up, against gravity: standing upright it reads -1 g on chip X
 * (lying face up, -1 g on Z), so downhill is minus the reading. (Both signs
 * were +1 until 2026-11-10: on the board Roll rolled uphill.) */
#define IMU_X(a) (IMU_X_SIGN * (a)[IMU_X_AXIS])
#define IMU_Y(a) (IMU_Y_SIGN * (a)[IMU_Y_AXIS])
#define IMU_X_AXIS 1
#define IMU_X_SIGN -1
#define IMU_Y_AXIS 0
#define IMU_Y_SIGN -1

/* Tilt against the resting tilt, in g across the screen (tilt() keeps it). */
static float s_gx, s_gy;
static bool s_pet_asleep;

void muse_pixel_pet_asleep(bool asleep) { s_pet_asleep = asleep; }
void muse_pixel_express(int expr, float secs)
{
    if (s_av && !s_classic) buddy_avatar_express(s_av, (buddy_av_expr_t)expr, secs);
}
void muse_pixel_set_mood(int expr)
{
    if (s_av && !s_classic) buddy_avatar_set_mood(s_av, (buddy_av_expr_t)expr);
}
void muse_pixel_dizzy(void)
{
    if (s_av && !s_classic) buddy_avatar_shake(s_av);
}
void muse_pixel_set_poop(int n)
{
    if (s_av && !s_classic) buddy_avatar_set_poop(s_av, n);
}
void muse_pixel_poke(void)
{
    if (s_av && !s_classic) buddy_avatar_poke(s_av);
}
static int64_t s_roll_test_until;

void muse_pixel_roll_test(int secs) { s_roll_test_until = esp_timer_get_time() + (int64_t)secs * 1000000; }
static bool s_shaken;

/* It answers a change of tilt, then settles back level over a few seconds,
 * so however the board is propped or cased, resting reads as upright. */
static void tilt(float dt)
{
    static float base_x, base_y;
    static uint32_t shakes;
    static bool primed;
    if (!buddy_imu_ready() || !muse_settings_avatar_tilt()) {
        return;
    }
    float a[3];
    buddy_imu_accel(a);
    float x = IMU_X(a), y = IMU_Y(a);
    if (!primed) {
        /* Its first readings can be empty: rest only on a real one (about 1 g). */
        float g2 = a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
        if (g2 < 0.5f || g2 > 2.0f) return;
        base_x = x;
        base_y = y;
    }
    float k = 1 - expf(-dt / 5.0f);
    base_x += (x - base_x) * k;
    base_y += (y - base_y) * k;
    float dx = x - base_x, dy = y - base_y;
    s_gx = dx;
    s_gy = dy;
    if (esp_timer_get_time() < s_roll_test_until) {
        /* Bench (roll.test): downhill swings round, so it circles the rim. */
        float t = (float)esp_timer_get_time() / 1e6f;
        s_gx = 0.35f * cosf(t * 2.2f);
        s_gy = 0.35f * sinf(t * 2.2f);
    }
    /* A small dead zone keeps a desk's wobble and a resting hand from showing. */
    dx = fabsf(dx) < 0.04f ? 0 : dx - copysignf(0.04f, dx);
    dy = fabsf(dy) < 0.04f ? 0 : dy - copysignf(0.04f, dy);
    buddy_avatar_set_lean(s_av, dx * 2.0f, dy * 2.0f);
    uint32_t n = buddy_imu_shakes();
    if (primed && n != shakes) {
        buddy_avatar_shake(s_av);
        s_shaken = true;
    }
    shakes = n;
    primed = true;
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
    buddy_avatar_set_state(s_av, muse_ui_dim()           ? BUDDY_AV_SLEEPING   /* always on, dozing */
                                 : pose->working > 0 ? BUDDY_AV_WORKING
                                 : s_pet_asleep && pose->mode == MUSE_MODE_IDLE ? BUDDY_AV_SLEEPING   /* the pet's own sleep */
                                                     : STATES[pose->mode]);
    if (s_music_bpm <= 0) {
        buddy_avatar_set_level(s_av, pose->level);
    }
    if (pose->happy > s_last_happy + 0.2f) {
        buddy_avatar_poke(s_av);
    }
    s_last_happy = pose->happy;
    float dt = pose->t - s_last_t;
    tilt(dt > 0 ? dt : 0);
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
volatile bool muse_pixel_bench_nodraw;   /* bench: fill, not draw (timing the rest) */

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    if (s_classic || !s_av) {
        classic_pixel_scale(dst, stride_px, x0, x1, y0, y1);
    } else {
        int64_t t0 = esp_timer_get_time();
        if (muse_pixel_bench_nodraw) {
            for (int y = y0; y <= y1; y++) memset(dst + (y - y0) * stride_px, 0x18, (size_t)(x1 - x0 + 1) * 2);
        } else {
            buddy_avatar_draw(s_av, dst, stride_px, x0, x1, y0, y1);
        }
        s_draw_us += (uint32_t)(esp_timer_get_time() - t0);
    }
}

void muse_pixel_classic_preview(uint16_t *px, int size)
{
    classic_pixel_set_size(size);
    /* A few frames in, so its palette has faded up from black. */
    for (int i = 0; i < 40; i++) {
        muse_pose_t p = { .mode = MUSE_MODE_IDLE, .t = s_last_t + i * 0.05f };
        classic_pixel_render(&p);
    }
    classic_pixel_scale(px, size, 0, size - 1, 0, size - 1);
    classic_pixel_set_size(s_size);
}

void muse_pixel_stats(uint32_t *draw_us, uint32_t *step_us)
{
    *draw_us = s_draw_us;
    *step_us = s_step_us;
    s_draw_us = s_step_us = 0;
}

/*
 * Roll: Muse is a ball in a shallow bowl the size of the screen. Tilting the
 * board rolls it downhill; the bowl brings it back, and as the resting tilt
 * catches up (tilt(), a few seconds) it comes home to the middle. It knocks
 * against the screen's rim and turns as it rolls left and right.
 */
#define ROLL_G 2200.0f   /* px/s^2 for 1 g of tilt: 0.3 g reaches the rim */
#define ROLL_K 6.0f      /* the bowl: 1/s^2 */
#define ROLL_C 1.6f      /* rolling friction: 1/s */

void muse_pixel_roam(bool free, float bx, float by, float rmax, int *ox, int *oy)
{
    static float x, y, vx, vy;
    static int64_t last;
    int64_t now = esp_timer_get_time();
    float dt = last ? (float)(now - last) / 1e6f : 0;
    last = now;
    if (dt > 0.1f) dt = 0.1f;
    bool roll = free && s_av && !s_classic && muse_settings_avatar_tilt() == 2 && buddy_imu_ready();
    float g = roll ? ROLL_G : 0, k = roll ? ROLL_K : 40, c = roll ? ROLL_C : 12;   /* else home, briskly */
    if (roll && s_shaken) {
        /* Shaken: knocked about. */
        uint32_t r = (uint32_t)now * 2654435761u;
        vx += (float)((int)(r >> 16 & 0x3ff) - 512);
        vy += (float)((int)(r & 0x3ff) - 512);
    }
    s_shaken = false;
    if (rmax < 0) rmax = 0;
    float hit = 0;
    for (float left = dt; left > 0; left -= 0.004f) {
        float h = left < 0.004f ? left : 0.004f;
        vx += (g * s_gx - k * x - c * vx) * h;
        vy += (g * s_gy - k * y - c * vy) * h;
        x += vx * h;
        y += vy * h;
        /* The rim: where its body would leave the screen. */
        float px = bx + x, py = by + y, d = sqrtf(px * px + py * py);
        if (d > rmax && d > 0) {
            float nx = px / d, ny = py / d, vn = vx * nx + vy * ny;
            x = nx * rmax - bx;
            y = ny * rmax - by;
            if (vn > 0) {
                vx -= 1.45f * vn * nx;   /* back off it, slower */
                vy -= 1.45f * vn * ny;
                if (vn > hit) hit = vn;
            }
        }
    }
    if (!roll && fabsf(x) < 0.5f && fabsf(y) < 0.5f && fabsf(vx) + fabsf(vy) < 5) x = y = vx = vy = 0;
    if (s_av && !s_classic) {
        if (hit > 120) buddy_avatar_bump(s_av, hit / 900.0f);
        /* Rolled sideways by x, its own radius turning it a radian. */
        buddy_avatar_set_rolled(s_av, x / ((float)s_size * 0.32f));
    }
    *ox = (int)lroundf(x);
    *oy = (int)lroundf(y);
}

void muse_pixel_set_calm(bool calm)
{
    if (!s_av) muse_pixel_apply();
    if (s_av) buddy_avatar_set_calm(s_av, calm);
}

static void *fast_mem(unsigned n) { return heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }

bool muse_pixel_fast_tables(void)
{
    return s_av && buddy_avatar_move_tables(s_av, fast_mem, heap_caps_free);
}

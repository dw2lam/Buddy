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
#include <time.h>
#include "muse_clock.h"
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
static bool s_dotav;                 /* the Dot avatar is the one chosen */
static volatile bool s_dot_tapped;   /* a tap (UI task), taken by Dot's next frame */
static float s_last_t, s_last_happy;
static float s_music_bpm;
static volatile uint32_t s_step_us;

static void *big(unsigned n) { return heap_caps_malloc(n, MUSE_BIG_CAPS); }

void muse_pixel_apply(void)
{
    int choice = muse_settings_avatar();
    s_dotav = choice == muse_pixel_dot_avatar();
    s_classic = !s_dotav && choice >= buddy_avatar_type_count();
    if (!s_av) {
        s_av = buddy_avatar_create(s_size, big, NULL);
    }
    if (s_av && !s_classic) {
        buddy_avatar_set_type(s_av, s_dotav ? 0 : choice);   /* Dot keeps one for its moods, not drawn */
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

bool muse_pixel_dancing(void) { return s_music_bpm > 0 && muse_settings_avatar_dance(); }

#define RGB565(rgb) (uint16_t)((((rgb) >> 19 & 0x1f) << 11) | (((rgb) >> 10 & 0x3f) << 5) | ((rgb) >> 3 & 0x1f))
#define LCD_PAPER 0xb7c29a
#define LCD_INK 0x262b1f
#define LCD_GHOST 0xa6b18b   /* the faint shadow an LCD's dots cast on the paper */
#define LCD_CELL 12          /* screen pixels a dot of the matrix takes, gap included */
#define LCD_GAP 2
#define BLK_CELL 10          /* a cube's face, in screen pixels */

static int s_look;

/*
 * Dot: an avatar of its own (the last in the list), not a restyle. A little
 * round character drawn in white dots on black; a tap makes it hop and beam.
 * Its faces are dots
 * moved: eyes that blink and glance, a mouth, Zs when it sleeps, a tear, a
 * heart. All of it is worked out once a frame (dot_step) into a grid of
 * cells; drawing a pixel is then a lookup and a disc.
 */
#define DOT_PITCH 10      /* px from a dot to the next */
#define DOT_HALF 14       /* its grid: -14..14 cells each way (room to hop) */
#define DOT_SPAN (2 * DOT_HALF + 1)
#define DOT_PANEL_R2 196  /* cells (squared) from the middle a dot may light */
#define DOT_LIT 0xf2f2f2
#define DOT_BOX 150       /* the panel it lives in, px either side of the middle */
#define DOT_HOP_S 0.6f    /* a tap's hop */
#define DOT_JOY_S 1.6f    /* and its beam */

enum { DC_OFF, DC_DIM, DC_LIT };
static uint8_t s_dot_cell[DOT_SPAN][DOT_SPAN];   /* [row][col] */
static bool s_dot_dirty = true;
static float s_dot_tap_t = -100;
static float s_dot_hop_until, s_dot_last_happy;
static bool s_pet_asleep;
static uint8_t s_dot_cov[DOT_PITCH][DOT_PITCH];   /* a lit dot's coverage, 0..255 */

/* The character, 17 dots across: a round body, a sprout, two feet. */
static const char *const DOTM_ART[] = {
    "         #       ",
    "        #        ",
    "      #####      ",
    "    ##     ##    ",
    "   #         #   ",
    "  #           #  ",
    " #             # ",
    " #             # ",
    "#               #",
    "#               #",
    "#               #",
    "#               #",
    " #             # ",
    " #             # ",
    "  #           #  ",
    "   ##       ##   ",
    "     #######     ",
    "     ##   ##     ",
};
#define DOTM_ROWS ((int)(sizeof(DOTM_ART) / sizeof(DOTM_ART[0])))
#define DOTM_TOP 2    /* DOTM_ART's row 2 is the body's row 0 */

typedef struct { int8_t x, y; } dot_pt_t;
#define PTS(...) ((const dot_pt_t[]){ __VA_ARGS__ }), (int)(sizeof((const dot_pt_t[]){ __VA_ARGS__ }) / sizeof(dot_pt_t))

static int s_dot_ox, s_dot_oy;   /* the body's row 0, col 0 in panel cells */

static void dot_set(int x, int y, int v)
{
    int c = x + DOT_HALF, r = y + DOT_HALF;
    if (c < 0 || r < 0 || c >= DOT_SPAN || r >= DOT_SPAN) return;
    if (s_dot_cell[r][c] == DC_OFF) return;   /* off the panel */
    s_dot_cell[r][c] = (uint8_t)v;
}

/* Points in the body's own cells (col 0..16, row 0 the top of its head). */
static void dot_pts(const dot_pt_t *p, int n, int dx, int dy)
{
    for (int i = 0; i < n; i++) dot_set(s_dot_ox + p[i].x + dx, s_dot_oy + p[i].y + dy, DC_LIT);
}

static void dot_init(void)
{
    if (s_dot_cov[DOT_PITCH / 2][DOT_PITCH / 2]) return;
    const float r = 3.7f;   /* a dot's radius: 7 or so px of the 10 */
    for (int y = 0; y < DOT_PITCH; y++) {
        for (int x = 0; x < DOT_PITCH; x++) {
            float dx = x + 0.5f - DOT_PITCH / 2.0f, dy = y + 0.5f - DOT_PITCH / 2.0f;
            float c = r + 0.5f - sqrtf(dx * dx + dy * dy);
            s_dot_cov[y][x] = (uint8_t)(c <= 0 ? 0 : c >= 1 ? 255 : (int)(c * 255));
        }
    }
}

/* This frame's dots. Returns true if any changed. */
static bool dot_step(const muse_pose_t *pose)
{
    dot_init();
    uint8_t was[DOT_SPAN][DOT_SPAN];
    memcpy(was, s_dot_cell, sizeof(was));
    for (int r = 0; r < DOT_SPAN; r++) {
        for (int c = 0; c < DOT_SPAN; c++) {
            int x = c - DOT_HALF, y = r - DOT_HALF;
            s_dot_cell[r][c] = x * x + y * y <= DOT_PANEL_R2 ? DC_DIM : DC_OFF;
        }
    }
    float t = pose->t;
    if (pose->happy > s_dot_last_happy + 0.2f) s_dot_hop_until = t + 0.35f;   /* happy again: a little hop */
    s_dot_last_happy = pose->happy;
    if (s_dot_tapped) {   /* every tap, even while it's still beaming from the last */
        s_dot_tapped = false;
        s_dot_tap_t = t;
    }
    float since_tap = t - s_dot_tap_t;
    bool asleep = muse_ui_dim() || pose->mode == MUSE_MODE_OFF || (s_pet_asleep && pose->mode == MUSE_MODE_IDLE);
    int expr = s_av && !s_classic ? (int)buddy_avatar_expression(s_av) : BUDDY_EXPR_NONE;
    if (pose->mode != MUSE_MODE_IDLE) expr = BUDDY_EXPR_NONE;   /* a voice turn has its own faces */

    s_dot_ox = -8;
    /* A tap's hop: up three dots and down again on an arc, the sprout flicking. */
    int hop = since_tap >= 0 && since_tap < DOT_HOP_S ? (int)lroundf(3.0f * sinf(3.14159f * since_tap / DOT_HOP_S))
            : t < s_dot_hop_until ? 1 : 0;
    s_dot_oy = -7 - hop;
    /* The body, its sprout leaning one way then the other (quickly mid-hop). */
    bool lean = hop ? ((int)(t * 8) & 1) : ((int)(t / 1.6f) & 1);
    for (int r = 0; r < DOTM_ROWS; r++) {
        for (int c = 0; DOTM_ART[r][c]; c++) {
            if (DOTM_ART[r][c] != '#') continue;
            int cc = c;
            if (r == 0 && lean && !asleep) cc = 7;   /* the sprout's tip */
            dot_set(s_dot_ox + cc, s_dot_oy + r - DOTM_TOP, DC_LIT);
        }
    }

    /* Eyes (cols 5 and 11, rows 5..6) and mouth (row 9 on). */
    float blink_at = fmodf(t, 3.9f);
    bool blink = blink_at < 0.14f || (fmodf(t, 11.7f) > 0.3f && fmodf(t, 11.7f) < 0.42f);
    int glance = 0;
    float g = fmodf(t, 9.0f);
    if (g > 5.5f && g < 6.8f) glance = -1;
    else if (g > 7.2f && g < 8.2f) glance = 1;
    const int L = 5, R = 11, EY = 5, MY = 9;
    #define EYES_OPEN(dx, dy) dot_pts(PTS({ L, EY }, { L, EY + 1 }, { R, EY }, { R, EY + 1 }), dx, dy)
    #define EYES_SHUT() dot_pts(PTS({ L - 1, EY + 1 }, { L, EY + 1 }, { L + 1, EY + 1 }, { R - 1, EY + 1 }, { R, EY + 1 }, { R + 1, EY + 1 }), 0, 0)
    #define EYES_HAPPY() dot_pts(PTS({ L - 1, EY + 1 }, { L, EY }, { L + 1, EY + 1 }, { R - 1, EY + 1 }, { R, EY }, { R + 1, EY + 1 }), 0, 0)
    #define EYES_WIDE() dot_pts(PTS({ L, EY }, { L + 1, EY }, { L, EY + 1 }, { L + 1, EY + 1 }, { R - 1, EY }, { R, EY }, { R - 1, EY + 1 }, { R, EY + 1 }), 0, 0)
    #define MOUTH_DOT() dot_pts(PTS({ 8, MY }), 0, 0)
    #define MOUTH_FLAT() dot_pts(PTS({ 7, MY + 1 }, { 8, MY + 1 }, { 9, MY + 1 }), 0, 0)
    #define MOUTH_SMILE() dot_pts(PTS({ 6, MY }, { 7, MY + 1 }, { 8, MY + 1 }, { 9, MY + 1 }, { 10, MY }), 0, 0)
    #define MOUTH_O() dot_pts(PTS({ 8, MY }, { 7, MY + 1 }, { 9, MY + 1 }, { 8, MY + 2 }), 0, 0)
    int phase2 = (int)(t * 4) & 1;
    /* Where a Z or a heart floats, in the body's cells: by its head on the
     * right, then up and in (the room the panel leaves there). */
    #define DOT_FLOAT_X(i) ((i) ? 12 : 15)
    #define DOT_FLOAT_Y(i) ((i) ? -2 : 1)
    if (asleep) {
        EYES_SHUT();
        MOUTH_DOT();
        /* A Z by its head, then higher, then gone a moment. */
        int z = (int)(fmodf(t, 3.0f) / 1.0f);
        if (z < 2) dot_pts(PTS({ 0, 0 }, { 1, 0 }, { 2, 0 }, { 1, 1 }, { 0, 2 }, { 1, 2 }, { 2, 2 }), DOT_FLOAT_X(z), DOT_FLOAT_Y(z));
    } else if (pose->mode == MUSE_MODE_LISTENING) {
        EYES_WIDE();
        MOUTH_DOT();
    } else if (pose->mode == MUSE_MODE_THINKING) {
        EYES_OPEN(1, -1);   /* looking up and away */
        MOUTH_FLAT();
        int k = (int)(t * 3) % 3;   /* a dot walking along over its head */
        dot_pts(PTS({ 6 + 2 * k, -3 }), 0, 0);
    } else if (pose->mode == MUSE_MODE_SPEAKING) {
        if (blink) EYES_SHUT(); else EYES_OPEN(0, 0);
        if (pose->level > 0.35f) MOUTH_O();
        else if (pose->level > 0.1f) MOUTH_FLAT();
        else MOUTH_DOT();
    } else if (pose->mode == MUSE_MODE_ERROR) {
        dot_pts(PTS({ L - 1, EY - 1 }, { L + 1, EY - 1 }, { L, EY }, { L - 1, EY + 1 }, { L + 1, EY + 1 },
                    { R - 1, EY - 1 }, { R + 1, EY - 1 }, { R, EY }, { R - 1, EY + 1 }, { R + 1, EY + 1 }), 0, 0);
        MOUTH_FLAT();
    } else if (since_tap >= 0 && since_tap < DOT_JOY_S && expr != BUDDY_EXPR_SICK && expr != BUDDY_EXPR_EATING) {
        EYES_HAPPY();   /* tapped: it beams */
        MOUTH_SMILE();
    } else {
        switch (expr) {
        case BUDDY_EXPR_HAPPY:
        case BUDDY_EXPR_LOVE:
            EYES_HAPPY();
            MOUTH_SMILE();
            if (expr == BUDDY_EXPR_LOVE) {
                /* A heart rising by its head. */
                int k = (int)(fmodf(t, 1.6f) / 0.8f);
                dot_pts(PTS({ 0, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 }, { 1, 2 }), DOT_FLOAT_X(k), DOT_FLOAT_Y(k));
            }
            break;
        case BUDDY_EXPR_SURPRISED:
            EYES_WIDE();
            MOUTH_O();
            break;
        case BUDDY_EXPR_SCARED:
            EYES_WIDE();
            dot_pts(PTS({ 6, MY + 1 }, { 7, MY }, { 8, MY + 1 }, { 9, MY }, { 10, MY + 1 }), 0, phase2);
            dot_pts(PTS({ 14, 2 }), 0, (int)(t * 2) % 2);   /* a bead of sweat */
            break;
        case BUDDY_EXPR_SAD: {
            dot_pts(PTS({ L, EY + 1 }, { R, EY + 1 }, { L + 1, EY - 1 }, { R - 1, EY - 1 }), 0, 0);
            dot_pts(PTS({ 6, MY + 2 }, { 7, MY + 1 }, { 8, MY + 1 }, { 9, MY + 1 }, { 10, MY + 2 }), 0, 0);
            int tear = (int)(t * 3) % 4;   /* a tear running down */
            dot_pts(PTS({ L, EY + 3 + tear }), 0, 0);
            break;
        }
        case BUDDY_EXPR_SICK:
            dot_pts(PTS({ L - 1, EY - 1 }, { L + 1, EY - 1 }, { L, EY }, { L - 1, EY + 1 }, { L + 1, EY + 1 },
                        { R - 1, EY - 1 }, { R + 1, EY - 1 }, { R, EY }, { R - 1, EY + 1 }, { R + 1, EY + 1 }), 0, 0);
            dot_pts(PTS({ 6, MY + 1 }, { 7, MY + 2 }, { 8, MY + 1 }, { 9, MY + 2 }, { 10, MY + 1 }), 0, 0);
            dot_pts(PTS({ 14, 2 }), 0, 0);
            break;
        case BUDDY_EXPR_SLEEPY:
            dot_pts(PTS({ L - 1, EY + 1 }, { L, EY + 1 }, { L + 1, EY + 1 }, { L, EY + 2 },
                        { R - 1, EY + 1 }, { R, EY + 1 }, { R + 1, EY + 1 }, { R, EY + 2 }), 0, 0);
            MOUTH_DOT();
            break;
        case BUDDY_EXPR_BORED:
            dot_pts(PTS({ L, EY + 1 }, { L + 1, EY + 1 }, { R, EY + 1 }, { R + 1, EY + 1 }), 1, 0);
            MOUTH_FLAT();
            break;
        case BUDDY_EXPR_EATING:
            EYES_HAPPY();
            if (phase2) dot_pts(PTS({ 7, MY }, { 8, MY }, { 9, MY }, { 7, MY + 1 }, { 8, MY + 1 }, { 9, MY + 1 }), 0, 0);
            else MOUTH_FLAT();
            break;
        case BUDDY_EXPR_YAWN:
            EYES_SHUT();
            dot_pts(PTS({ 7, MY }, { 8, MY }, { 9, MY }, { 6, MY + 1 }, { 10, MY + 1 }, { 7, MY + 2 }, { 8, MY + 2 }, { 9, MY + 2 }), 0, 0);
            break;
        default:
            if (blink) EYES_SHUT(); else EYES_OPEN(glance, 0);
            MOUTH_DOT();
            break;
        }
    }
    #undef EYES_OPEN
    #undef EYES_SHUT
    #undef EYES_HAPPY
    #undef EYES_WIDE
    #undef MOUTH_DOT
    #undef MOUTH_FLAT
    #undef MOUTH_SMILE
    #undef MOUTH_O
    #undef DOT_FLOAT_X
    #undef DOT_FLOAT_Y

    return memcmp(was, s_dot_cell, sizeof(was)) != 0;
}

static inline uint16_t dot565(uint32_t rgb, int k)   /* rgb at k/255 over black */
{
    int r = (int)(rgb >> 16 & 0xff) * k / 255, g = (int)(rgb >> 8 & 0xff) * k / 255, b = (int)(rgb & 0xff) * k / 255;
    return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

static void dot_draw(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    int mid = s_size / 2;
    const int span = DOT_SPAN * DOT_PITCH, off = DOT_HALF * DOT_PITCH + DOT_PITCH / 2;
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = dst + (y - y0) * stride_px;
        int dy = y - mid, gy = dy + off;
        bool in_rows = gy >= 0 && gy < span;
        const uint8_t *cells = in_rows ? s_dot_cell[gy / DOT_PITCH] : NULL;
        const uint8_t *cov = in_rows ? s_dot_cov[gy % DOT_PITCH] : NULL;
        for (int x = x0; x <= x1; x++) {
            int dx = x - mid, gx = dx + off;
            uint16_t c = 0;
            uint8_t v = in_rows && gx >= 0 && gx < span ? cells[gx / DOT_PITCH] : DC_OFF;
            if (v == DC_LIT) {   /* only lit dots: the panel just bounds where they go */
                c = dot565(DOT_LIT, cov[gx % DOT_PITCH]);
            }
            row[x - x0] = c;
        }
    }
}

void muse_pixel_hit_bbox(int *x0, int *y0, int *x1, int *y1)
{
    if (s_dotav) {
        /* Where Dot is, still or not (its drawing box shrinks to a speck when nothing moved). */
        int m = s_size / 2;
        *x0 = *y0 = m - DOT_BOX < 0 ? 0 : m - DOT_BOX;
        *x1 = *y1 = m + DOT_BOX > s_size - 1 ? s_size - 1 : m + DOT_BOX;
        return;
    }
    muse_pixel_bbox(x0, y0, x1, y1);
}

void muse_pixel_bbox(int *x0, int *y0, int *x1, int *y1)
{
    if (s_dotav) {
        /* All of it when a dot changed this frame, else a speck: nothing to redraw. */
        int m = s_size / 2, h = s_dot_dirty ? DOT_BOX : 1;
        *x0 = m - h < 0 ? 0 : m - h;
        *y0 = *x0;
        *x1 = m + h > s_size - 1 ? s_size - 1 : m + h;
        *y1 = *x1;
        return;
    }
    buddy_avatar_bbox(s_av, x0, y0, x1, y1);
    if (s_look == MUSE_LOOK_LCD || s_look == MUSE_LOOK_BLOCKS) {
        /* Whole cells, and the LCD's shadows. */
        int c = s_look == MUSE_LOOK_LCD ? LCD_CELL : BLK_CELL;
        *x0 = *x0 / c * c - c;
        *y0 = *y0 / c * c - c;
        *x1 = *x1 / c * c + 2 * c;
        *y1 = *y1 / c * c + 2 * c;
        if (*x0 < 0) *x0 = 0;
        if (*y0 < 0) *y0 = 0;
        if (*x1 > s_size - 1) *x1 = s_size - 1;
        if (*y1 > s_size - 1) *y1 = s_size - 1;
    } else if (s_look == MUSE_LOOK_STREAK) {
        /* Its trails, behind it to the left. */
        *x0 = *x0 > 96 ? *x0 - 96 : 0;
    }
}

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
void muse_pixel_dot_tap(void) { s_dot_tapped = true; }

int muse_pixel_dot_avatar(void) { return buddy_avatar_type_count() + 1; }   /* after the stock Muse */

void muse_pixel_dot_preview(uint16_t *px, int size)
{
    /* Its idle face, each cell drawn as a dot at the preview's scale. */
    muse_pose_t p = { .mode = MUSE_MODE_IDLE, .t = 0.5f };
    float t_tap = s_dot_tap_t;
    s_dot_tap_t = -100;
    dot_step(&p);
    s_dot_tap_t = t_tap;
    memset(px, 0, (size_t)size * size * 2);
    float pitch = (float)size * 0.8f / DOT_SPAN, r = pitch * 0.36f, o = (size - pitch * DOT_SPAN) / 2;
    for (int rr = 0; rr < DOT_SPAN; rr++)
        for (int cc = 0; cc < DOT_SPAN; cc++) {
            if (s_dot_cell[rr][cc] != DC_LIT) continue;
            float cx = o + (cc + 0.5f) * pitch, cy = o + (rr + 0.5f) * pitch;
            for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
                for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
                    if (x < 0 || y < 0 || x >= size || y >= size) continue;
                    float k = r + 0.5f - sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
                    if (k > 0) px[y * size + x] = dot565(DOT_LIT, k >= 1 ? 255 : (int)(k * 255));
                }
        }
    s_dot_dirty = true;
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
    if (s_dotav) s_dot_dirty = dot_step(pose);
    else s_dot_tapped = false;   /* a tap only means something to Dot */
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

static void draw_raw(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    if (s_classic || !s_av) {
        classic_pixel_scale(dst, stride_px, x0, x1, y0, y1);
    } else if (muse_pixel_bench_nodraw) {
        for (int y = y0; y <= y1; y++) memset(dst + (y - y0) * stride_px, 0x18, (size_t)(x1 - x0 + 1) * 2);
    } else {
        buddy_avatar_draw(s_av, dst, stride_px, x0, x1, y0, y1);
    }
}

/* ---- Retro looks ---- */

void muse_pixel_set_look(int look) { s_look = look; }
int muse_pixel_look(void) { return s_look; }


static uint32_t s_bg;

void muse_pixel_set_bg(uint32_t rgb) { s_bg = rgb; }
uint16_t muse_pixel_bg565(void) { return s_look == MUSE_LOOK_NONE || s_look == MUSE_LOOK_PHOSPHOR ? 0 : RGB565(s_bg); }

static inline int lum565(uint16_t c)
{
    int r = (c >> 11 & 0x1f) << 3, g = (c >> 5 & 0x3f) << 2, b = (c & 0x1f) << 3;
    return (77 * r + 150 * g + 29 * b) >> 8;
}

/* Phosphor: brightness to a green ramp, every third row a dark scanline. */
static void phosphor(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    static uint16_t ramp[64], dim[64];
    if (!ramp[63]) {
        for (int i = 0; i < 64; i++) {
            float v = (float)i / 63.0f, k = powf(v, 0.8f);
            /* Dark green to the tube's green, a touch of white at the top. */
            int r = (int)(0x08 + k * (0x30 - 0x08) + (v > 0.85f ? (v - 0.85f) / 0.15f * 0x60 : 0));
            int g = (int)(0x14 + k * (0xff - 0x14));
            int b = (int)(0x0a + k * (0x7a - 0x0a) + (v > 0.85f ? (v - 0.85f) / 0.15f * 0x40 : 0));
            if (i == 0) r = g = b = 0;
            ramp[i] = RGB565((uint32_t)(r << 16 | g << 8 | b));
            dim[i] = RGB565((uint32_t)((r * 5 / 10) << 16 | (g * 5 / 10) << 8 | (b * 5 / 10)));
        }
    }
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = dst + (y - y0) * stride_px;
        const uint16_t *lut = y % 3 == 2 ? dim : ramp;
        for (int x = 0; x <= x1 - x0; x++) {
            uint16_t c = row[x];
            row[x] = c ? lut[lum565(c) >> 2] : 0;
        }
    }
}

/*
 * LCD: Muse sampled once a dot (its middle) and drawn as a pocket pet's
 * sprite: its outline and its eyes and mouth in ink, its body left as paper,
 * each lit dot casting a faint shadow a few pixels down and right. The
 * samples go in buffers of the call's own: two draw units can be in here at
 * once.
 */
enum { DOT_NONE, DOT_BODY, DOT_MARK };   /* nothing, its body, a dark mark on it */

static inline uint8_t dot_class(uint16_t c)
{
    int l = lum565(c);
    return l < 8 ? DOT_NONE : l < 40 ? DOT_MARK : DOT_BODY;
}

static void lcd(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    const int C = LCD_CELL, D = LCD_CELL - LCD_GAP, SH = 3;
    uint16_t paper = RGB565(s_bg), ink = RGB565(LCD_INK), ghost = RGB565(LCD_GHOST);
    /* The call's dots, one more round them for the shadows, and one more
     * again for telling an edge. */
    int cx0 = x0 / C - 1, cx1 = x1 / C, cy0 = y0 / C - 1, cy1 = y1 / C;
    int ncx = cx1 - cx0 + 1, ncy = cy1 - cy0 + 1;
    int gx0 = cx0 - 1, gy0 = cy0 - 1, gnx = ncx + 2, gny = ncy + 2;
    int rw = gnx * C;
    uint8_t *cls = heap_caps_malloc((size_t)(gnx * gny + ncx * ncy), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint16_t *line = heap_caps_malloc((size_t)rw * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!cls || !line) {
        heap_caps_free(cls);
        heap_caps_free(line);
        for (int y = y0; y <= y1; y++)
            for (int x = 0; x <= x1 - x0; x++) dst[(y - y0) * stride_px + x] = paper;
        return;
    }
    uint8_t *lit = cls + gnx * gny;
    int lim = s_size - 1;
    for (int j = 0; j < gny; j++) {
        uint8_t *c = cls + j * gnx;
        int sy = (gy0 + j) * C + D / 2;
        memset(c, DOT_NONE, (size_t)gnx);
        if (sy < 0 || sy > lim) continue;
        int sx0 = gx0 * C < 0 ? 0 : gx0 * C, sx1 = (gx0 + gnx) * C - 1;
        if (sx1 > lim) sx1 = lim;
        if (sx0 > sx1) continue;
        memset(line, 0, (size_t)rw * 2);   /* the avatar draws only what it covers */
        draw_raw(line, rw, sx0, sx1, sy, sy);
        for (int i = 0; i < gnx; i++) {
            int sx = (gx0 + i) * C + D / 2;
            if (sx >= sx0 && sx <= sx1) c[i] = dot_class(line[sx - sx0]);
        }
    }
    for (int j = 0; j < ncy; j++) {
        for (int i = 0; i < ncx; i++) {
            const uint8_t *c = cls + (j + 1) * gnx + (i + 1);
            /* An edge: body with nothing beside it, corners counted, so the
             * outline closes round a curve. */
            bool edge = false;
            for (int dy = -1; dy <= 1 && !edge; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (c[dy * gnx + dx] == DOT_NONE) { edge = true; break; }
            lit[j * ncx + i] = *c == DOT_MARK || (*c == DOT_BODY && edge);
        }
    }
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = dst + (y - y0) * stride_px;
        int cy = y / C - cy0, iy = y % C;
        int gy = y - SH, gcy = gy >= 0 ? gy / C - cy0 : -1, giy = gy >= 0 ? gy % C : C;
        for (int x = x0; x <= x1; x++) {
            int cx = x / C - cx0, ix = x % C;
            uint16_t c = paper;
            if (iy < D && ix < D && lit[cy * ncx + cx]) {
                c = ink;
            } else if (giy < D && x >= SH) {
                int gx = x - SH, gcx = gx / C - cx0;
                if (gx % C < D && gcy >= 0 && gcx >= 0 && lit[gcy * ncx + gcx]) c = ghost;
            }
            row[x - x0] = c;
        }
    }
    heap_caps_free(cls);
    heap_caps_free(line);
}

/*
 * Blocks: Muse sampled once a cell and each cell drawn as a cube's face in
 * that colour: a lit edge top and left, a shaded one bottom and right, and a
 * grain that varies a little from cube to cube. The sky behind.
 */
static inline uint16_t shade565(uint16_t c, int k)   /* k/256, may brighten */
{
    int r = (c >> 11 & 0x1f) * k >> 8, g = (c >> 5 & 0x3f) * k >> 8, b = (c & 0x1f) * k >> 8;
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return (uint16_t)(r << 11 | g << 5 | b);
}

static void blocks(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    const int C = BLK_CELL;
    uint16_t sky = RGB565(s_bg);
    int cx0 = x0 / C, cx1 = x1 / C, cy0 = y0 / C, cy1 = y1 / C;
    int ncx = cx1 - cx0 + 1, ncy = cy1 - cy0 + 1, rw = ncx * C;
    uint16_t *cell = heap_caps_malloc((size_t)(ncx * ncy + rw) * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!cell) {
        for (int y = y0; y <= y1; y++)
            for (int x = 0; x <= x1 - x0; x++) dst[(y - y0) * stride_px + x] = sky;
        return;
    }
    uint16_t *line = cell + ncx * ncy;
    int lim = s_size - 1;
    for (int j = 0; j < ncy; j++) {
        uint16_t *c = cell + j * ncx;
        int sy = (cy0 + j) * C + C / 2;
        for (int i = 0; i < ncx; i++) c[i] = 0;
        if (sy > lim) continue;
        int sx0 = cx0 * C, sx1 = sx0 + rw - 1;
        if (sx1 > lim) sx1 = lim;
        memset(line, 0, (size_t)rw * 2);
        draw_raw(line, rw, sx0, sx1, sy, sy);
        for (int i = 0; i < ncx; i++) {
            int sx = i * C + C / 2;
            if (sx0 + sx > sx1) continue;
            uint16_t v = line[sx];
            int l = lum565(v);
            if (l < 8) continue;   /* the sky */
            /* Darker marks (eyes, mouth) go darker still, so they read. */
            if (l < 40) v = shade565(v, 128);
            uint32_t h = (uint32_t)(cx0 + i) * 73856093u ^ (uint32_t)(cy0 + j) * 19349663u;
            c[i] = shade565(v, 236 + (int)(h >> 7 & 31));   /* the grain: 0.92..1.04 */
            if (!c[i]) c[i] = 1;
        }
    }
    for (int y = y0; y <= y1; y++) {
        uint16_t *row = dst + (y - y0) * stride_px;
        int j = y / C - cy0, iy = y % C;
        const uint16_t *c = cell + j * ncx;
        for (int x = x0; x <= x1; x++) {
            int i = x / C - cx0, ix = x % C;
            uint16_t v = c[i];
            if (!v) {
                row[x - x0] = sky;
            } else if (ix >= C - 2 || iy >= C - 2) {
                row[x - x0] = shade565(v, 150);   /* the shaded edge */
            } else if (ix < 2 || iy < 2) {
                row[x - x0] = shade565(v, 330);   /* the lit one */
            } else {
                row[x - x0] = v;
            }
        }
    }
    heap_caps_free(cell);
}

/*
 * Streak: Muse going right at speed, its colours trailing off to the left in
 * lines, neon-tinted, cyan and pink by turns. Each row from the right: the
 * last colour of Muse seen, fading a pixel at a time.
 */
static volatile int s_streak = 236;

void muse_pixel_set_streak(int k) { s_streak = k < 0 ? 0 : k > 252 ? 252 : k; }

static void streak(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    int k = s_streak;
    if (!k) return;
    for (int y = y0; y <= y1; y++) {
        if (y % 6 >= 3) continue;   /* lines, not a smear */
        bool pink = (y / 6) & 1;
        int tr = pink ? 0xff : 0x18, tg = pink ? 0x2d : 0xe0, tb = pink ? 0x7a : 0xff;
        uint16_t *row = dst + (y - y0) * stride_px;
        int cr = 0, cg = 0, cb = 0, f = 0;
        for (int x = x1 - x0; x >= 0; x--) {
            uint16_t c = row[x];
            if (c) {
                cr = (c >> 11 & 0x1f) << 3;
                cg = (c >> 5 & 0x3f) << 2;
                cb = (c & 0x1f) << 3;
                f = 256;
                continue;
            }
            if (f < 8) continue;
            f = f * k >> 8;
            int r = (cr + tr) * f >> 9, g = (cg + tg) * f >> 9, b = (cb + tb) * f >> 9;
            row[x] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
        }
    }
}

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    int64_t t0 = esp_timer_get_time();
    if (s_dotav) {
        dot_draw(dst, stride_px, x0, x1, y0, y1);
    } else if (s_look == MUSE_LOOK_LCD) {
        lcd(dst, stride_px, x0, x1, y0, y1);
    } else if (s_look == MUSE_LOOK_BLOCKS) {
        blocks(dst, stride_px, x0, x1, y0, y1);
    } else {
        draw_raw(dst, stride_px, x0, x1, y0, y1);
        if (s_look == MUSE_LOOK_PHOSPHOR) phosphor(dst, stride_px, x0, x1, y0, y1);
        else if (s_look == MUSE_LOOK_STREAK) streak(dst, stride_px, x0, x1, y0, y1);
    }
    s_draw_us += (uint32_t)(esp_timer_get_time() - t0);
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

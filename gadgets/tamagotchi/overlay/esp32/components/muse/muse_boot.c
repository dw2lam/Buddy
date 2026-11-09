/*
 * Starting up: black, and the twelve-spoke spinner a phone shows while it
 * boots, until Muse is up (out of its boot state; at least 1.5 s, at most 6),
 * then it fades into the face. The spokes are lines that only change their
 * opacity, a small area a frame.
 */
#include "muse_boot.h"

#include <math.h>

#include "esp_timer.h"
#include "lvgl.h"
#include "muse_state.h"

#define SPOKES 12
#define R_IN 15
#define R_OUT 30
#define STEP_MS 83          /* a turn a second */
#define MIN_MS 1500
#define MAX_MS 6000
#define FADE_MS 350

static lv_obj_t *s_cover, *s_spoke[SPOKES];
static lv_point_precise_t s_pts[SPOKES][2];
static lv_timer_t *s_timer;
static int64_t s_t0;
static int s_step;

static void cover_opa(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }

static void faded(lv_anim_t *a)
{
    (void)a;
    lv_obj_delete(s_cover);
    s_cover = NULL;
}

static void on_step(lv_timer_t *t)
{
    s_step = (s_step + 1) % SPOKES;
    for (int i = 0; i < SPOKES; i++) {
        /* The lit spoke leads, the ones behind it trail off. */
        int age = (s_step - i + SPOKES) % SPOKES;
        lv_obj_set_style_line_opa(s_spoke[i], (lv_opa_t)(255 - age * 200 / (SPOKES - 1)), 0);
    }
    int ms = (int)((esp_timer_get_time() - s_t0) / 1000);
    if (ms < MIN_MS || (ms < MAX_MS && muse_state_mode(NULL) == MUSE_MODE_BOOT)) return;
    lv_timer_delete(t);
    s_timer = NULL;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_cover);
    lv_anim_set_exec_cb(&a, cover_opa);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&a, FADE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_completed_cb(&a, faded);
    lv_anim_start(&a);
}

void muse_boot_spinner_start(void)
{
    if (s_cover) return;
    s_t0 = esp_timer_get_time();
    s_cover = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_cover);
    lv_obj_set_size(s_cover, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_cover, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_cover, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_cover, LV_OBJ_FLAG_CLICKABLE);   /* nothing under it takes a tap yet */
    int c = R_OUT + 4;
    lv_obj_t *box = lv_obj_create(s_cover);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 2 * c, 2 * c);
    lv_obj_center(box);
    for (int i = 0; i < SPOKES; i++) {
        float a = (float)i * 2.0f * (float)M_PI / SPOKES - (float)M_PI / 2;
        s_pts[i][0] = (lv_point_precise_t){ c + R_IN * cosf(a), c + R_IN * sinf(a) };
        s_pts[i][1] = (lv_point_precise_t){ c + R_OUT * cosf(a), c + R_OUT * sinf(a) };
        lv_obj_t *l = s_spoke[i] = lv_line_create(box);
        lv_line_set_points(l, s_pts[i], 2);
        lv_obj_set_style_line_width(l, 6, 0);
        lv_obj_set_style_line_rounded(l, true, 0);
        lv_obj_set_style_line_color(l, lv_color_hex(0xd1d1d6), 0);
        lv_obj_set_style_line_opa(l, LV_OPA_20, 0);
    }
    s_timer = lv_timer_create(on_step, STEP_MS, NULL);
}

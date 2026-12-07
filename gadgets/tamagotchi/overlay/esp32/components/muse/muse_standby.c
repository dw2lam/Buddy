/*
 * Standby: a nightstand clock, as an iPhone's StandBy or a watch's Nightstand.
 * Swipe left on Muse for Care, and left once more for it: a big light time
 * over the whole screen, the date small above it, and under it the weather
 * now and, on the charger, the battery, with the face's soft green ring round
 * the rim as far as it's charged. Swipe right goes back to Care.
 *
 * Mostly black, as an OLED likes for hours on end, and redrawn once a minute,
 * the clock nudged a few pixels each time so nothing stays lit in one place
 * all night. A tap turns the night look on or off: the time and date in a deep
 * red, nothing else lit.
 *
 * Frugal: the screen gets a frame only when something on it changes (the
 * minute, the weather, the charge), and a few seconds after the last touch it
 * rests: the face's tick drops to 4 a second, LVGL looks for changes 10 times
 * a second and for a finger 20, and (off the Mac's USB) the CPU drops to the
 * crystal clock and light-sleeps in between (muse_input.c update_power). A
 * touch wakes it all at once.
 *
 * A display mode, not a page: on USB power the screen doesn't sleep under it
 * (muse_input.c asks muse_standby_keeps_awake). On battery it sleeps as ever,
 * and with Always on it dozes as this clock, dimmed, rather than the face's
 * always-on style. A voice turn, the face or apps (the case's buttons), the
 * face editor or an app close it, to the face. Muse isn't drawn behind it.
 */
#include "muse_standby.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "buddy_ui.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_board.h"
#include "muse_charge.h"
#include "muse_clock.h"
#include "muse_drawer.h"
#include "muse_face_edit.h"
#include "muse_input.h"
#include "muse_pet.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_weather.h"
#include "src/misc/lv_timer_private.h"   /* the timers' periods, to put back */

static const char *TAG = "muse_standby";

#define OPEN_MS 320
#define CLOSE_MS 240
#define SLIDE_PX 56            /* the clock comes in from the right, as the next page would */
#define DATE_Y 118             /* tops on the 466 px circle: the date, the time, the line under it */
#define TIME_Y 156
#define INFO_Y 300
#define TIME_MAX_W 408         /* the time's widest: "10:08" in 12-hour */
#define GREEN 0x30d158
#define RING_OPA 150           /* the charging ring, softer than the face's: it's on all night */
#define NIGHT_TIME 0xb8261b    /* the night look: a deep red, nothing else lit */
#define NIGHT_DATE 0x7a1a12

/* Where the clock sits, minute by minute: a few pixels round its place. */
static const int8_t SHIFT[][2] = { { 0, 0 }, { 3, 2 }, { -2, 4 }, { -4, -1 }, { 1, -4 }, { 4, -2 }, { -3, 3 }, { 2, 1 } };
#define SHIFTS ((int)(sizeof(SHIFT) / sizeof(SHIFT[0])))

static lv_obj_t *s_layer, *s_ring, *s_box, *s_date, *s_time, *s_info, *s_wx, *s_wx_icon, *s_wx_temp, *s_batt,
    *s_bolt, *s_pct;
static volatile bool s_open;
static volatile bool s_asleep_clock;   /* up because the screen went to sleep (Settings > Display) */
static bool s_night;
static float s_p;              /* 0 hidden .. 1 shown */
static int s_shift, s_look = -1, s_ring_pct = -1;
static char s_shown[16];
static int64_t s_next;

/* Resting: untouched for a while, nothing moving. */
#define REST_AFTER_US (3 * 1000000)
#define REST_REFR_MS 100       /* LVGL looks for changes to draw */
#define REST_TOUCH_MS 50       /* and for a finger */
#define MAX_POINTERS 4
static volatile bool s_resting;
static bool s_finger;
static int64_t s_touched;
static uint32_t s_refr_period;                 /* what they were, to put back */
static lv_indev_t *s_ptr[MAX_POINTERS];
static uint32_t s_ptr_period[MAX_POINTERS];
static int s_nptr;

static void pace(bool rest)
{
    if (rest == s_resting) return;
    s_resting = rest;
    lv_display_t *d = lv_display_get_default();
    lv_timer_t *t = d ? lv_display_get_refr_timer(d) : NULL;
    if (t) {
        if (rest) s_refr_period = t->period;
        lv_timer_set_period(t, rest ? REST_REFR_MS : (s_refr_period ? s_refr_period : LV_DEF_REFR_PERIOD));
    }
    if (rest) {
        s_nptr = 0;
        for (lv_indev_t *in = lv_indev_get_next(NULL); in && s_nptr < MAX_POINTERS; in = lv_indev_get_next(in)) {
            lv_timer_t *rt = lv_indev_get_read_timer(in);
            if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER || !rt) continue;
            s_ptr[s_nptr] = in;
            s_ptr_period[s_nptr++] = rt->period;
            lv_timer_set_period(rt, REST_TOUCH_MS);
        }
    } else {
        for (int i = 0; i < s_nptr; i++) {
            lv_timer_t *rt = lv_indev_get_read_timer(s_ptr[i]);
            if (rt) lv_timer_set_period(rt, s_ptr_period[i]);
        }
        s_nptr = 0;
    }
    ESP_LOGI(TAG, "standby: %s", rest ? "resting" : "awake");
}

bool muse_standby_resting(void) { return s_resting; }

static void place(float p)
{
    s_p = p;
    lv_obj_set_style_bg_opa(s_layer, (lv_opa_t)(p * 255), 0);
    lv_obj_set_style_opa(s_box, (lv_opa_t)(p * 255), 0);
    lv_obj_set_style_opa(s_ring, (lv_opa_t)(p * 255), 0);
    lv_obj_set_style_translate_x(s_box, SHIFT[s_shift][0] + (int)((1 - p) * SLIDE_PX), 0);
    lv_obj_set_style_translate_y(s_box, SHIFT[s_shift][1], 0);
}

static void anim_cb(void *obj, int32_t v)
{
    (void)obj;
    place((float)v / 1000);
}

static void anim_done(lv_anim_t *a)
{
    (void)a;
    if (!s_open) lv_obj_add_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
}

static void slide(bool open)
{
    lv_anim_delete(s_layer, anim_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_layer);
    lv_anim_set_exec_cb(&a, anim_cb);
    lv_anim_set_values(&a, (int32_t)(s_p * 1000), open ? 1000 : 0);
    lv_anim_set_duration(&a, open ? OPEN_MS : CLOSE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, anim_done);
    lv_anim_start(&a);
}

/* Only on a change: LVGL redraws an object for any of these, even unchanged. */
static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void show(lv_obj_t *o, bool on)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) == on) lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !on);
}

/* The time and date, when the minute turns (or now, forced). */
static void fill(bool force)
{
    struct tm tm;
    char t[16], d[24];
    if (muse_clock_now(&tm)) {
        muse_clock_hm(t, sizeof(t), tm.tm_hour, tm.tm_min);
        char wd[8];
        strftime(wd, sizeof(wd), "%a", &tm);
        snprintf(d, sizeof(d), "%s %d", wd, tm.tm_mday);
        for (char *c = d; *c; c++) *c = (char)toupper((unsigned char)*c);
    } else {
        snprintf(t, sizeof(t), "--:--");
        d[0] = '\0';
    }
    if (!force && !strcmp(t, s_shown)) return;
    if (!force) s_shift = (s_shift + 1) % SHIFTS;   /* the next minute a little way off */
    snprintf(s_shown, sizeof(s_shown), "%s", t);
    if (strcmp(lv_label_get_text(s_time), t)) {
        /* A wide 24-hour time ("20:08" is ~435 px) is drawn a little tighter,
         * off the rim, as wide as the widest 12-hour one at most. */
        const lv_font_t *f = bui_numerals_font_xl();
        lv_point_t sz;
        lv_text_get_size(&sz, t, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int32_t w = sz.x;
        int32_t gaps = (int32_t)strlen(t) - 1, space = 0;
        if (w > TIME_MAX_W && gaps > 0) space = -((w - TIME_MAX_W + gaps - 1) / gaps);
        if (space < -8) space = -8;
        lv_obj_set_style_text_letter_space(s_time, space, 0);
        lv_label_set_text(s_time, t);
    }
    set_text(s_date, d);
    if (!s_night) lv_obj_set_style_text_color(s_date, lv_color_hex(bui_accent()), 0);
    place(s_p);
}

/* Under the time: the weather now, and the battery while it charges (or is
 * low); the ring while it charges. Labels change only when their words do. */
static void fill_info(void)
{
    bool quiet = s_night || muse_ui_dim();
    char b[16];
    const lv_image_dsc_t *ic = quiet ? NULL : muse_weather_now(b, sizeof(b));
    if (ic) {
        if (lv_image_get_src(s_wx_icon) != ic) lv_image_set_src(s_wx_icon, ic);
        set_text(s_wx_temp, b);
    }
    show(s_wx, ic);

    muse_power_t p = muse_state_power();
    bool charging = muse_charge_showing();
    bool low = !charging && p.battery_pct >= 0 && p.battery_pct <= 20;
    bool batt = !quiet && p.battery_pct >= 0 && (charging || low);
    if (batt) {
        snprintf(b, sizeof(b), "%d%%", p.battery_pct);
        set_text(s_pct, b);
        show(s_bolt, charging && p.charging);   /* full: no bolt */
        static bool was_low;
        if (low != was_low) {
            was_low = low;
            lv_obj_set_style_text_color(s_pct, lv_color_hex(low ? 0xff9f0a : 0xd1d1d6), 0);
        }
    }
    show(s_batt, batt);
    show(s_info, ic || batt);

    const lv_image_dsc_t *ring = muse_charge_ring();
    bool show_ring = ring && charging && !quiet;
    if (show_ring) {
        if (lv_image_get_src(s_ring) != ring) lv_image_set_src(s_ring, ring);
        if (p.battery_pct != s_ring_pct) {
            s_ring_pct = p.battery_pct;
            lv_obj_invalidate(s_ring);   /* muse_charge redrew the mask for the new level */
        }
    }
    show(s_ring, show_ring);
}

/* Awake, dozing (always on) or the night look. */
static void restyle(void)
{
    int look = (muse_ui_dim() ? 1 : 0) | (s_night ? 2 : 0);
    if (look == s_look) return;
    s_look = look;
    lv_obj_set_style_text_color(s_time, lv_color_hex(s_night ? NIGHT_TIME : 0xffffff), 0);
    lv_obj_set_style_text_color(s_date, lv_color_hex(s_night ? NIGHT_DATE : bui_accent()), 0);
    fill_info();
}

bool muse_standby_is_open(void) { return s_open; }

/* Opened by hand on the charger, it stays awake; come up for sleep, it
 * dozes again after the idle time once a touch has woken it. */
bool muse_standby_keeps_awake(void) { return s_open && !s_asleep_clock && !muse_state_on_battery(); }

bool muse_standby_dozes(void) { return s_open && s_asleep_clock; }

void muse_standby_open_asleep(void)
{
    int when = muse_settings_sleep_clock();
    bool want = when == MUSE_SLEEP_CLOCK_ALWAYS || (when == MUSE_SLEEP_CLOCK_CHARGER && !muse_state_on_battery());
    if (!s_layer || !want) return;
    if (s_open) {
        s_asleep_clock = true;
        return;
    }
    /* Nothing else may hold the screen: no voice turn, no app or editor. */
    if (muse_state_mode(NULL) != MUSE_MODE_IDLE || muse_input_talk_arming()) return;
    muse_face_edit_close();
    muse_drawer_close_app();
    muse_ui_show_face();
    muse_standby_open();
    s_asleep_clock = s_open;
    lv_anim_delete(s_layer, anim_cb);   /* no slide: the screen's dimming anyway */
    place(1);
    ESP_LOGI(TAG, "standby: up for sleep");
}

void muse_standby_open(void)
{
    if (!s_layer || s_open) return;
    s_open = true;   /* first: Care's closing must leave the page swipes off */
    s_asleep_clock = false;   /* by hand (muse_standby_open_asleep marks its own) */
    ESP_LOGI(TAG, "standby: on");
    if (muse_care_is_open()) muse_care_close();
    muse_ui_set_swipe_enabled(false);   /* a swipe right is ours: back to Care */
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_layer);
    s_look = -1;
    restyle();
    fill(true);
    fill_info();
    s_next = esp_timer_get_time() + 1000000;
    s_touched = esp_timer_get_time();
    slide(true);
}

void muse_standby_close(void)
{
    if (!s_layer || !s_open) return;
    s_open = false;
    s_asleep_clock = false;
    pace(false);
    ESP_LOGI(TAG, "standby: off");
    slide(false);   /* the face's own swipes come back with its next tick (muse_ui update_chrome) */
}

/* Swiped right: back to Care, coming in over the clock as it goes. */
static void back_to_care(void)
{
    if (!s_open) return;
    s_open = false;
    s_asleep_clock = false;
    pace(false);
    ESP_LOGI(TAG, "standby: back to Care");
    muse_care_open();
    slide(false);
}

/* Its own swipes, by where the finger went from press to now rather than
 * LVGL's gesture, which wants every touch reading to have moved: with the UI
 * idle behind the clock, touch is read every 8 ms, oftener than a touch panel
 * may report, and a still reading starts its count over. */
#define SWIPE_PX 60            /* right this far, mostly sideways: back to Care */
#define TAP_SLOP 16            /* moved less than this: a tap */
static lv_point_t s_down;
static bool s_moved, s_went;

static void on_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        /* A finger: everything quick again, and the CPU at full speed. */
        s_finger = code == LV_EVENT_PRESSED;
        s_touched = esp_timer_get_time();
        if (s_resting) {
            pace(false);
            muse_input_wake();
        }
    }
    if (code == LV_EVENT_PRESSED) {
        s_down = p;
        s_moved = s_went = false;
    } else if (code == LV_EVENT_PRESSING || code == LV_EVENT_GESTURE) {
        int dx = p.x - s_down.x, dy = p.y - s_down.y;
        if (LV_ABS(dx) > TAP_SLOP || LV_ABS(dy) > TAP_SLOP) s_moved = true;
        bool right = (dx > SWIPE_PX && dx > 2 * LV_ABS(dy)) ||
                     (code == LV_EVENT_GESTURE && lv_indev_get_gesture_dir(in) == LV_DIR_RIGHT);
        if (right && !s_went) {
            s_went = true;
            back_to_care();
        }
    } else if (code == LV_EVENT_SHORT_CLICKED && s_open && !s_moved) {
        /* A tap, not a swipe's lift: the night look, or back. */
        s_night = !s_night;
        ESP_LOGI(TAG, "standby: night look %s", s_night ? "on" : "off");
        restyle();
    }
}

static lv_obj_t *row(lv_obj_t *parent, int gap)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, gap, 0);
    return r;
}

void muse_standby_build(lv_obj_t *face)
{
    /* Black over the face, taking its touches: taps and swipes are its own
     * (no GESTURE_BUBBLE, so the face's Care swipes don't see them). */
    s_layer = lv_obj_create(face);
    lv_obj_remove_style_all(s_layer);
    lv_obj_set_size(s_layer, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_layer, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_style_bg_color(s_layer, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_layer, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(s_layer, on_event, LV_EVENT_ALL, NULL);

    /* The face's charging ring, softer: a still image, redrawn only as the level changes. */
    s_ring = lv_image_create(s_layer);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_image_recolor(s_ring, lv_color_hex(GREEN), 0);
    lv_obj_set_style_image_recolor_opa(s_ring, LV_OPA_COVER, 0);
    lv_obj_set_style_image_opa(s_ring, RING_OPA, 0);
    if (muse_charge_ring()) lv_image_set_src(s_ring, muse_charge_ring());
    lv_obj_center(s_ring);

    /* The clock, in a box that slides in and drifts a few pixels a minute. */
    s_box = lv_obj_create(s_layer);
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_box, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(s_box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_date = bui_text(s_box, BUI_HEADLINE, bui_accent(), "");
    lv_obj_set_style_text_letter_space(s_date, 1, 0);
    lv_obj_align(s_date, LV_ALIGN_TOP_MID, 0, DATE_Y);
    s_time = lv_label_create(s_box);
    lv_obj_set_style_text_font(s_time, bui_numerals_font_xl(), 0);
    lv_obj_set_style_text_color(s_time, lv_color_white(), 0);
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, TIME_Y);

    /* Under it, one quiet line: the weather, then the battery. */
    s_info = row(s_box, 22);
    lv_obj_align(s_info, LV_ALIGN_TOP_MID, 0, INFO_Y);
    s_wx = row(s_info, 4);
    s_wx_icon = lv_image_create(s_wx);
    s_wx_temp = bui_text(s_wx, BUI_HEADLINE, 0xd1d1d6, "");
    s_batt = row(s_info, 5);
    s_bolt = lv_label_create(s_batt);
    lv_obj_set_style_text_font(s_bolt, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_bolt, lv_color_hex(GREEN), 0);
    lv_label_set_text(s_bolt, LV_SYMBOL_CHARGE);
    s_pct = bui_text(s_batt, BUI_HEADLINE, 0xd1d1d6, "");
    lv_obj_add_flag(s_info, LV_OBJ_FLAG_HIDDEN);
    place(0);
}

/* Its place under the face's tileview: still the page in view. */
static bool on_face(void)
{
    lv_obj_t *face = lv_obj_get_parent(s_layer);
    lv_obj_t *tv = lv_obj_get_parent(face);
    return tv && lv_obj_check_type(tv, &lv_tileview_class) && lv_tileview_get_tile_active(tv) == face;
}

bool muse_standby_tick(void)
{
    if (!s_layer || !s_open) return false;   /* closed, or fading as it goes */
    muse_mode_t m = muse_state_mode(NULL);
    bool voice = m == MUSE_MODE_LISTENING || m == MUSE_MODE_THINKING || m == MUSE_MODE_SPEAKING ||
                 muse_input_talk_arming();   /* held to talk: the face shows "keep holding" */
    if (voice || !on_face() || muse_drawer_in_app() || muse_face_edit_active()) {
        muse_standby_close();   /* something else has the screen */
        return false;
    }
    /* On top of the face, whatever came up on it meanwhile (the charging
     * ring and words move to the front when the charger goes in). */
    lv_obj_t *face = lv_obj_get_parent(s_layer);
    if (lv_obj_get_index(s_layer) != (int32_t)lv_obj_get_child_count(face) - 1) lv_obj_move_foreground(s_layer);
    restyle();
    int64_t now = esp_timer_get_time();
    pace(s_p >= 1 && !s_finger && now - s_touched > REST_AFTER_US);
    if (now >= s_next) {
        s_next = now + 1000000;
        muse_clock_tick();   /* the face's extras would have, but they rest meanwhile */
        fill(false);
        fill_info();
    }
    return s_p >= 1;
}

static void bench_async(void *arg)
{
    if (!arg) {
        muse_standby_close();
        return;
    }
    if (s_open) return;
    muse_state_poke();
    if (muse_state_asleep()) muse_state_set_asleep(false);
    muse_face_edit_close();
    muse_drawer_close_app();
    muse_ui_show_face();
    muse_standby_open();
}

void muse_standby_bench(bool open)
{
    muse_board->display_lock(-1);
    lv_async_call(bench_async, open ? (void *)1 : NULL);
    muse_board->display_unlock();
}

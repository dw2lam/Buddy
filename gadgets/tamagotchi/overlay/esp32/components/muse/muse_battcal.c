/*
 * Battery calibration. The AXP2101 can't measure current, so the percentage
 * comes from the voltage, and a generic LiPo curve is only roughly this
 * battery's. This measures the battery itself, as a phone's "full, empty,
 * full" calibration:
 *
 *   1. Charge to full (the charger says done).
 *   2. Unplug and run down at a steady load (this screen, held bright) to the
 *      cut-off, MUSE_BATT_CUTOFF_MV, where it powers off. A steady load drains
 *      at a steady rate, so time is charge: the voltage a minute at a time
 *      gives the on-battery table (voltage at 0, 5, ... 100 %).
 *   3. Plug in and charge back to full. At constant current, time is charge
 *      again (the current is the charger's setting); the top-up at constant
 *      voltage tapers about exponentially from that current to the one where
 *      it calls it full, which gives its share from its length. Together: the
 *      capacity, and the charging table up to where the voltage is held.
 *
 * A watcher checks the voltage as it goes: running down it should only fall,
 * charging only rise. A rise of 25 mV running down (a lighter load, a bad
 * contact), a dip of 15 mV charging, or a jump of 150 mV between readings is
 * counted and shown, so a run that didn't go cleanly is plain to see.
 *
 * The run survives the power-off at the end of step 2 (and a reset): its state
 * is in NVS ("bcalw"), saved every five minutes and at each step; the result
 * is "bcal". A log goes to /sdcard/battery/calibration.csv when there's a card.
 */
#include "muse_battcal.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "buddy_power.h"
#include "buddy_ui.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_input.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_ui.h"

static const char *TAG = "muse_battcal";

#define MAXS 720               /* a minute each: 12 hours */
#define SAMPLE_S 60
#define SAVE_EVERY 5           /* samples between saves to NVS */
#define WORK_MAGIC 0x42434c57  /* "BCLW" */
#define RESULT_MAGIC 0x42434c31
#define BUMP_MV 25
#define DIP_MV 15
#define JUMP_MV 150
#define LOG_PATH "/sdcard/battery/calibration.csv"

enum { F_GAP = 1, F_EARLY = 2, F_RESTARTED = 4 };

typedef struct {
    uint32_t magic;
    uint8_t phase, flags;
    uint16_t n;                    /* samples in mv[] for this step */
    uint32_t drain_s, chg_s;       /* seconds run down; seconds charging */
    uint32_t t_pre, t_cc, t_cv;    /* charging seconds by stage */
    uint32_t paused_s;
    uint16_t pauses, bumps, dips, jumps;
    uint16_t icc, ipre, iterm;     /* the charger's currents, mA */
    uint16_t cut_mv;
    int64_t wall;                  /* time() when saved, 0 if the clock wasn't set */
    uint16_t dis[BUDDY_POWER_CURVE_N];
    uint16_t mv[MAXS];             /* bit 15: the charger was holding the voltage */
} work_t;

typedef struct {
    uint32_t magic;
    buddy_power_curve_t curve;
    uint16_t cap_mah;
    uint16_t bumps, dips, jumps, pauses;
    uint8_t flags;
    uint32_t drain_s, chg_s;
    int64_t when;
} result_t;

static EXT_RAM_BSS_ATTR work_t s_w;
static result_t s_res;
static bool s_have_res;
static volatile muse_bcal_phase_t s_phase_any;   /* for other tasks */
static volatile int s_req;                       /* 1 start, 2 stop, 3 forget, 10+ bench phase */

/* Live: the reading smoothed, the watcher's marks, the minute's sum. */
static float s_ema;
static float s_mark;               /* lowest seen running down, highest charging */
static int s_off_mark_s, s_low_s, s_last_mv;
static uint32_t s_sum, s_cnt;
static int64_t s_last_us, s_next_us, s_off_at, s_stop_tap;
static bool s_paused;
static const char *s_note;

/* ---------- saving ---------- */

static size_t work_len(void) { return offsetof(work_t, mv) + s_w.n * sizeof(uint16_t); }

static void save_work(void)
{
    time_t now = time(NULL);
    s_w.wall = now > 1700000000 ? (int64_t)now : 0;
    muse_settings_blob_save("bcalw", s_w.phase == MUSE_BCAL_OFF ? NULL : &s_w, work_len());
}

static void sd_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sd_log(const char *fmt, ...)
{
    struct stat st;
    if (stat("/sdcard", &st)) return;
    mkdir("/sdcard/battery", 0775);
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return;
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fputs(line, f);
    fclose(f);
}

static void set_phase(muse_bcal_phase_t ph)
{
    if (s_w.phase != ph) ESP_LOGI(TAG, "step %d -> %d", s_w.phase, ph);
    s_w.phase = ph;
    s_phase_any = ph;
    s_w.n = 0;
    s_sum = s_cnt = 0;
    s_ema = 0;
    s_mark = 0;
    s_low_s = s_off_mark_s = 0;
    s_paused = false;
    sd_log("# step %d, %lld\n", ph, (long long)time(NULL));
    save_work();
}

/* ---------- the tables ---------- */

/* The voltage at second t of the step, from its minute samples. */
static float mv_at(float t, int first, int count)
{
    float x = t / SAMPLE_S - 0.5f;
    if (count <= 0) return 0;
    if (x <= first) return s_w.mv[first] & 0x7FFF;
    if (x >= first + count - 1) return s_w.mv[first + count - 1] & 0x7FFF;
    int i = (int)x;
    float f = x - i, a = s_w.mv[i] & 0x7FFF, b = s_w.mv[i + 1] & 0x7FFF;
    return a + (b - a) * f;
}

static void increasing(uint16_t *t)
{
    for (int k = 1; k < BUDDY_POWER_CURVE_N; k++) {
        if (t[k] <= t[k - 1]) t[k] = t[k - 1] + 1;
    }
}

/* Run down at a steady load: k*5 % left at (1 - k/20) of the way. */
static bool build_dis(void)
{
    if (s_w.n < 10 || s_w.drain_s < 600) return false;
    float T = (float)s_w.drain_s;
    for (int k = 0; k < BUDDY_POWER_CURVE_N; k++) {
        float t = (1.0f - k / 20.0f) * T;
        s_w.dis[k] = (uint16_t)(k == 0 && s_w.cut_mv ? s_w.cut_mv : mv_at(t, 0, s_w.n) + 0.5f);
    }
    increasing(s_w.dis);
    return true;
}

static bool build_result(void)
{
    float icc = s_w.icc ? s_w.icc : 200, iterm = s_w.iterm ? s_w.iterm : 25, ipre = s_w.ipre ? s_w.ipre : 50;
    if (iterm >= icc) iterm = icc / 8;
    float tau = s_w.t_cv > 0 ? s_w.t_cv / logf(icc / iterm) : 0;
    float q_pre = ipre * s_w.t_pre, q_cc = q_pre + icc * s_w.t_cc, q_cv = tau * (icc - iterm);
    float Q = q_cc + q_cv;   /* mA s */
    if (Q < 20 * 3600.0f || s_w.n < 10) return false;

    result_t r = { .magic = RESULT_MAGIC };
    memcpy(r.curve.dis, s_w.dis, sizeof(r.curve.dis));
    r.curve.cv_pct = (uint8_t)(q_cc / Q * 100 + 0.5f);
    r.curve.cv_tau_s = (uint16_t)(tau > 60000 ? 60000 : tau);
    /* CC samples come first; the time to have put q in. */
    int ncc = 0;
    while (ncc < s_w.n && !(s_w.mv[ncc] & 0x8000)) ncc++;
    uint16_t top = 0;
    for (int i = 0; i < ncc; i++) top = (s_w.mv[i] & 0x7FFF) > top ? (s_w.mv[i] & 0x7FFF) : top;
    for (int k = 0; k < BUDDY_POWER_CURVE_N; k++) {
        float q = k / 20.0f * Q;
        if (q <= q_cc && ncc > 0) {
            float t = q <= q_pre ? q / ipre : s_w.t_pre + (q - q_pre) / icc;
            r.curve.chg[k] = (uint16_t)(mv_at(t, 0, ncc) + 0.5f);
        } else {
            r.curve.chg[k] = top ? top : 4200;
        }
    }
    increasing(r.curve.chg);
    r.cap_mah = (uint16_t)(Q / 3600 + 0.5f);
    r.bumps = s_w.bumps;
    r.dips = s_w.dips;
    r.jumps = s_w.jumps;
    r.pauses = s_w.pauses;
    r.flags = s_w.flags;
    r.drain_s = s_w.drain_s;
    r.chg_s = s_w.chg_s;
    time_t now = time(NULL);
    r.when = now > 1700000000 ? (int64_t)now : 0;
    s_res = r;
    s_have_res = true;
    muse_settings_blob_save("bcal", &r, sizeof(r));
    buddy_power_set_curve(&r.curve);
    ESP_LOGI(TAG, "calibrated: %u mAh, CV from %u %%, tau %u s, dis %u..%u, chg %u..%u", r.cap_mah,
             r.curve.cv_pct, r.curve.cv_tau_s, r.curve.dis[0], r.curve.dis[20], r.curve.chg[0], r.curve.chg[20]);
    sd_log("# result mAh=%u cv_pct=%u tau=%u bumps=%u dips=%u jumps=%u pauses=%u\n", r.cap_mah, r.curve.cv_pct,
           r.curve.cv_tau_s, r.bumps, r.dips, r.jumps, r.pauses);
    return true;
}

/* ---------- the steps ---------- */

static void push_sample(uint16_t flag)
{
    if (!s_cnt) return;
    uint16_t mv = (uint16_t)(s_sum / s_cnt);
    s_sum = s_cnt = 0;
    if (s_w.n == MAXS) {   /* longer than 12 hours: keep every other, carry on */
        for (int i = 0; i < MAXS / 2; i++) s_w.mv[i] = s_w.mv[2 * i];
        s_w.n = MAXS / 2;
    }
    s_w.mv[s_w.n++] = mv | flag;
    sd_log("%d,%lu,%u,%d\n", s_w.phase, (unsigned long)(s_w.phase == MUSE_BCAL_DRAIN ? s_w.drain_s : s_w.chg_s), mv,
           flag ? 3 : 2);
    if (s_w.n % SAVE_EVERY == 0) save_work();
}

static void start_run(void)
{
    memset(&s_w, 0, offsetof(work_t, mv));
    s_w.magic = WORK_MAGIC;
    int cc, pre, term;
    buddy_power_get_charger(&cc, &pre, &term);
    s_w.icc = cc;
    s_w.ipre = pre;
    s_w.iterm = term;
    s_note = NULL;
    sd_log("# calibration, charger %d mA, pre %d mA, full at %d mA; step,secs,mv,stage\n", cc, pre, term);
    set_phase(MUSE_BCAL_FILL);
}

static void stop_run(void)
{
    muse_ui_brightness_override(-1);
    set_phase(MUSE_BCAL_OFF);
}

/* Each reading: the watcher, and the cut-off. */
static void watch(const muse_power_t *p, int dt)
{
    int mv = p->battery_mv;
    if (mv < 2500 || mv > 4500) return;
    if (s_last_mv && (mv - s_last_mv > JUMP_MV || s_last_mv - mv > JUMP_MV) &&
        (s_w.phase == MUSE_BCAL_DRAIN || (s_w.phase == MUSE_BCAL_CHARGE && !s_paused))) {
        s_w.jumps++;
        ESP_LOGW(TAG, "jump %d -> %d mV", s_last_mv, mv);
    }
    s_last_mv = mv;
    s_ema = s_ema > 0 ? s_ema + (mv - s_ema) * 0.1f : mv;
    if (s_w.phase == MUSE_BCAL_DRAIN) {
        if (!s_mark || s_ema < s_mark) s_mark = s_ema;
        if (s_ema > s_mark + BUMP_MV) {
            if ((s_off_mark_s += dt) >= 20) {
                s_w.bumps++;
                ESP_LOGW(TAG, "rose %.0f mV running down", (double)(s_ema - s_mark));
                s_mark = s_ema;
                s_off_mark_s = 0;
            }
        } else {
            s_off_mark_s = 0;
        }
    } else if (s_w.phase == MUSE_BCAL_CHARGE && !s_paused && p->stage == BUDDY_POWER_STAGE_CC) {
        if (s_ema > s_mark) s_mark = s_ema;
        if (s_ema < s_mark - DIP_MV) {
            if ((s_off_mark_s += dt) >= 20) {
                s_w.dips++;
                ESP_LOGW(TAG, "dipped %.0f mV charging", (double)(s_mark - s_ema));
                s_mark = s_ema;
                s_off_mark_s = 0;
            }
        } else {
            s_off_mark_s = 0;
        }
    }
}

static void step(const muse_power_t *p, int dt)
{
    switch ((muse_bcal_phase_t)s_w.phase) {
    case MUSE_BCAL_FILL:
        if (p->usb && p->stage == BUDDY_POWER_STAGE_DONE) set_phase(MUSE_BCAL_READY);
        break;
    case MUSE_BCAL_READY:
        if (!p->usb && p->battery_mv) {
            s_w.drain_s = 0;
            s_note = NULL;
            set_phase(MUSE_BCAL_DRAIN);
            muse_ui_brightness_override(100);   /* a steady load, and sooner done */
        }
        break;
    case MUSE_BCAL_DRAIN:
        if (s_off_at) break;   /* powering off */
        if (p->usb) {
            /* Charge went in: the run-down no longer starts from full. */
            muse_ui_brightness_override(-1);
            s_w.flags |= F_RESTARTED;
            s_note = "Plugged in during the run-down, so it charges to full and starts that again.";
            set_phase(MUSE_BCAL_FILL);
            break;
        }
        s_w.drain_s += dt;
        s_sum += p->battery_mv;
        s_cnt++;
        if (s_w.drain_s >= (uint32_t)(s_w.n + 1) * SAMPLE_S) push_sample(0);
        if (s_ema > 0 && s_ema < MUSE_BATT_CUTOFF_MV) {
            if ((s_low_s += dt) >= 30) {
                push_sample(0);
                s_w.cut_mv = (uint16_t)s_ema;
                if (!build_dis()) {
                    s_note = "That run-down was too short to measure. Charge to full and try again.";
                    set_phase(MUSE_BCAL_FILL);
                    break;
                }
                set_phase(MUSE_BCAL_EMPTY);
                ESP_LOGI(TAG, "empty after %lu s; powering off", (unsigned long)s_w.drain_s);
                s_off_at = esp_timer_get_time() + 4000000;
            }
        } else {
            s_low_s = 0;
        }
        break;
    case MUSE_BCAL_EMPTY:
        if (s_off_at) {
            if (esp_timer_get_time() >= s_off_at) {
                s_off_at = 0;
                muse_ui_brightness_override(-1);
                if (!p->usb) muse_input_request_power_off();
            }
            break;
        }
        if (p->usb && p->charging) {
            s_w.chg_s = s_w.t_pre = s_w.t_cc = s_w.t_cv = 0;
            set_phase(MUSE_BCAL_CHARGE);
        }
        break;
    case MUSE_BCAL_CHARGE:
        if (!p->usb) {
            if (!s_paused) s_w.pauses++;
            s_paused = true;
            s_w.paused_s += dt;
            break;
        }
        if (s_paused) {
            s_paused = false;
            s_ema = 0;   /* the voltage steps back up: don't count it */
            s_mark = 0;
        }
        if (p->stage == BUDDY_POWER_STAGE_DONE) {
            push_sample(0);
            if (!build_result()) s_note = "That charge was too short to measure.";
            set_phase(MUSE_BCAL_DONE);
            break;
        }
        if (p->stage < BUDDY_POWER_STAGE_PRE || p->stage > BUDDY_POWER_STAGE_CV) break;
        s_w.chg_s += dt;
        if (p->stage == BUDDY_POWER_STAGE_PRE) s_w.t_pre += dt;
        if (p->stage == BUDDY_POWER_STAGE_CC) s_w.t_cc += dt;
        if (p->stage == BUDDY_POWER_STAGE_CV) s_w.t_cv += dt;
        s_sum += p->battery_mv;
        s_cnt++;
        if (s_w.chg_s >= (uint32_t)(s_w.n + 1) * SAMPLE_S) push_sample(p->stage == BUDDY_POWER_STAGE_CV ? 0x8000 : 0);
        break;
    default:
        break;
    }
}

/* ---------- the screen ---------- */

#define GREEN 0x30d158
#define AMBER 0xff9f0a

static lv_obj_t *s_ui, *s_arc, *s_box, *s_stepl, *s_title, *s_body, *s_stats, *s_btn, *s_btn_l;

static void on_button(lv_event_t *e)
{
    (void)e;
    if (s_w.phase == MUSE_BCAL_DONE) {
        s_req = 2;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (s_stop_tap && now - s_stop_tap < 3000000) {
        s_req = 2;
        s_stop_tap = 0;
    } else {
        s_stop_tap = now;
    }
}

static void ui_build(void)
{
    const bui_theme_t *t = bui_theme();
    s_ui = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_ui);
    lv_obj_set_size(s_ui, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_ui, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_ui, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_ui, LV_OBJ_FLAG_CLICKABLE);   /* the screen is the calibration's */
    lv_obj_remove_flag(s_ui, LV_OBJ_FLAG_SCROLLABLE);

    s_arc = lv_arc_create(s_ui);
    lv_obj_set_size(s_arc, 430, 430);
    lv_obj_center(s_arc);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 100);
    lv_obj_set_style_arc_width(s_arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(0x2c2c2e), LV_PART_MAIN);

    s_box = lv_obj_create(s_ui);
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, 340, 340);
    lv_obj_center(s_box);
    lv_obj_remove_flag(s_box, LV_OBJ_FLAG_SCROLLABLE);

    s_stepl = bui_text(s_box, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_stepl, LV_ALIGN_TOP_MID, 0, 30);
    s_title = bui_text(s_box, BUI_TITLE, t->label, "");
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 56);
    s_body = bui_text(s_box, BUI_SUBHEADLINE, t->secondary_label, "");
    lv_label_set_long_mode(s_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_body, 300);
    lv_obj_set_style_text_align(s_body, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_body, LV_ALIGN_TOP_MID, 0, 104);
    s_stats = bui_text(s_box, BUI_FOOTNOTE, t->secondary_label, "");
    lv_label_set_long_mode(s_stats, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_stats, 300);
    lv_obj_set_style_text_align(s_stats, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_stats, LV_ALIGN_TOP_MID, 0, 214);

    s_btn = lv_button_create(s_box);
    lv_obj_remove_style_all(s_btn);
    lv_obj_set_size(s_btn, 150, 48);
    lv_obj_align(s_btn, LV_ALIGN_TOP_MID, 0, 270);
    lv_obj_set_style_radius(s_btn, 24, 0);
    lv_obj_set_style_bg_color(s_btn, lv_color_hex(0x2c2c2e), 0);
    lv_obj_set_style_bg_opa(s_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_btn, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(s_btn, 8);
    lv_obj_add_event_cb(s_btn, on_button, LV_EVENT_CLICKED, NULL);
    s_btn_l = bui_text(s_btn, BUI_BODY, t->label, "Stop");
    lv_obj_center(s_btn_l);
}

static void set_text(lv_obj_t *l, const char *s)
{
    if (strcmp(lv_label_get_text(l), s)) lv_label_set_text(l, s);
}

static void dur(char *b, size_t n, uint32_t s)
{
    if (s >= 3600) snprintf(b, n, "%lu h %lu min", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60));
    else snprintf(b, n, "%lu min", (unsigned long)(s / 60));
}

static void watcher_words(char *b, size_t n)
{
    const struct { uint16_t v; const char *one, *many; } M[] = {
        { s_w.bumps, "rise", "rises" }, { s_w.dips, "dip", "dips" }, { s_w.jumps, "jump", "jumps" } };
    size_t at = 0;
    b[0] = 0;
    for (int i = 0; i < 3; i++) {
        if (M[i].v && at < n) at += snprintf(b + at, n - at, "%s%u %s", at ? ", " : "", M[i].v, M[i].v == 1 ? M[i].one : M[i].many);
    }
    if (!at) snprintf(b, n, "steady");
}

static void ui_update(const muse_power_t *p)
{
    const char *st = "", *ti = "", *bo = "";
    char stats[120], d[24], w[48];
    int arc = p->battery_pct < 0 ? 0 : p->battery_pct;
    uint32_t col = GREEN;
    watcher_words(w, sizeof(w));
    snprintf(stats, sizeof(stats), "%d.%02d V", p->battery_mv / 1000, p->battery_mv % 1000 / 10);
    switch ((muse_bcal_phase_t)s_w.phase) {
    case MUSE_BCAL_FILL:
        st = "STEP 1 OF 3";
        ti = "Charge to full";
        bo = s_note ? s_note
             : p->usb ? "Charging to 100% so the run-down starts from full. Leave it plugged in."
                      : "Plug in USB. It charges to 100% first, so the run-down starts from full.";
        break;
    case MUSE_BCAL_READY:
        st = "STEP 2 OF 3";
        ti = "Unplug to start";
        bo = "It's full. Unplug USB and leave it on this screen while it runs down. That takes a few hours.";
        arc = 100;
        break;
    case MUSE_BCAL_DRAIN:
        st = "STEP 2 OF 3";
        ti = "Running down";
        bo = "Leave it unplugged on this screen. When it's empty it switches off: then plug it in.";
        col = AMBER;
        dur(d, sizeof(d), s_w.drain_s);
        snprintf(stats, sizeof(stats), "%d.%02d V - %s - %s", p->battery_mv / 1000, p->battery_mv % 1000 / 10, d, w);
        break;
    case MUSE_BCAL_EMPTY:
        st = "STEP 3 OF 3";
        ti = s_off_at ? "Empty" : "Plug in";
        bo = s_off_at ? "Switching off. Plug it in to charge and finish."
                      : "It ran down. Plug in USB and leave it until it's full.";
        arc = 0;
        break;
    case MUSE_BCAL_CHARGE:
        st = "STEP 3 OF 3";
        ti = s_paused ? "Paused" : "Charging to full";
        bo = s_paused ? "Plug back in to carry on. Unplugged, it can't measure what goes in."
                      : "Leave it plugged in until it's full. It's measuring what goes in.";
        dur(d, sizeof(d), s_w.chg_s);
        snprintf(stats, sizeof(stats), "%d.%02d V - %s - %s", p->battery_mv / 1000, p->battery_mv % 1000 / 10, d, w);
        break;
    case MUSE_BCAL_DONE: {
        static char done[160];
        st = "";
        if (s_have_res && !s_note) {
            ti = "Calibrated";
            snprintf(done, sizeof(done), "This battery holds about %u mAh. The percentage now follows its own curve.",
                     s_res.cap_mah);
            bo = done;
            char a[24], b[24];
            dur(a, sizeof(a), s_res.drain_s);
            dur(b, sizeof(b), s_res.chg_s);
            snprintf(stats, sizeof(stats), "Ran %s, charged %s - %s", a, b, w);
        } else {
            ti = "Didn't finish";
            bo = s_note ? s_note : "Try again from full.";
            stats[0] = 0;
        }
        arc = 100;
        break;
    }
    default:
        break;
    }
    set_text(s_stepl, st);
    set_text(s_title, ti);
    set_text(s_body, bo);
    set_text(s_stats, stats);
    set_text(s_btn_l, s_w.phase == MUSE_BCAL_DONE ? "Done"
                      : s_stop_tap && esp_timer_get_time() - s_stop_tap < 3000000 ? "Tap to stop"
                                                                               : "Stop");
    if (lv_arc_get_value(s_arc) != arc) lv_arc_set_value(s_arc, arc);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(col), LV_PART_INDICATOR);
    /* An OLED marks under hours of the same picture: drift the words. */
    int m = (int)(esp_timer_get_time() / 60000000) % 8;
    static const int8_t DX[8] = { 0, 6, 6, 0, -6, -6, 0, 3 }, DY[8] = { 0, 0, 6, 6, 6, 0, -6, -3 };
    lv_obj_align(s_box, LV_ALIGN_CENTER, DX[m], DY[m]);
}

/* ---------- the API ---------- */

void muse_battcal_init(void)
{
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_175
    /* The 400 mAh cell: half a C to charge; gently while it's flat; full
     * once the taper is down to C/16 (it stopped at 125 mA, ~90 %). */
    buddy_power_set_charger(200, 50, 25);
#endif
    result_t r;
    if (muse_settings_blob_load("bcal", &r, sizeof(r)) == sizeof(r) && r.magic == RESULT_MAGIC) {
        s_res = r;
        s_have_res = true;
        buddy_power_set_curve(&r.curve);
        ESP_LOGI(TAG, "using this battery's calibration: %u mAh", r.cap_mah);
    }
    size_t n = muse_settings_blob_load("bcalw", &s_w, sizeof(s_w));
    if (n < offsetof(work_t, mv) || s_w.magic != WORK_MAGIC || s_w.phase > MUSE_BCAL_DONE ||
        n != work_len()) {
        memset(&s_w, 0, offsetof(work_t, mv));
        s_phase_any = MUSE_BCAL_OFF;
        return;
    }
    /* Picked up after a power-off or a reset: the time it was off is gone
     * from the count, as near as the clock knows (else a guess). */
    time_t now = time(NULL);
    uint32_t gap = s_w.wall && now > s_w.wall && now - s_w.wall < 6 * 3600 ? (uint32_t)(now - s_w.wall) : 120;
    if (s_w.phase == MUSE_BCAL_DRAIN) {
        s_w.flags |= F_GAP;
        uint16_t last = s_w.n ? s_w.mv[s_w.n - 1] & 0x7FFF : 0;
        if (last && last < MUSE_BATT_CUTOFF_MV + 150) {
            /* It died near the end, before its own cut-off. */
            s_w.flags |= F_EARLY;
            s_w.cut_mv = last;
            s_w.phase = build_dis() ? MUSE_BCAL_EMPTY : MUSE_BCAL_FILL;
        } else {
            s_w.drain_s += gap;
        }
    } else if (s_w.phase == MUSE_BCAL_CHARGE) {
        s_w.flags |= F_GAP;
        s_w.chg_s += gap;
        if (s_w.n && (s_w.mv[s_w.n - 1] & 0x8000)) s_w.t_cv += gap;
        else s_w.t_cc += gap;
    }
    s_phase_any = s_w.phase;
    ESP_LOGI(TAG, "picking up the calibration at step %d (%u samples)", s_w.phase, s_w.n);
}

void muse_battcal_start(void) { s_req = 1; }
void muse_battcal_stop(void) { s_req = 2; }
void muse_battcal_forget(void) { s_req = 3; }
bool muse_battcal_active(void) { return s_phase_any != MUSE_BCAL_OFF; }
muse_bcal_phase_t muse_battcal_phase(void) { return s_phase_any; }
void muse_battcal_bench_phase(int phase) { s_req = 10 + phase; }

bool muse_battcal_summary(char *buf, size_t len)
{
    if (!s_have_res) return false;
    char when[24] = "";
    if (s_res.when) {
        time_t t = (time_t)s_res.when;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(when, sizeof(when), ", %e %b", &tm);
    }
    snprintf(buf, len, "%u mAh%s", s_res.cap_mah, when);
    return true;
}

void muse_battcal_print(void)
{
    printf("@bcal step=%d n=%u drain_s=%lu chg_s=%lu pre=%lu cc=%lu cv=%lu paused=%lu bumps=%u dips=%u jumps=%u "
           "flags=%u icc=%u iterm=%u ema=%.0f",
           s_w.phase, s_w.n, (unsigned long)s_w.drain_s, (unsigned long)s_w.chg_s, (unsigned long)s_w.t_pre,
           (unsigned long)s_w.t_cc, (unsigned long)s_w.t_cv, (unsigned long)s_w.paused_s, s_w.bumps, s_w.dips,
           s_w.jumps, s_w.flags, s_w.icc, s_w.iterm, (double)s_ema);
    if (s_have_res) {
        printf(" | saved %u mAh cv_pct=%u tau=%u dis=", s_res.cap_mah, s_res.curve.cv_pct, s_res.curve.cv_tau_s);
        for (int k = 0; k < BUDDY_POWER_CURVE_N; k++) printf("%s%u", k ? "," : "", s_res.curve.dis[k]);
        printf(" chg=");
        for (int k = 0; k < BUDDY_POWER_CURVE_N; k++) printf("%s%u", k ? "," : "", s_res.curve.chg[k]);
    }
    printf("\n");
    fflush(stdout);
}

void muse_battcal_tick(void)
{
    int req = s_req;
    if (req) {
        s_req = 0;
        if (req == 1 && s_w.phase == MUSE_BCAL_OFF) start_run();
        if (req == 2) stop_run();
        if (req == 3) {
            s_have_res = false;
            buddy_power_set_curve(NULL);
            muse_settings_blob_save("bcal", NULL, 0);
        }
        if (req >= 10 && req - 10 <= MUSE_BCAL_DONE) {
            if (s_w.magic != WORK_MAGIC) start_run();
            set_phase((muse_bcal_phase_t)(req - 10));
        }
    }
    if (s_w.phase == MUSE_BCAL_OFF) {
        if (s_ui) {
            lv_obj_delete(s_ui);
            s_ui = NULL;
        }
        return;
    }
    int64_t now = esp_timer_get_time();
    muse_state_poke();   /* the screen stays on: a steady load, and it's showing progress */
    if (now < s_next_us) return;
    s_next_us = now + 1000000;
    int dt = s_last_us ? (int)((now - s_last_us + 500000) / 1000000) : 1;
    s_last_us = now;
    if (dt < 0 || dt > 5) dt = 1;   /* a stall (or the first tick): don't count it */
    muse_power_t p = muse_state_power();
    if (!s_ui) ui_build();
    if (p.battery_pct >= 0) {
        watch(&p, dt);
        step(&p, dt);
    }
    ui_update(&p);
}

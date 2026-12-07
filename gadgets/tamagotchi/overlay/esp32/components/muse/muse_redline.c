/*
 * Redline, the app: a speedometer from the GPS alone, dressed as the Redline
 * home (a street racer's dash at night). The speed sweeps a dial round the rim
 * with a red zone at the top; three readouts sit under it, chosen along the
 * bottom:
 *
 *   SPEED  the speed, big; max, average (while moving) and trip distance.
 *          Hold the row to start a new trip.
 *   ELEV   height above sea level (smoothed), the road's grade over the last
 *          30 m or more, the climb and descent so far, and the board's own
 *          pitch and roll with a horizon line (from the QMI8658; the way it
 *          sat when the app opened is level, a tap levels it again).
 *   DRAG   stop, and it arms (the lights go amber); launch, and it times you
 *          to 60 and 100 km/h and over the 1/8 and 1/4 mile, with the speed
 *          through each (core/buddy_perf). Best times are kept (hold the times
 *          to clear them); each run goes on the card in /redline/runs.csv.
 *
 * Open, it asks a u-blox module for 10 fixes a second (5 at low baud rates)
 * and puts it back to 1 on close. Moving or armed, the screen stays on.
 */
#include "muse_redline.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "buddy_gps.h"
#include "buddy_imu.h"
#include "buddy_perf.h"
#include "buddy_sd.h"
#include "buddy_ui.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_clock.h"
#include "muse_settings.h"
#include "muse_state.h"

static const char *TAG = "redline";

#define CYAN 0x18e0ff
#define PINK 0xff2d7a
#define RED 0xff3040
#define AMBER 0xffb020
#define GREEN 0x30d158
#define DIM 0x9a9ab0
#define TRACK 0x1a1a26

#define ARC_FROM 150            /* degrees clockwise from 3 o'clock, as the home's */
#define ARC_TO 390
#define TOP_KMH 200
#define RED_KMH 180
#define MOVE_MPS 0.5f

enum { M_SPEED, M_ELEV, M_DRAG, M_COUNT };

typedef struct {
    float t60, t100, t_quarter;
} best_t;

static lv_obj_t *s_page, *s_dial, *s_tip, *s_big, *s_unit, *s_status, *s_tabs[M_COUNT];
static lv_obj_t *s_row[M_COUNT];            /* each readout's own block */
static lv_obj_t *s_cell[3][2];              /* SPEED: max, avg, trip (name, value) */
static lv_obj_t *s_ecell[4][2];             /* ELEV: grade, climb, pitch, roll */
static lv_obj_t *s_dcell[4][2];             /* DRAG: 0-60, 0-100, 1/8, 1/4 */
static lv_obj_t *s_horizon, *s_lights[3], *s_note;
static lv_point_precise_t s_hz_pts[2], s_tip_pts[2];
static lv_timer_t *s_timer;
static int s_mode;

/* What the fixes give. */
static uint32_t s_seq;
static float s_v, s_shown, s_hz, s_last_fix_t;
static double s_utc_last = -1, s_utc_day, s_utc_base;   /* the fixes' clock */
static float s_clock_off;                              /* it, less ours */
static bool s_fix, s_rate_asked;
static buddy_perf_t s_perf;
static best_t s_best;
static int s_new_best;                      /* bit 0: 0-60, 1: 0-100, 2: 1/4 */

/* Trip. */
static float s_max, s_trip_m, s_moving_s;
/* Height. */
static float s_alt, s_climb, s_desc, s_alt_ref, s_grade;
static bool s_alt_ok, s_grade_ok;
#define HIST 64
static struct { float d, alt; } s_hist[HIST];
static int s_hist_n;
/* Level. */
static float s_ref[3];
static bool s_ref_ok;
static float s_pitch, s_roll;

static float now_s(void) { return (float)(esp_timer_get_time() / 1000) / 1000.0f; }

static lv_obj_t *txt(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *s)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, s);
    return l;
}

static void set(lv_obj_t *l, const char *s)
{
    if (strcmp(lv_label_get_text(l), s)) lv_label_set_text(l, s);
}

static lv_obj_t *arc(lv_obj_t *parent, int r, int w, int from, int to, uint32_t color)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_set_size(a, 2 * r, 2 * r);
    lv_obj_center(a);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(a, from, to);
    lv_arc_set_angles(a, from, to);
    lv_obj_set_style_arc_width(a, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, false, LV_PART_INDICATOR);
    return a;
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

/* A small name over its value, centred on x. */
static void cell(lv_obj_t *parent, lv_obj_t *out[2], int x, int y, const char *name)
{
    out[0] = txt(parent, &lv_font_montserrat_14, DIM, name);
    lv_obj_set_style_text_letter_space(out[0], 2, 0);
    lv_obj_align(out[0], LV_ALIGN_TOP_MID, x, y);
    out[1] = txt(parent, &lv_font_montserrat_20, 0xffffff, "--");
    lv_obj_align(out[1], LV_ALIGN_TOP_MID, x, y + 18);
}

static void cell_set(lv_obj_t *c[2], const char *v, uint32_t color)
{
    set(c[1], v);
    lv_obj_set_style_text_color(c[1], lv_color_hex(color), 0);
}

/* ---------- the readouts ---------- */

static void best_load(void)
{
    s_best = (best_t){ -1, -1, -1 };
    best_t b;
    if (muse_settings_blob_load("rlbest", &b, sizeof(b)) == sizeof(b)) s_best = b;
}

static void run_log(const buddy_perf_run_t *r)
{
    if (buddy_sd_state() != BUDDY_SD_READY) return;
    mkdir("/sdcard/redline", 0775);
    const char *path = "/sdcard/redline/runs.csv";
    struct stat st;
    bool fresh = stat(path, &st) != 0;
    FILE *f = fopen(path, "a");
    if (!f) return;
    if (fresh) fputs("when,t0_60,t0_100,t_eighth,v_eighth_kmh,t_quarter,v_quarter_kmh,top_kmh,dist_m,secs,end,fix_hz\n", f);
    struct tm tm;
    char when[24] = "";
    if (muse_clock_now(&tm)) strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "%s,%.2f,%.2f,%.2f,%.1f,%.2f,%.1f,%.1f,%.1f,%.2f,%d,%.1f\n", when, (double)r->t60, (double)r->t100,
            (double)r->t_eighth, (double)r->v_eighth, (double)r->t_quarter, (double)r->v_quarter,
            (double)r->top_kmh, (double)r->dist_m, (double)r->secs, (int)r->end, (double)s_hz);
    fclose(f);
}

static void run_done(void)
{
    const buddy_perf_run_t *r = &s_perf.run;
    s_new_best = 0;
    float *b[3] = { &s_best.t60, &s_best.t100, &s_best.t_quarter };
    float got[3] = { r->t60, r->t100, r->t_quarter };
    for (int i = 0; i < 3; i++) {
        if (got[i] > 0 && (*b[i] < 0 || got[i] < *b[i])) {
            *b[i] = got[i];
            s_new_best |= 1 << i;
        }
    }
    if (s_new_best) muse_settings_blob_save("rlbest", &s_best, sizeof(s_best));
    run_log(r);
    ESP_LOGI(TAG, "run: 0-60 %.2f, 0-100 %.2f, 1/8 %.2f @ %.0f, 1/4 %.2f @ %.0f, end %d", (double)r->t60,
             (double)r->t100, (double)r->t_eighth, (double)r->v_eighth, (double)r->t_quarter, (double)r->v_quarter,
             (int)r->end);
}

static void level_now(void)
{
    if (!buddy_imu_ready()) return;   /* before its first reading it says flat */
    float a[3];
    buddy_imu_accel(a);
    float n = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (n < 0.5f) return;
    for (int i = 0; i < 3; i++) s_ref[i] = a[i] / n;
    s_ref_ok = true;
}

/* Pitch and roll against the level it was given. Standing up (on a dash, in a
 * hand), roll turns the screen like a wheel and pitch tips its face back or
 * forward; lying flat, pitch tips it about its left-right line and roll about
 * the other. */
static float deg(float r) { return r * 180 / (float)M_PI; }

static void attitude(void)
{
    if (!buddy_imu_ready()) return;
    if (!s_ref_ok) level_now();
    if (!s_ref_ok) return;
    float a[3];
    buddy_imu_accel(a);
    float n = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (n < 0.5f) return;
    for (int i = 0; i < 3; i++) a[i] /= n;
    const float *r = s_ref;
    float rz = fminf(1, fmaxf(-1, r[2])), az = fminf(1, fmaxf(-1, a[2]));
    if (fabsf(rz) < 0.7f) {
        /* Upright: the turn of gravity within the screen's plane, and its lean out of it. */
        float cross = r[0] * a[1] - r[1] * a[0], dot = r[0] * a[0] + r[1] * a[1];
        s_roll = deg(atan2f(cross, dot));
        s_pitch = deg(asinf(rz) - asinf(az));   /* face tipped back: up */
    } else {
        s_pitch = deg(atan2f(a[1], a[2]) - atan2f(r[1], r[2]));
        s_roll = deg(atan2f(a[0], a[2]) - atan2f(r[0], r[2]));
    }
    if (s_pitch > 180) s_pitch -= 360;
    if (s_pitch < -180) s_pitch += 360;
    if (s_roll > 180) s_roll -= 360;
    if (s_roll < -180) s_roll += 360;
}

/* A new fix: the trip, the height and the drag timer move on. */
static void on_fix(const buddy_gps_status_t *g, float t)
{
    float v = g->fix.speed_mps;
    float dt = s_last_fix_t > 0 ? t - s_last_fix_t : 0;
    if (dt > 0 && dt < 3) {
        s_hz = s_hz > 0 ? s_hz + (1 / dt - s_hz) * 0.2f : 1 / dt;
        if (v >= MOVE_MPS && s_v >= MOVE_MPS) {
            float step = (v + s_v) / 2 * dt;
            s_trip_m += step;
            s_moving_s += dt;
            /* Height along the way, for the grade. */
            if (s_alt_ok) {
                if (s_hist_n == HIST) {
                    memmove(s_hist, s_hist + 1, sizeof(s_hist[0]) * (HIST - 1));
                    s_hist_n--;
                }
                s_hist[s_hist_n].d = s_trip_m;
                s_hist[s_hist_n].alt = s_alt;
                s_hist_n++;
                for (int i = s_hist_n - 2; i >= 0; i--) {
                    float run = s_trip_m - s_hist[i].d;
                    if (run >= 30) {
                        s_grade = (s_alt - s_hist[i].alt) / run * 100;
                        s_grade_ok = true;
                        break;
                    }
                }
            }
        }
    }
    s_last_fix_t = t;
    s_v = v;
    if (v * 3.6f > s_max) s_max = v * 3.6f;
    /* Height, smoothed over a few seconds (GPS height wanders by metres), and
     * the climb counted only once it has gone 2 m one way. */
    if (g->fix.sats >= 4) {
        float k = dt > 0 && dt < 3 ? 1 - expf(-dt / 4) : 1;
        s_alt = s_alt_ok ? s_alt + (g->fix.alt_m - s_alt) * k : g->fix.alt_m;
        if (!s_alt_ok) s_alt_ref = s_alt;
        s_alt_ok = true;
        if (s_alt - s_alt_ref >= 2) {
            s_climb += s_alt - s_alt_ref;
            s_alt_ref = s_alt;
        } else if (s_alt_ref - s_alt >= 2) {
            s_desc += s_alt_ref - s_alt;
            s_alt_ref = s_alt;
        }
    }
    if (buddy_perf_sample(&s_perf, t, v)) run_done();
}

static void show_mode(void)
{
    for (int i = 0; i < M_COUNT; i++) {
        lv_obj_set_flag(s_row[i], LV_OBJ_FLAG_HIDDEN, i != s_mode);
        lv_obj_set_style_border_opa(s_tabs[i], i == s_mode ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_tabs[i], 0), lv_color_hex(i == s_mode ? 0xffffff : DIM), 0);
    }
    lv_obj_set_flag(s_horizon, LV_OBJ_FLAG_HIDDEN, s_mode != M_ELEV);
    for (int i = 0; i < 3; i++) lv_obj_set_flag(s_lights[i], LV_OBJ_FLAG_HIDDEN, s_mode != M_DRAG);
}

static void fmt_s(char *b, size_t n, float s) { if (s > 0) snprintf(b, n, "%.2f", (double)s); else snprintf(b, n, "--"); }

static void readouts(float now)
{
    buddy_gps_status_t g;
    buddy_gps_status(&g);
    char b[48];
    /* Up top: the GPS, and the speed when the middle shows something else. */
    uint32_t sc = DIM;
    if (!g.heard) {
        snprintf(b, sizeof(b), "NO GPS MODULE");
        sc = AMBER;
    } else if (!s_fix) {
        snprintf(b, sizeof(b), "SEARCHING  %d SAT", g.fix.sats);
        sc = AMBER;
    } else if (s_mode == M_SPEED) {
        snprintf(b, sizeof(b), "%d SAT  %.0f HZ", g.fix.sats, (double)(s_hz > 0 ? s_hz : 1));
    } else {
        snprintf(b, sizeof(b), "%d KM/H  %d SAT", (int)lroundf(s_shown * 3.6f), g.fix.sats);
        sc = CYAN;
    }
    set(s_status, b);
    lv_obj_set_style_text_color(s_status, lv_color_hex(sc), 0);

    if (s_mode == M_SPEED) {
        if (s_fix) snprintf(b, sizeof(b), "%d", (int)lroundf(s_shown * 3.6f));
        else snprintf(b, sizeof(b), "-");
        set(s_big, b);
        set(s_unit, "KM/H");
        lv_obj_set_style_text_color(s_unit, lv_color_hex(CYAN), 0);
        snprintf(b, sizeof(b), "%.0f", (double)s_max);
        cell_set(s_cell[0], s_max > 0 ? b : "--", s_max >= RED_KMH ? RED : 0xffffff);
        if (s_moving_s > 5) snprintf(b, sizeof(b), "%.0f", (double)(s_trip_m / s_moving_s * 3.6f));
        cell_set(s_cell[1], s_moving_s > 5 ? b : "--", 0xffffff);
        snprintf(b, sizeof(b), s_trip_m < 10000 ? "%.2f" : "%.1f", (double)(s_trip_m / 1000));
        cell_set(s_cell[2], b, 0xffffff);
    } else if (s_mode == M_ELEV) {
        if (s_alt_ok) snprintf(b, sizeof(b), "%d", (int)lroundf(s_alt));
        else snprintf(b, sizeof(b), "-");
        set(s_big, b);
        set(s_unit, "M ABOVE SEA");
        lv_obj_set_style_text_color(s_unit, lv_color_hex(CYAN), 0);
        snprintf(b, sizeof(b), "%+.1f%%", (double)s_grade);
        cell_set(s_ecell[0], s_grade_ok ? b : "--", fabsf(s_grade) >= 8 ? AMBER : 0xffffff);
        snprintf(b, sizeof(b), "%.0f / %.0f", (double)s_climb, (double)s_desc);
        cell_set(s_ecell[1], b, 0xffffff);
        if (s_ref_ok) snprintf(b, sizeof(b), "%+ld°", (long)lroundf(s_pitch));
        cell_set(s_ecell[2], s_ref_ok ? b : "--", fabsf(s_pitch) >= 15 ? AMBER : 0xffffff);
        if (s_ref_ok) snprintf(b, sizeof(b), "%+ld°", (long)lroundf(s_roll));
        cell_set(s_ecell[3], s_ref_ok ? b : "--", fabsf(s_roll) >= 15 ? AMBER : 0xffffff);
    } else {
        const buddy_perf_run_t *r = &s_perf.run;
        bool running = s_perf.state == BUDDY_PERF_RUN;
        float el = s_perf.have_run ? buddy_perf_elapsed(&s_perf, now + s_clock_off) : 0;
        if (!running && s_perf.have_run && r->end == BUDDY_PERF_END_QUARTER) el = r->t_quarter;
        snprintf(b, sizeof(b), "%.2f", (double)el);
        set(s_big, b);
        const char *u;
        uint32_t uc = CYAN;
        if (!s_fix) {
            u = "WAITING FOR GPS";
            uc = AMBER;
        } else if (running) {
            u = "GO";
            uc = GREEN;
        } else if (s_perf.state == BUDDY_PERF_READY) {
            u = "READY  LAUNCH";
            uc = (int)(now * 2) % 2 ? AMBER : 0xffffff;
        } else if (s_perf.have_run) {
            static const char *const END[] = { "", "1/4 MILE", "LIFTED", "STOPPED", "GPS LOST" };
            u = END[r->end];
            uc = r->end == BUDDY_PERF_END_QUARTER ? 0xffffff : AMBER;
        } else {
            u = "STOP TO ARM";
        }
        set(s_unit, u);
        lv_obj_set_style_text_color(s_unit, lv_color_hex(uc), 0);
        /* Christmas tree: dark while moving, amber armed, green away. */
        uint32_t lc = running ? GREEN : s_perf.state == BUDDY_PERF_READY ? AMBER : 0x2a2a36;
        for (int i = 0; i < 3; i++) lv_obj_set_style_bg_color(s_lights[i], lv_color_hex(lc), 0);
        char v[24];
        if (s_perf.have_run) {
            fmt_s(v, sizeof(v), r->t60);
            cell_set(s_dcell[0], v, s_new_best & 1 && !running ? PINK : 0xffffff);
            fmt_s(v, sizeof(v), r->t100);
            cell_set(s_dcell[1], v, s_new_best & 2 && !running ? PINK : 0xffffff);
            if (r->t_eighth > 0) snprintf(v, sizeof(v), "%.2f @%.0f", (double)r->t_eighth, (double)r->v_eighth);
            else snprintf(v, sizeof(v), "--");
            cell_set(s_dcell[2], v, 0xffffff);
            if (r->t_quarter > 0) snprintf(v, sizeof(v), "%.2f @%.0f", (double)r->t_quarter, (double)r->v_quarter);
            else snprintf(v, sizeof(v), "--");
            cell_set(s_dcell[3], v, s_new_best & 4 && !running ? PINK : 0xffffff);
        }
        if (s_new_best && !running) snprintf(b, sizeof(b), "NEW BEST");
        else if (s_best.t100 > 0) snprintf(b, sizeof(b), "BEST 0-100  %.2f", (double)s_best.t100);
        else if (s_best.t60 > 0) snprintf(b, sizeof(b), "BEST 0-60  %.2f", (double)s_best.t60);
        else b[0] = 0;
        set(s_note, b);
        lv_obj_set_style_text_color(s_note, lv_color_hex(s_new_best && !running ? PINK : DIM), 0);
    }
}

static void frame(lv_timer_t *t)
{
    (void)t;
    float now = now_s();
    buddy_gps_status_t g;
    buddy_gps_status(&g);
    if (!s_rate_asked && g.heard) {
        buddy_gps_set_rate(10);
        s_rate_asked = true;
    }
    s_fix = g.fix.valid && g.fix_age_ms < 3000;
    if (g.fix.rmc_seq != s_seq) {
        s_seq = g.fix.rmc_seq;
        /* Timed by the receiver's own clock (each fix's UTC stamp), so the
         * serial line's delays don't stretch a run; by arrival without one. */
        float arrived = now - g.speed_age_ms / 1000.0f;
        float t = arrived;
        if (g.fix.year && g.fix.rmc_ms >= 0) {
            double utc = g.fix.rmc_ms / 1000.0;
            if (s_utc_last < 0) s_utc_base = utc - arrived;   /* counted from where our clock is */
            else if (utc < s_utc_last - 43200) s_utc_day += 86400;   /* past midnight */
            s_utc_last = utc;
            t = (float)(utc + s_utc_day - s_utc_base);
        }
        s_clock_off = t - arrived;
        if (g.fix.valid) on_fix(&g, t);
    }
    if (!s_fix) s_v = 0;
    /* The dial follows the speed smoothly between fixes. */
    static float last;
    float dt = last > 0 ? now - last : 0;
    last = now;
    if (dt > 0.2f) dt = 0.2f;
    s_shown += (s_v - s_shown) * (1 - expf(-dt / 0.18f));
    if (fabsf(s_shown - s_v) < 0.02f) s_shown = s_v;
    float kmh = s_shown * 3.6f;
    float f = kmh / TOP_KMH;
    if (f > 1) f = 1;
    int end = ARC_FROM + (int)((ARC_TO - ARC_FROM) * f);
    if (end <= ARC_FROM) end = ARC_FROM + 1;
    if (end != (int)lv_arc_get_angle_end(s_dial)) {
        lv_arc_set_angles(s_dial, ARC_FROM, end);
        float a = end * (float)M_PI / 180, c = cosf(a), s = sinf(a);
        int cx = lv_obj_get_width(s_page) / 2, cy = lv_obj_get_height(s_page) / 2, r0 = cx - 20, r1 = cx - 2;
        s_tip_pts[0] = (lv_point_precise_t){ cx + c * r0, cy + s * r0 };
        s_tip_pts[1] = (lv_point_precise_t){ cx + c * r1, cy + s * r1 };
        lv_line_set_points_mutable(s_tip, s_tip_pts, 2);
    }
    static int8_t red = -1;
    if ((kmh >= RED_KMH) != red) {
        red = kmh >= RED_KMH;
        lv_obj_set_style_arc_color(s_dial, lv_color_hex(red ? RED : CYAN), LV_PART_INDICATOR);
    }
    /* The horizon: tilted with the roll, raised with the pitch. */
    if (s_mode == M_ELEV) {
        attitude();
        float a = -s_roll * (float)M_PI / 180, c = cosf(a), s = sinf(a);
        float y = 233 - 40 + fmaxf(-90, fminf(90, s_pitch * 3));
        lv_point_precise_t p0 = { 233 - c * 150, y - s * 150 }, p1 = { 233 + c * 150, y + s * 150 };
        if (fabsf(p0.x - s_hz_pts[0].x) + fabsf(p0.y - s_hz_pts[0].y) > 0.6f) {
            s_hz_pts[0] = p0;
            s_hz_pts[1] = p1;
            lv_line_set_points_mutable(s_horizon, s_hz_pts, 2);
        }
    }
    /* Words ten times a second; the screen kept on while there's driving. */
    static float next, poke;
    if (now >= next) {
        next = now + 0.1f;
        readouts(now);
    }
    if (now >= poke && (s_v >= 1 || s_perf.state != BUDDY_PERF_WAIT)) {
        poke = now + 1;
        muse_state_poke();
    }
}

/* ---------- taps ---------- */

static void on_tab(lv_event_t *e)
{
    s_mode = (int)(intptr_t)lv_event_get_user_data(e);
    show_mode();
    readouts(now_s());
}

static void on_trip_reset(lv_event_t *e)
{
    (void)e;
    s_max = s_trip_m = s_moving_s = 0;
    readouts(now_s());
}

static void on_level(lv_event_t *e)
{
    (void)e;
    level_now();
    s_climb = s_desc = 0;
    s_alt_ref = s_alt;
    readouts(now_s());
}

static void on_drag_clear(lv_event_t *e)
{
    (void)e;
    s_best = (best_t){ -1, -1, -1 };
    muse_settings_blob_save("rlbest", NULL, 0);
    s_new_best = 0;
    buddy_perf_init(&s_perf);   /* and the run on show */
    for (int i = 0; i < 4; i++) cell_set(s_dcell[i], "--", 0xffffff);
    readouts(now_s());
}

/* ---------- building ---------- */

/* A hold that clears something counts only with the finger still: LVGL also
 * calls a slow drag that ends on a readout a long press. */
#define HOLD_SLOP 24
static lv_point_t s_hold_at;

static void on_hold(lv_event_t *e)
{
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = { 0, 0 };
    if (in) lv_indev_get_point(in, &p);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        s_hold_at = p;
        return;
    }
    if (LV_ABS(p.x - s_hold_at.x) > HOLD_SLOP || LV_ABS(p.y - s_hold_at.y) > HOLD_SLOP) return;
    ((lv_event_cb_t)lv_event_get_user_data(e))(e);
}

static lv_obj_t *readout_block(lv_obj_t *page, lv_event_cb_t hold, lv_event_cb_t tap)
{
    lv_obj_t *b = box(page);
    lv_obj_set_size(b, 380, 112);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 278);
    if (hold || tap) lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    if (hold) {
        lv_obj_add_event_cb(b, on_hold, LV_EVENT_PRESSED, (void *)hold);
        lv_obj_add_event_cb(b, on_hold, LV_EVENT_LONG_PRESSED, (void *)hold);
    }
    if (tap) lv_obj_add_event_cb(b, tap, LV_EVENT_SHORT_CLICKED, NULL);
    return b;
}

void muse_redline_build(lv_obj_t *page)
{
    s_page = page;
    lv_obj_update_layout(page);
    int w = lv_obj_get_width(page), cx = w / 2, cy = lv_obj_get_height(page) / 2;
    lv_obj_set_style_bg_color(page, lv_color_black(), 0);
    lv_obj_add_flag(lv_obj_get_child(page, 0), LV_OBJ_FLAG_HIDDEN);   /* the dial says it all */
    lv_obj_add_flag(lv_obj_get_child(page, 1), LV_OBJ_FLAG_HIDDEN);   /* back sits on the dial; swipe to close */

    /* The dial: its track, the red zone, the speed over both, a tick every
     * 20 km/h and a number every 40. */
    arc(page, cx - 8, 10, ARC_FROM, ARC_TO, TRACK);
    int red_from = ARC_FROM + (ARC_TO - ARC_FROM) * RED_KMH / TOP_KMH;
    arc(page, cx - 8, 10, red_from, ARC_TO, 0x4a0a16);
    s_dial = arc(page, cx - 8, 10, ARC_FROM, ARC_FROM + 1, CYAN);
    static lv_point_precise_t ticks[11][2];
    for (int i = 0; i <= 10; i++) {
        float a = (ARC_FROM + (ARC_TO - ARC_FROM) * i / 10.0f) * (float)M_PI / 180, c = cosf(a), s = sinf(a);
        int r0 = cx - (i % 2 ? 28 : 34), r1 = cx - 20;
        ticks[i][0] = (lv_point_precise_t){ cx + c * r0, cy + s * r0 };
        ticks[i][1] = (lv_point_precise_t){ cx + c * r1, cy + s * r1 };
        lv_obj_t *t = lv_line_create(page);
        lv_line_set_points(t, ticks[i], 2);
        lv_obj_set_style_line_width(t, i % 2 ? 2 : 3, 0);
        bool hot = i * 20 >= RED_KMH;
        lv_obj_set_style_line_color(t, lv_color_hex(hot ? RED : 0xd8d8e8), 0);
        if (i % 2 == 0 && i > 0 && i < 10) {   /* 0 and 200 would sit on the readouts */
            char n[4];
            snprintf(n, sizeof(n), "%d", i * 20);
            lv_obj_t *l = txt(page, &lv_font_montserrat_14, hot ? RED : DIM, n);
            int r2 = cx - 52;
            lv_obj_align(l, LV_ALIGN_CENTER, (int)(c * r2), (int)(s * r2));
        }
    }
    s_tip = lv_line_create(page);
    lv_obj_set_style_line_width(s_tip, 4, 0);
    lv_obj_set_style_line_color(s_tip, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_line_rounded(s_tip, true, 0);
    lv_obj_add_flag(s_tip, LV_OBJ_FLAG_IGNORE_LAYOUT);

    s_horizon = lv_line_create(page);
    lv_obj_set_size(s_horizon, w, w);
    lv_obj_set_style_line_width(s_horizon, 2, 0);
    lv_obj_set_style_line_color(s_horizon, lv_color_hex(0x0b5a6a), 0);
    s_hz_pts[0] = (lv_point_precise_t){ cx - 150, cy - 40 };
    s_hz_pts[1] = (lv_point_precise_t){ cx + 150, cy - 40 };
    lv_line_set_points_mutable(s_horizon, s_hz_pts, 2);

    s_status = txt(page, &lv_font_montserrat_14, DIM, "");
    lv_obj_set_style_text_letter_space(s_status, 2, 0);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 100);
    s_big = txt(page, bui_numerals_font(), 0xffffff, "-");
    lv_obj_align(s_big, LV_ALIGN_CENTER, 0, -38);
    s_unit = txt(page, &lv_font_montserrat_14, CYAN, "KM/H");
    lv_obj_set_style_text_letter_space(s_unit, 3, 0);
    lv_obj_align(s_unit, LV_ALIGN_CENTER, 0, 22);
    /* The text re-centres itself as it changes. */
    lv_obj_set_style_text_align(s_big, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_big, 360);
    lv_obj_set_style_text_align(s_unit, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_unit, 300);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_status, 260);

    /* SPEED: max, average, trip. Hold to start a new trip. */
    s_row[M_SPEED] = readout_block(page, on_trip_reset, NULL);
    cell(s_row[M_SPEED], s_cell[0], -120, 10, "MAX");
    cell(s_row[M_SPEED], s_cell[1], 0, 10, "AVG");
    cell(s_row[M_SPEED], s_cell[2], 120, 10, "TRIP KM");
    lv_obj_t *h = txt(s_row[M_SPEED], &lv_font_montserrat_14, 0x5a5a6a, "HOLD FOR A NEW TRIP");
    lv_obj_set_style_text_letter_space(h, 1, 0);
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 64);

    /* ELEV: grade, climb / descent, pitch, roll. A tap levels it. */
    s_row[M_ELEV] = readout_block(page, NULL, on_level);
    cell(s_row[M_ELEV], s_ecell[0], -100, 0, "GRADE");
    cell(s_row[M_ELEV], s_ecell[1], 100, 0, "UP / DOWN M");
    cell(s_row[M_ELEV], s_ecell[2], -100, 46, "PITCH");
    cell(s_row[M_ELEV], s_ecell[3], 100, 46, "ROLL");
    h = txt(s_row[M_ELEV], &lv_font_montserrat_14, 0x5a5a6a, "TAP TO LEVEL");
    lv_obj_set_style_text_letter_space(h, 1, 0);
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 96);

    /* DRAG: the lights, then 0-60, 0-100, 1/8, 1/4. Hold to clear the bests and the run. */
    s_row[M_DRAG] = readout_block(page, on_drag_clear, NULL);
    cell(s_row[M_DRAG], s_dcell[0], -100, 0, "0-60");
    cell(s_row[M_DRAG], s_dcell[1], 100, 0, "0-100");
    cell(s_row[M_DRAG], s_dcell[2], -100, 46, "1/8 MI");
    cell(s_row[M_DRAG], s_dcell[3], 100, 46, "1/4 MI");
    s_note = txt(s_row[M_DRAG], &lv_font_montserrat_14, DIM, "");
    lv_obj_set_style_text_letter_space(s_note, 1, 0);
    lv_obj_set_style_text_align(s_note, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_note, 200);
    lv_obj_align(s_note, LV_ALIGN_TOP_MID, 0, 96);
    for (int i = 0; i < 3; i++) {
        s_lights[i] = box(page);
        lv_obj_set_size(s_lights[i], 14, 14);
        lv_obj_set_style_radius(s_lights[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(s_lights[i], LV_OPA_COVER, 0);
        lv_obj_align(s_lights[i], LV_ALIGN_TOP_MID, (i - 1) * 24, 124);
    }

    /* The tabs along the bottom. */
    static const char *const TABS[M_COUNT] = { "SPEED", "ELEV", "DRAG" };
    for (int i = 0; i < M_COUNT; i++) {
        lv_obj_t *t = box(page);
        lv_obj_set_size(t, 84, 34);
        lv_obj_align(t, LV_ALIGN_TOP_MID, (i - 1) * 92, 396);
        lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_border_color(t, lv_color_hex(PINK), 0);
        lv_obj_set_style_border_width(t, 2, 0);
        lv_obj_set_style_radius(t, 6, 0);
        lv_obj_t *l = txt(t, &lv_font_montserrat_14, DIM, TABS[i]);
        lv_obj_set_style_text_letter_space(l, 2, 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(t, on_tab, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_tabs[i] = t;
    }

    /* Fresh each time it opens: the fix stream, the trip and the level. */
    s_seq = 0;
    s_v = s_shown = s_hz = s_last_fix_t = 0;
    s_utc_last = -1;
    s_utc_day = s_clock_off = 0;
    s_rate_asked = false;
    s_max = s_trip_m = s_moving_s = 0;
    s_alt_ok = s_grade_ok = false;
    s_climb = s_desc = s_grade = 0;
    s_hist_n = 0;
    s_ref_ok = false;
    level_now();   /* the way it sits now is level */
    s_new_best = 0;
    buddy_perf_init(&s_perf);
    best_load();
    buddy_gps_status_t g;
    buddy_gps_status(&g);
    s_seq = g.fix.rmc_seq;
    show_mode();
    readouts(now_s());
    s_timer = lv_timer_create(frame, 33, NULL);
}

void muse_redline_close(void)
{
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
    if (s_rate_asked) buddy_gps_set_rate(1);
    s_rate_asked = false;
    s_page = NULL;
}

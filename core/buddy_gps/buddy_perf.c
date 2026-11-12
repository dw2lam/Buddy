#include "buddy_perf.h"

#include <math.h>
#include <string.h>

#define MOVE_MPS 0.5f      /* below this it's standing (a still receiver reads up to ~0.3) */
#define ARM_S 1.0f         /* standing this long arms it */
#define GAP_S 2.5f         /* no fix for this long mid-run: it's off */
#define LIFT_KMH 15.0f     /* this far below the top speed: the run is over */
#define MAX_S 60.0f

void buddy_perf_init(buddy_perf_t *p)
{
    memset(p, 0, sizeof(*p));
    p->state = BUDDY_PERF_WAIT;
}

static void fresh(buddy_perf_run_t *r)
{
    memset(r, 0, sizeof(*r));
    r->t60 = r->t100 = r->t_eighth = r->t_quarter = -1;
}

static void finish(buddy_perf_t *p, buddy_perf_end_t why)
{
    p->run.end = why;
    p->state = BUDDY_PERF_WAIT;
    p->moving = 0;
}

/* One stretch between fixes, speed changing steadily along it. */
static void stretch(buddy_perf_t *p, float t0, float v0, float t1, float v1)
{
    buddy_perf_run_t *r = &p->run;
    float dt = t1 - t0;
    if (dt <= 0) return;
    float d0 = p->d, d1 = d0 + (v0 + v1) / 2 * dt;
    static const float SPEEDS[2] = { 60 / 3.6f, 100 / 3.6f };
    float *ts[2] = { &r->t60, &r->t100 };
    for (int i = 0; i < 2; i++) {
        if (*ts[i] < 0 && v1 >= SPEEDS[i] && v0 < SPEEDS[i]) {
            *ts[i] = t0 + (SPEEDS[i] - v0) / (v1 - v0) * dt - p->launch_t;
        }
    }
    static const float DISTS[2] = { BUDDY_PERF_EIGHTH_M, BUDDY_PERF_QUARTER_M };
    float *dts[2] = { &r->t_eighth, &r->t_quarter }, *dvs[2] = { &r->v_eighth, &r->v_quarter };
    for (int i = 0; i < 2; i++) {
        if (*dts[i] < 0 && d1 >= DISTS[i]) {
            /* Distance along a stretch of steady acceleration is a quadratic in time;
             * solve it rather than share the time out evenly. */
            float a = (v1 - v0) / dt, need = DISTS[i] - d0, s;
            if (a > 1e-4f || a < -1e-4f) {
                float disc = v0 * v0 + 2 * a * need;
                s = disc > 0 ? (-v0 + sqrtf(disc)) / a : dt;
            } else {
                s = v0 > 0 ? need / v0 : dt;
            }
            if (s < 0) s = 0;
            if (s > dt) s = dt;
            *dts[i] = t0 + s - p->launch_t;
            *dvs[i] = (v0 + a * s) * 3.6f;
        }
    }
    p->d = d1;
    r->dist_m = d1;
    if (v1 * 3.6f > r->top_kmh) r->top_kmh = v1 * 3.6f;
    r->secs = t1 - p->launch_t;
}

bool buddy_perf_sample(buddy_perf_t *p, float t, float v)
{
    if (v < 0) v = 0;
    float lt = p->last_t, lv = p->last_v;
    bool had = p->have_last;
    p->have_last = true;
    p->last_t = t;
    p->last_v = v;
    if (!had) {
        p->still_t = v < MOVE_MPS ? t : -1;
        return false;
    }
    switch (p->state) {
    case BUDDY_PERF_WAIT:
        if (v >= MOVE_MPS) {
            p->still_t = -1;
        } else {
            if (p->still_t < 0) p->still_t = t;
            if (t - p->still_t >= ARM_S) p->state = BUDDY_PERF_READY;
        }
        return false;
    case BUDDY_PERF_READY:
        if (v < MOVE_MPS) return false;
        /* The first moving fix: the launch lies after the last still one. */
        p->state = BUDDY_PERF_RUN;
        p->have_run = true;
        fresh(&p->run);
        p->moving = 1;
        p->first_t = t;
        p->first_v = v;
        p->launch_t = lt;
        p->d = 0;
        p->still_t = lt;   /* the bound for the launch */
        return false;
    case BUDDY_PERF_RUN:
        break;
    }
    if (t - lt > GAP_S) {
        finish(p, BUDDY_PERF_END_GPS);
        p->still_t = v < MOVE_MPS ? t : -1;
        return true;
    }
    if (p->moving == 1) {
        /* The second: run the acceleration between the two back to zero. */
        float a = (v - p->first_v) / (t - p->first_t), t0 = p->still_t;
        if (a > 0.3f) {
            /* The last "still" fix may itself have been creeping off, so the
             * launch may be before it, but not by more than a fix's gap. */
            float back = p->first_t - p->first_v / a, floor = p->still_t - (p->first_t - p->still_t);
            t0 = back > floor ? back : floor;
        }
        if (t0 > p->first_t) t0 = p->first_t;
        p->launch_t = t0;
        p->moving = 2;
        stretch(p, t0, 0, p->first_t, p->first_v);
    }
    stretch(p, lt, lv, t, v);
    buddy_perf_run_t *r = &p->run;
    buddy_perf_end_t end = r->t_quarter >= 0 ? BUDDY_PERF_END_QUARTER
                         : v < MOVE_MPS ? BUDDY_PERF_END_STOP
                         : v * 3.6f < r->top_kmh - LIFT_KMH ? BUDDY_PERF_END_LIFT
                         : r->secs > MAX_S ? BUDDY_PERF_END_LIFT : BUDDY_PERF_END_NONE;
    if (end == BUDDY_PERF_END_NONE) return false;
    finish(p, end);
    p->still_t = v < MOVE_MPS ? t : -1;
    return true;
}

float buddy_perf_elapsed(const buddy_perf_t *p, float now)
{
    return p->state == BUDDY_PERF_RUN ? now - p->launch_t : p->run.secs;
}

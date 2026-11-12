/* Host test: cc -I../include test_perf.c ../buddy_perf.c -lm && ./a.out */
#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "buddy_perf.h"

#define NEAR(a, b, tol) do { if (fabs((double)(a) - (double)(b)) >= (tol)) { \
    printf("%s:%d: %s = %.4f, want %.4f\n", __FILE__, __LINE__, #a, (double)(a), (double)(b)); assert(0); } } while (0)

/* Speed and distance of a car that launches at t0 and pulls a(t) = a0 - k t. */
static float speed(float a0, float k, float s) { return s <= 0 ? 0 : a0 * s - k * s * s / 2; }
static float dist(float a0, float k, float s) { return s <= 0 ? 0 : a0 * s * s / 2 - k * s * s * s / 6; }

/* The time it reaches speed v / distance d, by bisection. */
static float when(float a0, float k, float target, int is_dist)
{
    float lo = 0, hi = 20;   /* the cars below still pull at 20 s */
    for (int i = 0; i < 60; i++) {
        float m = (lo + hi) / 2, x = is_dist ? dist(a0, k, m) : speed(a0, k, m);
        if (x < target) lo = m; else hi = m;
    }
    return (lo + hi) / 2;
}

static void drive(float hz, float t0, float a0, float k, float tol)
{
    buddy_perf_t p;
    buddy_perf_init(&p);
    bool ended = false;
    /* Standing (the receiver's noise), then the launch at t0. */
    for (int i = 0; !ended && i < (int)(80 * hz); i++) {
        float t = 100 + i / hz, s = t - (100 + t0);
        float v = s <= 0 ? 0.15f * (i % 3) / 2 : speed(a0, k, s);
        if (s > 0 && p.state != BUDDY_PERF_RUN) assert(p.state == BUDDY_PERF_READY || p.have_run);
        ended = buddy_perf_sample(&p, t, v);
    }
    assert(ended && p.run.end == BUDDY_PERF_END_QUARTER);
    NEAR(p.run.t60, when(a0, k, 60 / 3.6f, 0), tol);
    NEAR(p.run.t100, when(a0, k, 100 / 3.6f, 0), tol);
    float te = when(a0, k, BUDDY_PERF_EIGHTH_M, 1), tq = when(a0, k, BUDDY_PERF_QUARTER_M, 1);
    NEAR(p.run.t_eighth, te, tol * 2);
    NEAR(p.run.t_quarter, tq, tol * 3);
    NEAR(p.run.v_quarter, speed(a0, k, tq) * 3.6f, 2.0);
    printf("  %4.0f Hz: 0-60 %.2f (%.2f)  0-100 %.2f (%.2f)  1/8 %.2f @ %.0f  1/4 %.2f @ %.0f (%.2f @ %.0f)\n", hz,
           p.run.t60, when(a0, k, 60 / 3.6f, 0), p.run.t100, when(a0, k, 100 / 3.6f, 0), p.run.t_eighth,
           p.run.v_eighth, p.run.t_quarter, p.run.v_quarter, tq, speed(a0, k, tq) * 3.6f);
}

int main(void)
{
    /* Steady pull: piecewise-linear speed is exact, launch found exactly. */
    drive(1, 3.37f, 4.0f, 0, 0.01f);
    drive(10, 3.37f, 4.0f, 0, 0.01f);
    /* A car's pull fades as it speeds up: 1 Hz is near, 10 Hz nearer. */
    drive(1, 3.71f, 6.0f, 0.25f, 0.12f);
    drive(5, 3.71f, 6.0f, 0.25f, 0.03f);
    drive(10, 3.71f, 6.0f, 0.25f, 0.02f);

    /* Moving at the start: it waits for a stop before it arms. */
    buddy_perf_t p;
    buddy_perf_init(&p);
    for (int i = 0; i < 5; i++) buddy_perf_sample(&p, (float)i, 10);
    assert(p.state == BUDDY_PERF_WAIT && !p.have_run);
    buddy_perf_sample(&p, 5, 0);
    assert(p.state == BUDDY_PERF_WAIT);
    buddy_perf_sample(&p, 6, 0);
    assert(p.state == BUDDY_PERF_READY);

    /* Lifting off: over once it's 15 km/h under its best. */
    buddy_perf_sample(&p, 7, 3);
    buddy_perf_sample(&p, 8, 8);
    assert(p.state == BUDDY_PERF_RUN);
    assert(!buddy_perf_sample(&p, 9, 12));
    assert(buddy_perf_sample(&p, 10, 7));
    assert(p.run.end == BUDDY_PERF_END_LIFT && p.run.t60 < 0 && p.state == BUDDY_PERF_WAIT);

    /* The fixes stop mid-run. */
    buddy_perf_init(&p);
    for (int i = 0; i < 3; i++) buddy_perf_sample(&p, (float)i, 0);
    buddy_perf_sample(&p, 3, 3);
    buddy_perf_sample(&p, 4, 6);
    assert(buddy_perf_sample(&p, 9, 20) && p.run.end == BUDDY_PERF_END_GPS);
    puts("buddy_perf: all tests passed");
    return 0;
}

#pragma once

#include <stdbool.h>

/*
 * Drag timing from GPS speed, as a performance meter does: stop, launch, and
 * the times to 60 and 100 km/h and over the 1/8 and 1/4 mile, with the speed
 * through each. Plain C with no hardware, tested on the host (test/test_perf.c).
 *
 * Feed it every new speed with the time it came in. Between fixes the speed is
 * taken as changing steadily, so a crossing is placed inside the gap rather
 * than at the next fix, and the launch is found by running the first two
 * moving fixes' acceleration back to zero (a 1 Hz module would otherwise add
 * up to a second). Distance is the speed integrated, which beats summing
 * position jumps at these rates.
 */
typedef enum {
    BUDDY_PERF_WAIT,    /* moving: stop to arm */
    BUDDY_PERF_READY,   /* stopped a second: armed, go when ready */
    BUDDY_PERF_RUN,     /* launched */
} buddy_perf_state_t;

typedef enum {
    BUDDY_PERF_END_NONE,
    BUDDY_PERF_END_QUARTER,   /* ran the 1/4 mile */
    BUDDY_PERF_END_LIFT,      /* slowed well below its best */
    BUDDY_PERF_END_STOP,      /* stopped */
    BUDDY_PERF_END_GPS,       /* the fixes stopped coming */
} buddy_perf_end_t;

#define BUDDY_PERF_EIGHTH_M 201.168f
#define BUDDY_PERF_QUARTER_M 402.336f

typedef struct {
    /* Seconds from launch, < 0 until reached; trap speeds in km/h. */
    float t60, t100, t_eighth, v_eighth, t_quarter, v_quarter;
    float dist_m, top_kmh, secs;
    buddy_perf_end_t end;
} buddy_perf_run_t;

typedef struct {
    buddy_perf_state_t state;
    buddy_perf_run_t run;       /* the one going, or the last one */
    bool have_run;              /* run holds a launch (going or done) */
    /* Workings. */
    bool have_last;
    float last_t, last_v, still_t, launch_t, d;
    float first_t, first_v;     /* the first moving fix, until the second finds the launch */
    int moving;
} buddy_perf_t;

void buddy_perf_init(buddy_perf_t *p);
/* A new speed: t in seconds (any steady clock), v in m/s. True when a run
 * just ended (p->run holds it). */
bool buddy_perf_sample(buddy_perf_t *p, float t, float v);
/* Seconds since launch while running, given the clock now. */
float buddy_perf_elapsed(const buddy_perf_t *p, float now);

#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * A walked route as breadcrumbs, and the way back along it. Plain C, tested on
 * a computer. The caller owns the point storage.
 */
typedef struct { float lat, lon; } buddy_point_t;

typedef struct {
    buddy_point_t *points;
    int cap, count;
    double length_m;
    int back;               /* the crumb being walked to; -1 before starting */
} buddy_track_t;

void buddy_track_init(buddy_track_t *t, buddy_point_t *points, int cap);
void buddy_track_clear(buddy_track_t *t);
/* Adds a crumb once it's far enough from the last. True if it was added. */
bool buddy_track_add(buddy_track_t *t, double lat, double lon);

typedef struct {
    bool arrived;
    double lat, lon;        /* the next crumb */
    double bearing_deg;     /* to it, from here */
    double next_m;          /* to it */
    double remaining_m;     /* to the start, along the route */
} buddy_track_step_t;

void buddy_track_back_start(buddy_track_t *t);
/* From where you are now: which crumb is next, and how far it all is. */
void buddy_track_back(buddy_track_t *t, double lat, double lon, buddy_track_step_t *out);

#include "buddy_track.h"

#include "buddy_geo.h"

#define MIN_GAP_M 8.0       /* under a GPS fix's own wander */
#define REACHED_M 12.0

void buddy_track_init(buddy_track_t *t, buddy_point_t *points, int cap)
{
    t->points = points;
    t->cap = cap;
    buddy_track_clear(t);
}

void buddy_track_clear(buddy_track_t *t)
{
    t->count = 0;
    t->length_m = 0;
    t->back = -1;
}

/* A full route keeps its shape by dropping every other crumb. */
static void thin(buddy_track_t *t)
{
    int n = 0;
    for (int i = 0; i < t->count; i += 2) {
        t->points[n++] = t->points[i];
    }
    t->count = n;
}

bool buddy_track_add(buddy_track_t *t, double lat, double lon)
{
    if (t->count) {
        buddy_point_t *p = &t->points[t->count - 1];
        double d = buddy_geo_distance_m(p->lat, p->lon, lat, lon);
        if (d < MIN_GAP_M) {
            return false;
        }
        t->length_m += d;
    }
    if (t->count == t->cap) {
        thin(t);
    }
    t->points[t->count++] = (buddy_point_t){ (float)lat, (float)lon };
    return true;
}

void buddy_track_back_start(buddy_track_t *t)
{
    t->back = t->count - 1;
}

void buddy_track_back(buddy_track_t *t, double lat, double lon, buddy_track_step_t *out)
{
    if (t->back < 0) {
        t->back = t->count - 1;
    }
    if (t->count == 0) {
        *out = (buddy_track_step_t){ .arrived = true };
        return;
    }
    /* Skip ahead to any crumb nearer the start that's now close: a shortcut counts. */
    int best = t->back;
    for (int i = t->back; i >= 0; i--) {
        if (buddy_geo_distance_m(lat, lon, t->points[i].lat, t->points[i].lon) < REACHED_M) {
            best = i - 1;
        }
    }
    t->back = best;
    if (t->back < 0) {
        t->back = 0;
        *out = (buddy_track_step_t){ .arrived = true, .lat = t->points[0].lat, .lon = t->points[0].lon };
        return;
    }
    buddy_point_t *p = &t->points[t->back];
    out->arrived = false;
    out->lat = p->lat;
    out->lon = p->lon;
    out->next_m = buddy_geo_distance_m(lat, lon, p->lat, p->lon);
    out->bearing_deg = buddy_geo_bearing_deg(lat, lon, p->lat, p->lon);
    out->remaining_m = out->next_m;
    for (int i = t->back; i > 0; i--) {
        out->remaining_m += buddy_geo_distance_m(t->points[i].lat, t->points[i].lon,
                                                 t->points[i - 1].lat, t->points[i - 1].lon);
    }
}

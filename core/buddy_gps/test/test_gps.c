/* Host test: cc -I../include test_gps.c ../buddy_nmea.c ../buddy_geo.c -lm && ./a.out */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "buddy_geo.h"
#include "buddy_nmea.h"
#include "buddy_track.h"

static int feed(buddy_nmea_t *p, const char *s, buddy_gps_fix_t *fix)
{
    int n = 0;
    for (; *s; s++) {
        n += buddy_nmea_feed(p, *s, fix);
    }
    return n;
}

#define NEAR(a, b, tol) assert(fabs((double)(a) - (double)(b)) < (tol))

int main(void)
{
    buddy_nmea_t p;
    buddy_gps_fix_t f;
    memset(&f, 0, sizeof(f));
    buddy_nmea_init(&p);

    /* The reference sentence from NMEA docs. */
    assert(feed(&p, "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n", &f) == 1);
    NEAR(f.lat, 48.1173, 1e-4);
    NEAR(f.lon, 11.516667, 1e-4);
    NEAR(f.alt_m, 545.4, 0.01);
    assert(f.sats == 8 && f.hour == 12 && f.min == 35 && f.sec == 19);

    assert(feed(&p, "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n", &f) == 1);
    assert(f.valid);
    NEAR(f.speed_mps, 22.4 * 0.514444, 0.01);
    NEAR(f.course_deg, 84.4, 0.01);
    assert(f.day == 23 && f.month == 3 && f.year == 2094);

    /* Bad checksum: rejected and counted, the fix untouched. */
    double lat = f.lat;
    uint32_t bad = p.bad;
    assert(feed(&p, "$GPRMC,123519,A,1000.000,N,01131.000,E,022.4,084.4,230394,003.1,W*00\r\n", &f) == 0);
    assert(p.bad == bad + 1);
    NEAR(f.lat, lat, 1e-9);

    /* No fix yet: void RMC clears valid and keeps the last position. */
    char s[80] = "GNRMC,010203.00,V,,,,,,,071126,,,N";
    unsigned sum = 0;
    for (char *c = s; *c; c++) sum ^= (unsigned char)*c;
    char line[96];
    snprintf(line, sizeof(line), "$%s*%02X\r\n", s, sum);
    assert(feed(&p, line, &f) == 1);
    assert(!f.valid);
    NEAR(f.lat, lat, 1e-9);
    assert(f.year == 2026 && f.month == 11);

    /* Southern and western hemispheres are negative. */
    strcpy(s, "GNGGA,000001.00,3351.000,S,15112.000,W,1,10,1.0,5.0,M,0.0,M,,");
    sum = 0;
    for (char *c = s; *c; c++) sum ^= (unsigned char)*c;
    snprintf(line, sizeof(line), "$%s*%02X\r\n", s, sum);
    assert(feed(&p, line, &f) == 1);
    NEAR(f.lat, -33.85, 1e-6);
    NEAR(f.lon, -151.2, 1e-6);

    /* Noise and an overlong line recover at the next '$'. */
    for (int i = 0; i < 300; i++) {
        buddy_nmea_feed(&p, 'x', &f);
    }
    buddy_nmea_feed(&p, '$', &f);
    for (int i = 0; i < 300; i++) {
        buddy_nmea_feed(&p, 'y', &f);
    }
    assert(feed(&p, "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n", &f) == 1);

    /* Toronto to Montreal is about 504 km, heading roughly east-northeast. */
    NEAR(buddy_geo_distance_m(43.6532, -79.3832, 45.5019, -73.5674), 504000, 3000);
    NEAR(buddy_geo_bearing_deg(43.6532, -79.3832, 45.5019, -73.5674), 65, 3);
    NEAR(buddy_geo_distance_m(10, 10, 10, 10), 0, 1e-6);
    NEAR(buddy_geo_bearing_deg(0, 0, -1, 0), 180, 1e-6);

    /* Breadcrumbs: walk north about 500 m, then back. */
    static buddy_point_t pts[64];
    buddy_track_t t;
    buddy_track_init(&t, pts, 64);
    double lat0 = 43.4723, lon0 = -80.5449, step = 0.00009;   /* about 10 m */
    assert(buddy_track_add(&t, lat0, lon0));
    assert(!buddy_track_add(&t, lat0 + 0.00001, lon0));       /* under 8 m: dropped */
    for (int i = 1; i <= 50; i++) {
        assert(buddy_track_add(&t, lat0 + i * step, lon0));
    }
    assert(t.count == 51);
    NEAR(t.length_m, 500, 15);

    buddy_track_back_start(&t);
    buddy_track_step_t st;
    double here = lat0 + 50 * step;
    buddy_track_back(&t, here, lon0, &st);
    assert(!st.arrived);
    NEAR(st.bearing_deg, 180, 2);                             /* south, the way we came */
    NEAR(st.remaining_m, 500, 25);
    int steps = 0;
    while (!st.arrived && steps++ < 200) {
        here -= step / 2;
        buddy_track_back(&t, here, lon0, &st);
    }
    assert(st.arrived && steps < 120);

    /* A shortcut to near the start skips the crumbs between. */
    buddy_track_back_start(&t);
    buddy_track_back(&t, lat0 + step, lon0, &st);
    assert(st.arrived || st.remaining_m < 25);

    /* A full track thins instead of stopping. */
    buddy_track_init(&t, pts, 64);
    for (int i = 0; i < 500; i++) {
        buddy_track_add(&t, lat0 + i * step, lon0);
    }
    assert(t.count <= 64 && t.count > 20);
    NEAR(t.points[0].lat, lat0, 1e-4);

    /* Empty: nothing to walk to. */
    buddy_track_clear(&t);
    buddy_track_back(&t, lat0, lon0, &st);
    assert(st.arrived);

    {
        /* The fraction of a second, and each RMC counted (GGA isn't). */
        buddy_nmea_t q;
        buddy_gps_fix_t g;
        memset(&g, 0, sizeof(g));
        buddy_nmea_init(&q);
        assert(feed(&q, "$GPRMC,123519.40,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*40\r\n", &g) == 1);
        assert(g.rmc_seq == 1 && g.msec == 400 && g.sec == 19);
        assert(g.rmc_ms == ((12 * 60 + 35) * 60 + 19) * 1000 + 400);
        assert(feed(&q, "$GPGGA,123519.40,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*6D\r\n", &g) == 1);
        assert(g.rmc_seq == 1);
        assert(feed(&q, "$GPRMC,123519.40,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*40\r\n", &g) == 1 && g.rmc_seq == 2);
    }
    puts("buddy_gps: all tests passed");
    return 0;
}

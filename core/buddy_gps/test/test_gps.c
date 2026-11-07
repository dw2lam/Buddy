/* Host test: cc -I../include test_gps.c ../buddy_nmea.c ../buddy_geo.c -lm && ./a.out */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "buddy_geo.h"
#include "buddy_nmea.h"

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

    puts("buddy_gps: all tests passed");
    return 0;
}

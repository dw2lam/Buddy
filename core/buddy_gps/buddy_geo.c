#include "buddy_geo.h"

#include <math.h>

#define EARTH_R 6371008.8
#define RAD (M_PI / 180.0)

double buddy_geo_distance_m(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * RAD, p2 = lat2 * RAD;
    double dp = (lat2 - lat1) * RAD, dl = (lon2 - lon1) * RAD;
    double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    return 2.0 * EARTH_R * atan2(sqrt(a), sqrt(1.0 - a));
}

double buddy_geo_bearing_deg(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * RAD, p2 = lat2 * RAD, dl = (lon2 - lon1) * RAD;
    double y = sin(dl) * cos(p2);
    double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
    double b = atan2(y, x) / RAD;
    return b < 0 ? b + 360.0 : b;
}

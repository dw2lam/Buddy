#pragma once

/* Great-circle distance in metres, and initial bearing in degrees from north. */
double buddy_geo_distance_m(double lat1, double lon1, double lat2, double lon2);
double buddy_geo_bearing_deg(double lat1, double lon1, double lat2, double lon2);

idf_component_register(SRCS "buddy_nmea.c" "buddy_geo.c" "buddy_track.c" "buddy_perf.c" "buddy_gps.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_uart esp_timer)

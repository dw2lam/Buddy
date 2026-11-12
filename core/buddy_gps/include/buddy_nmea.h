#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * NMEA 0183 parser: RMC and GGA from any talker ($GP, $GN, $GB...). Plain C
 * with no hardware, so it's tested on the host (test/test_gps.c).
 */
typedef struct {
    bool valid;             /* the receiver has a fix */
    double lat, lon;        /* degrees, north and east positive */
    float alt_m;
    float speed_mps;
    float course_deg;       /* direction of travel; meaningful only when moving */
    float hdop;
    uint8_t sats;
    uint8_t hour, min, sec; /* UTC */
    uint8_t day, month;
    uint16_t year;          /* 0 until an RMC has one */
    uint16_t msec;          /* the UTC time's fraction of a second, when it has one */
    uint32_t rmc_seq;       /* counts RMC sentences: each one is a new speed */
    int32_t rmc_ms;         /* that speed's UTC time of day in ms (a GGA moves hour..msec on); -1 without one */
} buddy_gps_fix_t;

typedef struct {
    char line[96];
    uint8_t len;
    bool in_sentence;
    uint32_t good, bad;     /* sentences that passed and failed their checksum */
} buddy_nmea_t;

void buddy_nmea_init(buddy_nmea_t *p);
/* Feed one byte; true when it finished a sentence that updated *fix. */
bool buddy_nmea_feed(buddy_nmea_t *p, char c, buddy_gps_fix_t *fix);

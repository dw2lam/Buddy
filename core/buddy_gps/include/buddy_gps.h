#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "buddy_nmea.h"
#include "esp_err.h"

/*
 * A serial GPS module: reads its NMEA on a UART in a background task. Any
 * module with NMEA output works; only the pins and baud differ.
 */
typedef struct {
    int uart;
    int rx_gpio, tx_gpio;   /* tx_gpio -1: never talks to the module */
    int baud;               /* 0: try the usual rates until sentences parse */
    bool stack_in_psram;
} buddy_gps_config_t;

typedef struct {
    buddy_gps_fix_t fix;
    bool heard;             /* any valid sentence yet: the module is wired up */
    uint32_t fix_age_ms;    /* since the last sentence with a fix */
    uint32_t speed_age_ms;  /* since fix.rmc_seq last moved on (the latest speed came in) */
    uint32_t good, bad;
    int baud;               /* the rate in use */
} buddy_gps_status_t;

esp_err_t buddy_gps_start(const buddy_gps_config_t *config);
void buddy_gps_status(buddy_gps_status_t *out);
/* Asks a u-blox (M8/M10, as the BE-220) for hz fixes a second, up to 10;
 * 1 puts it back. Only RAM settings, so a power cycle undoes it. Above 1 Hz the
 * sentences other than RMC and GGA are switched off so the faster stream fits
 * the wire, and the rate is held to 5 below 38400 baud. Needs tx_gpio and a
 * module heard; other modules ignore it. Returns the rate asked for, or 0. */
int buddy_gps_set_rate(int hz);
/* Feeds NMEA as if the module sent it, for tests and replays. Needs no start. */
void buddy_gps_inject(const char *nmea);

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
    uint32_t good, bad;
    int baud;               /* the rate in use */
} buddy_gps_status_t;

esp_err_t buddy_gps_start(const buddy_gps_config_t *config);
void buddy_gps_status(buddy_gps_status_t *out);
/* Feeds NMEA as if the module sent it, for tests and replays. Needs no start. */
void buddy_gps_inject(const char *nmea);

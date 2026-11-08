#pragma once
/* QMI8658 accelerometer: gravity for things that lean, and shakes.
 * Polls on its own task; readers just take the latest values. */

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    i2c_master_bus_handle_t bus;
    uint8_t addr;               /* 0 probes 0x6B then 0x6A */
    int hz;                     /* poll rate; 0 means 25 */
    bool (*paused)(void);       /* optional: skip polling while true (screen off) */
    bool stack_in_psram;
    void (*on_move)(void);      /* optional: called (on the IMU task) as a move is counted */
} buddy_imu_config_t;

esp_err_t buddy_imu_start(const buddy_imu_config_t *config);
bool buddy_imu_ready(void);

/* Smoothed acceleration in g, chip axes. Flat and face up reads about (0, 0, 1). */
void buddy_imu_accel(float out[3]);
/* Unsmoothed, for diagnostics. */
void buddy_imu_raw(float out[3]);
/* Shakes since start: jolts well beyond gravity, at most one per 0.4 s. */
uint32_t buddy_imu_shakes(void);
/* Moves since start: the board picked up, turned or knocked, measured against
 * where it has rested the last second or so. At most one per 0.3 s. */
uint32_t buddy_imu_moves(void);

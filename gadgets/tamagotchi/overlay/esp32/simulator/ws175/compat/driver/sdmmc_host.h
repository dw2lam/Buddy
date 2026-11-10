#pragma once
/* SDMMC host: the simulated card is a folder on the Mac (sim_sd.c). */
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint32_t flags; int slot; int max_freq_khz; float io_voltage; } sdmmc_host_t;
typedef struct {
    gpio_num_t clk, cmd, d0, d1, d2, d3, d4, d5, d6, d7, cd, wp;
    uint8_t width;
    uint32_t flags;
} sdmmc_slot_config_t;
#define SDMMC_FREQ_DEFAULT 20000
#define SDMMC_FREQ_HIGHSPEED 40000
#define SDMMC_FREQ_PROBING 400
#define SDMMC_SLOT_FLAG_INTERNAL_PULLUP (1u << 0)
#define SDMMC_HOST_SLOT_1 1
#define SDMMC_HOST_DEFAULT() { .flags = 0, .slot = SDMMC_HOST_SLOT_1, .max_freq_khz = SDMMC_FREQ_DEFAULT, .io_voltage = 3.3f }
#define SDMMC_SLOT_CONFIG_DEFAULT() { .clk = GPIO_NUM_NC, .cmd = GPIO_NUM_NC, .d0 = GPIO_NUM_NC, .d1 = GPIO_NUM_NC, .d2 = GPIO_NUM_NC, .d3 = GPIO_NUM_NC, .d4 = GPIO_NUM_NC, .d5 = GPIO_NUM_NC, .d6 = GPIO_NUM_NC, .d7 = GPIO_NUM_NC, .cd = GPIO_NUM_NC, .wp = GPIO_NUM_NC, .width = 0, .flags = 0 }
#ifdef __cplusplus
}
#endif

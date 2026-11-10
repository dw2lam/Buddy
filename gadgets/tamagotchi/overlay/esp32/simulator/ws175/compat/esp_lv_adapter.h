#pragma once
/* Just the types boards/muse_lcd_bands.h declares with (the simulator has its
 * own muse_lcd_bands_* in sim_display.c). */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"
typedef struct {
    void *panel, *panel_io;
    struct { int interface; int rotation; uint16_t hor_res, ver_res; uint16_t buffer_height; bool use_psram; bool require_double_buffer; } profile;
    int tear_avoid_mode;
} esp_lv_adapter_display_config_t;

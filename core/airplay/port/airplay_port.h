/*
 * Buddy: force-included into every upstream file (see CMakeLists.txt).
 *
 * The host has ~20 KB of internal RAM to spare and upstream's tasks want
 * ~45 KB of stacks, so every task this component makes gets its stack in
 * PSRAM. That's safe because none of them writes flash any more (settings.c
 * keeps everything in RAM; hap_init, which does, runs on the caller's task).
 */
#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

#define AIRPLAY_STACK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define xTaskCreate(fn, name, depth, arg, prio, handle) \
  xTaskCreatePinnedToCoreWithCaps(fn, name, depth, arg, prio, handle, tskNO_AFFINITY, AIRPLAY_STACK_CAPS)
#define xTaskCreatePinnedToCore(fn, name, depth, arg, prio, handle, core) \
  xTaskCreatePinnedToCoreWithCaps(fn, name, depth, arg, prio, handle, core, AIRPLAY_STACK_CAPS)
#define vTaskDelete(task) vTaskDeleteWithCaps(task)

/* Cover art from SET_PARAMETER, to the host's on_artwork (airplay_buddy.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
void airplay_buddy_artwork(const uint8_t *data, size_t len, bool png);

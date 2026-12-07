/*
 * Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator: the board's own sdkconfig.
 *
 * Everything (the Muse sources, core/ and LVGL itself) is compiled against the
 * board build's generated config, so every #if takes the branch it takes on
 * the device and LVGL gets the same Kconfig options (RGB565, 8 ms refresh, two
 * software draw units, fonts, gesture recognition...). CMake points
 * MUSE_SIM_BOARD_SDKCONFIG at build-muse-waveshare-s3-175-bench/config/sdkconfig.h
 * when it exists, and at the snapshot next to this file otherwise.
 *
 * The few overrides below are only what a host can't do the ESP32's way.
 */
#pragma once

#ifdef MUSE_SIM_BOARD_SDKCONFIG
#include MUSE_SIM_BOARD_SDKCONFIG
#else
#include "sdkconfig_board.h"
#endif

/* LVGL's OS layer: pthreads instead of FreeRTOS (the firmware's own tasks run
 * on the simulator's FreeRTOS shim, which is also pthreads underneath). */
#undef CONFIG_LV_OS_FREERTOS
#undef CONFIG_LV_USE_FREERTOS_TASK_NOTIFY
#define CONFIG_LV_OS_PTHREAD 1

/* Xtensa-only assembly and attributes have no host equivalent. */
#undef CONFIG_LV_USE_DRAW_SW_ASM
#define CONFIG_LV_USE_DRAW_SW_ASM 0

/* The bench build's screenshot support (LV_USE_SNAPSHOT) also creates the
 * bench touch input that `>tap=` and `>path=` drive. Keep it on even when the
 * non-bench config is selected. */
#ifndef CONFIG_LV_USE_SNAPSHOT
#define CONFIG_LV_USE_SNAPSHOT 1
#endif

/* The Media app's GIF decoder, until the board build that turns it on has
 * regenerated the bench sdkconfig. */
#ifndef CONFIG_LV_USE_GIF
#define CONFIG_LV_USE_GIF 1
#endif

#define CONFIG_MUSE_SIM 1

/* Live voice calls need Muse's VM and its call protocol, which aren't
 * simulated: the simulator's talk button sends notes, as without calls. */
#undef CONFIG_MUSE_REALTIME_VOICE
#undef CONFIG_MUSE_REALTIME_VOICE_APP_ID
#undef CONFIG_MUSE_REALTIME_VOICE_IDLE_S
#undef CONFIG_MUSE_REALTIME_VOICE_MAX_S

/* As the board build sets them for LVGL and everything that includes it
 * (components/muse/CMakeLists.txt): a failed LVGL assert aborts. */
#ifndef LV_ASSERT_HANDLER
#define LV_ASSERT_HANDLER_INCLUDE <stdlib.h>
#define LV_ASSERT_HANDLER abort();
#endif

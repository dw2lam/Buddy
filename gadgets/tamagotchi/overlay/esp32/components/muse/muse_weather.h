#pragma once
/* The Weather app (see muse_weather.c). */
#include "lvgl.h"

void muse_weather_start(void);   /* once, at boot: fetching starts when Wi-Fi is up */
void muse_weather_build(lv_obj_t *page);
void muse_weather_tick(void);
void muse_weather_close(void);
/* For the face: the condition icon now (NULL until there's weather) and the
 * temperature as text. */
const lv_image_dsc_t *muse_weather_now(char *temp, size_t n);

#pragma once
/* The Weather app (see muse_weather.c). */
#include <stdbool.h>

#include "buddy_weather.h"
#include "lvgl.h"

void muse_weather_start(void);   /* once, at boot: fetching starts when Wi-Fi is up */
void muse_weather_build(lv_obj_t *page);
void muse_weather_tick(void);
void muse_weather_close(void);
/* For the face: the condition icon now (NULL until there's weather) and the
 * temperature as text. */
const lv_image_dsc_t *muse_weather_now(char *temp, size_t n);
/* The sky the Weather app would show now, top and bottom (always-on uses it). */
bool muse_weather_sky(uint32_t *top, uint32_t *bottom);
/* A condition's colour icon (60 px), from the card. */
const lv_image_dsc_t *muse_weather_icon(buddy_weather_icon_t icon, bool day);

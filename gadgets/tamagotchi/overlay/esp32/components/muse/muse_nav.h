#pragma once
/* Directions in Maps (see muse_nav.c). */
#include <stdbool.h>

#include "lvgl.h"

/* Where routes start: true with a place; *precise false for a town-wide guess. */
typedef bool (*muse_nav_origin_fn)(double *lat, double *lon, bool *precise);

void muse_nav_build(lv_obj_t *page, bool night, muse_nav_origin_fn origin);
void muse_nav_pin(double lat, double lon);                         /* a long press: directions to here */
void muse_nav_view(int z, double cx, double cy, int w, int h);     /* the map moved or zoomed */
void muse_nav_tick(void);
bool muse_nav_busy(void);
void muse_nav_close(void);

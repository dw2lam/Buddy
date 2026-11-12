#pragma once
/* Page swipes at the panel's pace (see muse_scroll.c). */
#include <stdbool.h>

#include "lvgl.h"

void muse_scroll_attach(lv_obj_t *tv, lv_obj_t *const *tiles, int n);
void muse_scroll_pause(bool paused);   /* in an app, asleep: no pictures kept */
void muse_scroll_tick(void);           /* each frame: pictures the neighbours ahead, when idle */
bool muse_scroll_active(void);         /* a swipe is sending frames straight to the panel */
/* Where on a page something is drawn as it is when it's drawn, and may have
 * changed before LVGL is told (Muse, animating): true and the area, in screen
 * coordinates, if the page has one. Taken whole into the page's picture when
 * a finger comes down. */
void muse_scroll_set_live_area(bool (*area)(lv_obj_t *tile, lv_area_t *out));
/* Row y of page i's picture, as it's sent (RGB565, bytes swapped), or NULL: for tests. */
const uint16_t *muse_scroll_picture_row(int page, int y);

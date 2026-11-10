#pragma once
/* Page swipes at the panel's pace (see muse_scroll.c). */
#include <stdbool.h>

#include "lvgl.h"

void muse_scroll_attach(lv_obj_t *tv, lv_obj_t *const *tiles, int n);
void muse_scroll_pause(bool paused);   /* in an app, asleep: no pictures kept */
void muse_scroll_tick(void);           /* each frame: pictures the neighbours ahead, when idle */
bool muse_scroll_active(void);         /* a swipe is sending frames straight to the panel */

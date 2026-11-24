#pragma once
/* Quick Actions, the page left of the face (see muse_quick.c). */
#include "lvgl.h"

void muse_quick_build(lv_obj_t *tile);
void muse_quick_tick(void);     /* a couple of times a second while it shows */
void muse_quick_shown(void);
const char *muse_quick_name(int i);
void muse_quick_torch(void);   /* on, or off if it's on */

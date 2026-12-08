#pragma once
/* Quick Actions, the page left of the face (see muse_quick.c). */
#include "lvgl.h"

void muse_quick_build(lv_obj_t *tile);
void muse_quick_tick(void);     /* a couple of times a second while it shows */
void muse_quick_shown(void);
const char *muse_quick_name(int i);
void muse_quick_torch(void);   /* on, or off if it's on */
/* From any task (Muse's device.flashlight): the torch on at pct (1-100) or
 * off (0). It's done on the next UI frame; the screen wakes for it. */
void muse_quick_torch_request(int pct);
/* Each frame, on the UI task: a requested torch, and keeping it awake. */
void muse_quick_poll(void);
/* Whether the torch is on, and how bright (0 when off). Any task. */
int muse_quick_torch_level(void);

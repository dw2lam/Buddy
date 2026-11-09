#pragma once
/* The charging ring round the screen (see muse_charge.c). */
#include "lvgl.h"

void muse_charge_build(lv_obj_t *face);
void muse_charge_tick(void);           /* each frame: cheap unless something changed */
void muse_charge_simulate(int pct);    /* bench: -1 back to the real battery, else charging at pct */

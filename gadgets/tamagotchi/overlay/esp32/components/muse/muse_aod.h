#pragma once
/* Always-on styles over the dozing face (see muse_aod.c). */
#include "lvgl.h"

enum { MUSE_AOD_FACE, MUSE_AOD_CLOCK, MUSE_AOD_WEATHER, MUSE_AOD_COUNT };

void muse_aod_build(lv_obj_t *face);
void muse_aod_show(int style);
void muse_aod_hide(void);
void muse_aod_tick(void);   /* once a second is plenty */

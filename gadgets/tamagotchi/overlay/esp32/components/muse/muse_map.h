#pragma once
/* The Maps app: offline tile packs from the card (see muse_map.c). */
#include "lvgl.h"

void muse_map_build(lv_obj_t *page);
void muse_map_tick(void);
void muse_map_close(void);
/* Maps is open and showing a pack. */
bool muse_map_is_open(void);

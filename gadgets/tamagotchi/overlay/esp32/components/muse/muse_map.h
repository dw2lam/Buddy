#pragma once
/* The Maps app: offline tile packs from the card (see muse_map.c). */
#include "lvgl.h"

void muse_map_build(lv_obj_t *page);
void muse_map_tick(void);
void muse_map_close(void);
/* The region of the pack Maps last opened ("ontario", "bayarea"), or "". */
const char *muse_map_region(void);
/* That pack's box, south, west, north, east; false before one has opened. */
bool muse_map_box(double box[4]);
/* Maps is open and showing a pack. */
bool muse_map_is_open(void);

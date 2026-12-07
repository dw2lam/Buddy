#pragma once

#include "lvgl.h"

/* Media: the GIFs and JPEGs in Media/ on the card, one at a time. */
void muse_gallery_build(lv_obj_t *page);
void muse_gallery_tick(void);
void muse_gallery_close(void);

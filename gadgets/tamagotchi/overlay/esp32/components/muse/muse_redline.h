#pragma once

#include "lvgl.h"

/* Redline, the app: a street racer's speedometer from the GPS, in the Redline
 * home's look. Three readouts, tapped along the bottom: SPEED (with max,
 * average and trip), ELEV (height, grade, climb, and the board's pitch and
 * roll), DRAG (stop, launch: 0-60, 0-100 km/h, 1/8 and 1/4 mile). */
void muse_redline_build(lv_obj_t *page);
void muse_redline_close(void);

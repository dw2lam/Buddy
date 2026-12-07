#pragma once
/* The charging ring round the screen (see muse_charge.c). */
#include "lvgl.h"

void muse_charge_build(lv_obj_t *face);
void muse_charge_tick(void);           /* each frame: cheap unless something changed */
/* A home with its own place for the charge (the retro looks): the line under the face stays away. */
void muse_charge_quiet(bool quiet);
void muse_charge_simulate(int pct);
#include <stdbool.h>
bool muse_charge_showing(void);         /* charging: its line takes the weather's place */    /* bench: -1 back to the real battery, else charging at pct */
/* The home rim while charging: the charging screen's style, or 0 (muse_ui). */
int muse_charge_home_rim(int *pct);
/* The level-and-power words under Muse while charging (the glow keeps off them). */
lv_obj_t *muse_charge_info(void);
/* The rim's charging ring as an A8 mask, round as far as the battery is
 * (Standby shows it too); NULL without one. Redrawn when the level changes. */
const lv_image_dsc_t *muse_charge_ring(void);
/* An app open: the ring's mask goes back (true), and is made again (false). */
void muse_charge_release(bool release);

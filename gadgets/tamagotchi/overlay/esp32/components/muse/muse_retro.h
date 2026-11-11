#pragma once
/*
 * Retro homes (muse_retro.c), each with its own look over Muse's pixels
 * (muse_pixel_set_look):
 *
 *   Field   a wrist computer's green tube: tabs across the top, Muse in
 *           phosphor with scanlines, a status bar along the bottom
 *   Pocket  a 90s pocket pet's LCD: ink dots on grey-green paper, the care
 *           icons round the top and bottom, faint until they're wanted
 *
 * On the UI task.
 */
#include <stdbool.h>

#include "lvgl.h"

#define MUSE_LCD_PAPER 0xb7c29a
#define MUSE_LCD_INK 0x262b1f

void muse_retro_build(lv_obj_t *face);
/* Each frame: home is the home style (bui_home_t); hidden while dozing or
 * edited. Returns the look Muse should be drawn in (MUSE_LOOK_*). */
int muse_retro_tick(int home, bool dim, bool editing, float now);
/* Where Muse's middle sits (y) with a retro home up, or -1. */
int muse_retro_muse_y(void);

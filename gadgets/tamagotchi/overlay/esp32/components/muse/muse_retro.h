#pragma once
/*
 * Retro homes (muse_retro.c), each with its own look over Muse's pixels
 * (muse_pixel_set_look):
 *
 *   Field   a wrist computer's green tube: tabs across the top, Muse in
 *           phosphor with scanlines, a status bar along the bottom
 *   Pocket  a 90s pocket pet's LCD: ink dots on grey-green paper, the care
 *           icons round the top and bottom, faint until they're wanted
 *   Blocks  a world of cubes: Muse in blocks on the grass under a square sun
 *           (or moon and stars at night), hearts, food and a hotbar of care
 *   Redline a street racer's dash at night: a rev counter round the rim, Muse
 *           streaking along a neon road, fuel and boost gauges either side
 *   Dot     black and white dots: a dot-matrix clock, Muse as a character of
 *           dots inside a ring of sixty with a red second, a word for its mood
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
/* Puts the decoration just over Muse's canvas (and under the rest). */
void muse_retro_raise(lv_obj_t *canvas);
/* The face's background for a look (0xRRGGBB): black, paper or sky. */
uint32_t muse_retro_bg(int look);
/* Where Muse's middle sits (y) with a retro home up, or -1. */
int muse_retro_muse_y(void);

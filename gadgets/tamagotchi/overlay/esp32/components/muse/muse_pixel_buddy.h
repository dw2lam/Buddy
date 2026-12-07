/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Applies the avatar settings to what's on the face. */
void muse_pixel_apply(void);
/* True for the smooth avatars: redraw by bounding box, not by cell. */
bool muse_pixel_smooth(void);
/* Dancing to music now: quick moves. */
bool muse_pixel_dancing(void);
void muse_pixel_bbox(int *x0, int *y0, int *x1, int *y1);
/* Roll (the avatar's Tilt setting 2): where it has rolled to, px from its
 * place. free: on the face and idle, else it goes home. bx, by: its body's
 * centre from the screen's; rmax: how far that centre may go. */
void muse_pixel_roam(bool free, float bx, float by, float rmax, int *ox, int *oy);
/* Bench: tilt swung round for secs, as if the board were circled. */
void muse_pixel_roll_test(int secs);
/* Being edited: it holds still (no hops, shakes, knocks), dancing aside. */
void muse_pixel_set_calm(bool calm);
/* The pet (muse_pet.c): a face for a while (buddy_av_expr_t), the face it
 * rests in, a dizzy spell, a hop, and asleep (it sleeps when idle). */
void muse_pixel_express(int expr, float secs);
void muse_pixel_set_mood(int expr);
void muse_pixel_dizzy(void);
void muse_pixel_poke(void);
/* A tap on Dot's Muse: it hops and beams (any thread). */
void muse_pixel_dot_tap(void);
/* Where Muse can be tapped (its drawn box, or Dot's whole panel). */
void muse_pixel_hit_bbox(int *x0, int *y0, int *x1, int *y1);
/* The Dot avatar's number in the avatar list (it comes after the stock Muse), and a
 * picture of it for the picker. */
int muse_pixel_dot_avatar(void);
void muse_pixel_dot_preview(uint16_t *px, int size);
void muse_pixel_pet_asleep(bool asleep);
void muse_pixel_set_poop(int n);
/* The colour and fur tables into internal RAM (~8.6 KB): faster drawing. */
bool muse_pixel_fast_tables(void);
/* The music player's beat, so the avatar dances along. bpm 0: it stopped. */
void muse_pixel_music(float bpm, float level);
/* Microseconds drawing and stepping since the last call, for measuring. */
/* The stock Muse avatar, size x size RGB565, for a picker tile. */
void muse_pixel_classic_preview(uint16_t *px, int size);
void muse_pixel_stats(uint32_t *draw_us, uint32_t *step_us);

/* Retro looks over Muse's pixels (the Field, Pocket and Blocks homes,
 * muse_retro.c): green phosphor with scanlines, an LCD's dot matrix in ink on
 * paper, or cubes, each with lit and shaded edges. */
enum { MUSE_LOOK_NONE, MUSE_LOOK_PHOSPHOR, MUSE_LOOK_LCD, MUSE_LOOK_BLOCKS, MUSE_LOOK_STREAK };
/* Streak: how long Muse's speed trails are, a fade a pixel (k/256; 0, none). */
void muse_pixel_set_streak(int k);
void muse_pixel_set_look(int look);
int muse_pixel_look(void);
/* What's behind Muse (0xRRGGBB; black, an LCD's paper, the Blocks sky). */
void muse_pixel_set_bg(uint32_t rgb);
uint16_t muse_pixel_bg565(void);

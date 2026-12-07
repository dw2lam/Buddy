#pragma once
/* Standby: the nightstand clock, a swipe on from Care (see muse_standby.c). */
#include <stdbool.h>

#include "lvgl.h"

void muse_standby_build(lv_obj_t *face);
void muse_standby_open(void);    /* from Care, on a swipe left: Care goes, the clock comes */
void muse_standby_close(void);   /* to the face (a voice turn, the face or apps, the editor) */
bool muse_standby_is_open(void);
/* Each frame, from the face's tick. True while it covers the face, so Muse
 * needn't be drawn behind it. Closes it when something else takes over. */
bool muse_standby_tick(void);
/* Any task: Standby on USB power, so the screen's auto-sleep stays away. */
/* Any task: Standby showing and untouched for a few seconds: the UI ticks and
 * polls slowly, and the CPU may drop to its low clock (muse_input.c). */
bool muse_standby_resting(void);
bool muse_standby_keeps_awake(void);
/* UI task, as the screen falls asleep: up it comes (no slide) to doze as, if
 * Settings > Display > "Going to sleep" says so for now (charger, always). */
void muse_standby_open_asleep(void);
/* Up for sleep: it dozes, dim, whatever the Always on switch says. */
bool muse_standby_dozes(void);
/* Bench (">ui.standby", ">ui.standby=0"), from any task: opens it over the face, or closes it. */
void muse_standby_bench(bool open);

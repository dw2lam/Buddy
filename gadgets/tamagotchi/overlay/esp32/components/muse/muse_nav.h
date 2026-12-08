#pragma once
/* Directions in Maps (see muse_nav.c). */
#include <stdbool.h>

#include "lvgl.h"

/* Where routes start: true with a place; *precise false for a town-wide guess. */
typedef bool (*muse_nav_origin_fn)(double *lat, double *lon, bool *precise);

void muse_nav_build(lv_obj_t *page, bool night, muse_nav_origin_fn origin);
void muse_nav_pin(double lat, double lon);                         /* a long press: directions to here */
void muse_nav_view(int z, double cx, double cy, int w, int h);     /* the map moved or zoomed */
void muse_nav_tick(void);
bool muse_nav_busy(void);
void muse_nav_close(void);
/* As Maps opens, before its tiles: sets aside a route's memory in one piece,
 * leaving keep_free bytes of PSRAM. False if there wasn't room. */
bool muse_nav_reserve(size_t keep_free);

/* Maps' search sheet (the magnifier). */
void muse_nav_search(void);
/* Where to look when a place is picked (the map centres on it). */
typedef void (*muse_nav_focus_fn)(double lat, double lon);
void muse_nav_set_focus(muse_nav_focus_fn fn);
/* Turn by turn under way (Go): the map follows here at zoom z. */
typedef void (*muse_nav_follow_fn)(int z);
void muse_nav_set_follow(muse_nav_follow_fn fn);
/* Going: where you'd be along the route by now, between fixes. */
bool muse_nav_guide_pos(double *lat, double *lon);
bool muse_nav_going(void);

/* Directions asked for from any task (Muse's maps.directions): Maps opens,
 * the place is found and routed to by mode (0 car, 1 foot, 2 bike); done is
 * called once with what came of it. False when one is already under way. */
typedef void (*muse_nav_done_fn)(void *ctx, bool ok, const char *text);
bool muse_nav_request(const char *dest, int mode, muse_nav_done_fn done, void *ctx);
/* Each frame, on the UI task. open_maps opens Maps and says if it's up. */
void muse_nav_poll(bool (*open_maps)(void));

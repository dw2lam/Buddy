#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Smooth vector avatars for OLED panels: a soft lit body on true black, with a
 * face and a small spring rig. Plain C, no platform code, tested on a computer
 * (test/test_avatar.c).
 *
 * Call step() once per frame, then draw() for any rectangles of it. draw() only
 * reads the avatar, so draw units can run it at once on different strips.
 */
typedef enum {
    BUDDY_AV_IDLE,
    BUDDY_AV_LISTENING,
    BUDDY_AV_THINKING,
    BUDDY_AV_WORKING,
    BUDDY_AV_SPEAKING,
    BUDDY_AV_SLEEPING,
    BUDDY_AV_ERROR,
    BUDDY_AV_STATE_COUNT,
} buddy_av_state_t;

/* How it carries itself, on top of the state. */
typedef enum { BUDDY_MOVE_CALM, BUDDY_MOVE_BOUNCY, BUDDY_MOVE_WIGGLY, BUDDY_MOVE_FLOATY, BUDDY_MOVE_COUNT } buddy_av_motion_t;
typedef enum { BUDDY_SKIN_FUZZY, BUDDY_SKIN_SMOOTH, BUDDY_SKIN_COUNT } buddy_av_skin_t;

typedef struct buddy_avatar buddy_avatar_t;

/* NULL when out of memory; size is the square canvas in pixels. fast_alloc, if
 * given, is tried for the 5 KB of tables read per pixel. */
buddy_avatar_t *buddy_avatar_create(int size, void *(*alloc)(unsigned bytes), void *(*fast_alloc)(unsigned bytes));
void buddy_avatar_set_size(buddy_avatar_t *a, int size);

int buddy_avatar_type_count(void);
const char *buddy_avatar_type_name(int type);
uint32_t buddy_avatar_type_color(int type);     /* 0xRRGGBB */
void buddy_avatar_set_type(buddy_avatar_t *a, int type);
void buddy_avatar_set_color(buddy_avatar_t *a, uint32_t rgb);   /* 0: the type's own */

void buddy_avatar_set_state(buddy_avatar_t *a, buddy_av_state_t state);
void buddy_avatar_set_level(buddy_avatar_t *a, float level);    /* 0..1 voice */
void buddy_avatar_poke(buddy_avatar_t *a);                      /* hop and spin */
void buddy_avatar_set_motion(buddy_avatar_t *a, buddy_av_motion_t motion);
void buddy_avatar_set_skin(buddy_avatar_t *a, buddy_av_skin_t skin);
const char *buddy_avatar_motion_name(int motion);
const char *buddy_avatar_skin_name(int skin);
/* Dances over any state; bpm 0 stops. Level, if set, drives the bounce. */
void buddy_avatar_dance(buddy_avatar_t *a, float bpm);
/* Gravity across the screen, -1..1 each (x right, y down): it leans and
 * slides a little that way, eyes drifting downhill. 0,0 is level. */
/* A shake: jiggle, dizzy eyes; three quickly and it frowns a while. */
void buddy_avatar_shake(buddy_avatar_t *a);
void buddy_avatar_set_lean(buddy_avatar_t *a, float x, float y);
/* Rolling round the screen (its owner moves it): the turn it has rolled
 * through, radians, clockwise; and a knock against the rim, 0..1. */
void buddy_avatar_set_rolled(buddy_avatar_t *a, float angle);
void buddy_avatar_bump(buddy_avatar_t *a, float strength);
/* Calm (being edited): no hops, shakes, knocks or pokes; it still breathes,
 * blinks, looks about and dances. */
void buddy_avatar_set_calm(buddy_avatar_t *a, bool calm);
/* Moves the colour and fur tables (~8.6 KB, read every pixel) to memory from
 * fast_alloc; the old ones are given to release. False if it couldn't. */
bool buddy_avatar_move_tables(buddy_avatar_t *a, void *(*fast_alloc)(unsigned bytes), void (*release)(void *p));

/* Faces it pulls when idle (the voice's states keep their own). A timed one
 * (secs > 0) shows over the mood, which stays till changed. */
typedef enum {
    BUDDY_EXPR_NONE,
    BUDDY_EXPR_HAPPY,       /* ^^ eyes, big smile, blush */
    BUDDY_EXPR_LOVE,        /* happy, with hearts rising */
    BUDDY_EXPR_SURPRISED,   /* wide eyes, an O mouth */
    BUDDY_EXPR_SCARED,      /* wide eyes, a wobbling mouth, sweat */
    BUDDY_EXPR_SAD,         /* frown, tears */
    BUDDY_EXPR_SICK,        /* droopy eyes, queasy mouth, sweat */
    BUDDY_EXPR_SLEEPY,      /* half-closed eyes */
    BUDDY_EXPR_EATING,      /* chomping */
    BUDDY_EXPR_YAWN,        /* eyes shut, mouth wide */
    BUDDY_EXPR_BORED,       /* half eyes, flat mouth, looking away */
    BUDDY_EXPR_COUNT
} buddy_av_expr_t;
void buddy_avatar_express(buddy_avatar_t *a, buddy_av_expr_t e, float secs);
void buddy_avatar_set_mood(buddy_avatar_t *a, buddy_av_expr_t mood);
buddy_av_expr_t buddy_avatar_expression(const buddy_avatar_t *a);   /* what it shows now */
/* Messes beside it (0..3), till cleaned. */
void buddy_avatar_set_poop(buddy_avatar_t *a, int n);

void buddy_avatar_step(buddy_avatar_t *a, float dt);

/* Writes pixels [x0, x1] x [y0, y1] as native RGB565, stride_px apart. Outside
 * the avatar they're exactly 0: pixels off on an OLED. */
void buddy_avatar_draw(const buddy_avatar_t *a, uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1);

/* What this frame covers, inclusive. */
void buddy_avatar_bbox(const buddy_avatar_t *a, int *x0, int *y0, int *x1, int *y1);

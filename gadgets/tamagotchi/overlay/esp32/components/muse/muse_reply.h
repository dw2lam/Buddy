#pragma once
/* Muse's replies kept on the face, and typing to Muse (see muse_reply.c). */
#include <stdbool.h>

#include "lvgl.h"

void muse_reply_build(lv_obj_t *face);
void muse_reply_tick(void);       /* every frame: cheap unless there's a new reply */
void muse_reply_compose(void);    /* the keyboard, to send Muse a message */
bool muse_reply_showing(void);    /* the card or the keyboard is up */

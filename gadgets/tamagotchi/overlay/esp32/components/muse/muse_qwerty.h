#pragma once
/* A full keyboard for a round screen (see muse_qwerty.c). One at a time. */
#include <stdbool.h>

#include "lvgl.h"

/* Types into `ta`, with a Done pill at the bottom of `parent` that sends
 * LV_EVENT_READY to the keyboard. 436 x 240. */
lv_obj_t *muse_qwerty_create(lv_obj_t *parent, lv_obj_t *ta);
/* Lower case, nothing pending; a password turns off the double-space stop. */
void muse_qwerty_reset(lv_obj_t *kb, bool password);
/* After a theme change: the keys take the new font and accent. */
void muse_qwerty_restyle(lv_obj_t *kb);
/* The pill's word, "Done" unless set ("Send", say). */
void muse_qwerty_set_done_text(const char *text);

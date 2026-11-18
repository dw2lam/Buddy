#pragma once
/* The call pill at the top of the face (muse_callbar.c). On the UI task. */
#include "lvgl.h"

/* Once, with the face: it shows and hides itself as calls come and go. */
void muse_callbar_build(lv_obj_t *face);

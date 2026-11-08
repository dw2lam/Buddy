#pragma once
/* Editing the face over the live home screen, a category at a time (see muse_face_edit.c). */
#include <stdbool.h>

void muse_face_edit_open(void);
void muse_face_edit_close(void);
bool muse_face_edit_active(void);
void muse_face_edit_tick(void);
/* Bench: "open", "close", "next", "prev", "up", "down". */
void muse_face_edit_bench(const char *cmd);

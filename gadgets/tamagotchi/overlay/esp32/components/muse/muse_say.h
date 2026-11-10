#pragma once
/* Spoken directions: whole phrases pre-recorded on the card, played through
 * the speaker (see muse_say.c and scripts/gen_voice.py). */
#include <stdbool.h>

/* Says the clip /sdcard/buddy/voice/<name>.wav, in place of anything still
 * waiting. Skipped when the speaker is busy (music, AirPlay, Muse) or muted,
 * or the clip isn't on the card. */
void muse_say(const char *name);
bool muse_say_ready(void);   /* the clips are on the card */
bool muse_say_has(const char *name);   /* that clip is on the card */

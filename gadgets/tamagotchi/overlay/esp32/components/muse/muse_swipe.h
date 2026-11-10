#pragma once
/*
 * Swipe typing's decoder (muse_swipe.c): a finger's path across the letter
 * keys in, the likeliest words out. Plain C over the keyboard's word list
 * (muse_words.c), with no LVGL or ESP-IDF in it, so it also runs on a host.
 */
#include "muse_words.h"

#define MUSE_SWIPE_TOP 3   /* the most candidates it gives back */

typedef struct {
    float x, y;
} swipe_pt_t;

/* Reads `path` (n points, in the order the finger drew them) against the
 * keys (`keys[c]`: the centre of letter 'a' + c's key, in the path's units;
 * `key_w`: a key's width, the pitch between neighbours in a row) and puts up
 * to MUSE_SWIPE_TOP words in `out`, likeliest first, lower case. `scores`
 * (may be NULL) gets each one's score, higher is likelier; only differences
 * mean anything. Returns how many were found: none when no word fits. */
int muse_swipe_decode(const swipe_pt_t *path, int n, const swipe_pt_t keys[26], float key_w,
                      char out[MUSE_SWIPE_TOP][MUSE_WORDS_MAXLEN + 1], int *scores);

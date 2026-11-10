#pragma once
/* The keyboard's word list (muse_words.c, scripts/gen_words.py). */
#include <stdint.h>

#define MUSE_WORDS_MAXLEN 14
typedef struct {
    const char *words;    /* count words of this length, back to back */
    const uint8_t *freq;  /* each one's Zipf frequency x 10 */
    int count;
} muse_words_t;
extern const muse_words_t MUSE_WORDS[MUSE_WORDS_MAXLEN + 1];

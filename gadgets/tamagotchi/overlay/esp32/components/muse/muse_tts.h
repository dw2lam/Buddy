#pragma once
/*
 * Muse's text replies, spoken (muse_tts.c): Fish Audio's text-to-speech, its
 * free model, in the voice set on the device. The voice session asks for a
 * message's speech and plays the MP3 as it comes (muse_chat_session.cpp).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A key is set: replies are spoken. */
bool muse_tts_ready(void);
/* Starts fetching the speech for text (len bytes, copied), ending any
 * earlier fetch. False if it can't (no key, no memory). */
bool muse_tts_start(const char *text, size_t len);
/* MP3 that has come, up to cap bytes, without waiting. *done once all of it
 * has been read, with *failed if none could be had (an error, no network). */
size_t muse_tts_read(uint8_t *buf, size_t cap, bool *done, bool *failed);
/* Drops the fetch in progress, if any. */
void muse_tts_cancel(void);

#ifdef __cplusplus
}
#endif

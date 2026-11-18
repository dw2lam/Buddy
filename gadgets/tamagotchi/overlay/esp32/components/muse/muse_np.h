#pragma once
/*
 * What the Music app's AirPlay page shows besides the title: the cover,
 * decoded small, and a spectrum of what's playing (muse_np.c). Shared by the
 * firmware and the simulator.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- spectrum ---- */

#define MUSE_NP_BANDS 24

/* Interleaved 16-bit stereo as it goes to the speaker, from the audio task. */
void muse_np_audio(const int16_t *lr, size_t frames, int rate);
/* The bands now, bass first, 0..255 (rising at once, falling slowly); all 0
 * when nothing's played for a moment. Any task. */
void muse_np_bands(uint8_t out[MUSE_NP_BANDS]);
/* Nothing more is coming: let the bands fall and free the analyser's memory
 * (it's made again with the next audio). */
void muse_np_stop(void);

/* ---- cover ---- */

typedef struct {
    uint16_t *px;   /* RGB565, w x h, heap_caps_free it */
    int w, h;
    uint32_t tint;  /* the cover's most vivid colour, brightened (0xRRGGBB); 0 if it's grey */
} muse_np_art_t;

/* Decodes a baseline JPEG to fit within max x max (never enlarged), each
 * pixel the average of those it covers. False if it can't (progressive,
 * too big, no memory). */
bool muse_np_decode(const uint8_t *jpg, size_t len, int max, muse_np_art_t *out);
/* Rounds the corners into the pixels themselves (radius r, over bg
 * 0xRRGGBB), so the image needs no clipping when it's drawn. */
void muse_np_round(muse_np_art_t *a, int r, uint32_t bg);

#pragma once
/* Spotify's now playing and a remote for it (muse_spotify.c). */
#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef enum {
    MUSE_SPOTIFY_PLAY_PAUSE,
    MUSE_SPOTIFY_NEXT,
    MUSE_SPOTIFY_PREV,
    MUSE_SPOTIFY_VOL_UP,
    MUSE_SPOTIFY_VOL_DOWN,
} muse_spotify_cmd_t;

typedef struct {
    bool linked, playing, nothing;
    char title[96], artist[96], device[48];
    int progress_ms, duration_ms, volume;
    int64_t at_us;          /* when progress_ms was true */
    uint32_t art_ver;
    char msg[64];           /* a problem to show, if any */
} muse_spotify_now_t;

bool muse_spotify_linked(void);
/* From the USB console (scripts/spotify_auth.py); never echoed. */
void muse_spotify_set_client(const char *id);
void muse_spotify_set_token(const char *refresh);
void muse_spotify_forget(void);

void muse_spotify_open(void);
void muse_spotify_close(void);
void muse_spotify_send(muse_spotify_cmd_t cmd);
bool muse_spotify_now(muse_spotify_now_t *out);
/* The album art (RGB565, up to 300 px), NULL before any; ver changes with it. */
const lv_image_dsc_t *muse_spotify_art(uint32_t *ver);
/* On the UI task: saves a refresh token Spotify swapped. */
void muse_spotify_tick(void);

/* The app (muse_apps.c's list). */
void muse_spotify_build(lv_obj_t *page);
void muse_spotify_app_tick(void);
void muse_spotify_app_close(void);

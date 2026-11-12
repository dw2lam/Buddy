#pragma once
/* AirPlay to the gadget's speaker (see muse_airplay.c). */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool running, connected, playing;
    char title[64], artist[64], album[64];
    uint32_t duration_s, position_s;
    float level, volume;
    uint32_t seq;   /* changes with every event */
} muse_airplay_status_t;

void muse_airplay_start(void);   /* at boot: nothing, AirPlay waits for the Music app */
void muse_airplay_app(bool open);   /* the Music app opened or closed: on while it's open and switched on */
/* The switch (saved): on, "Buddy" shows in AirPlay lists once Wi-Fi is up;
 * off, the receiver stops and frees what it can. */
void muse_airplay_set(bool on);
bool muse_airplay_wanted(void);
void muse_airplay_status(muse_airplay_status_t *out);
void muse_airplay_play_pause(void);
void muse_airplay_next(void);
void muse_airplay_prev(void);

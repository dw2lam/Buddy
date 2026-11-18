/*
 * An AirPlay 2 (and AirPlay 1) audio receiver, from rbouteiller/airplay-esp32
 * (non-commercial licence: see LICENSE). The host brings Wi-Fi, NVS, the
 * speaker and mDNS; this advertises, takes the stream and hands it on as
 * 16-bit stereo through the sink.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
  /* Takes the speaker at `rate` Hz, 16-bit stereo. False if it can't now
   * (it is asked again with the next audio). */
  bool (*begin)(int rate);
  /* Plays interleaved stereo frames, blocking while the output is full. */
  void (*write)(const int16_t *lr, size_t frames);
  /* Nothing playing for a while: give the speaker back. */
  void (*end)(void);
} airplay_sink_t;

typedef enum {
  AIRPLAY_CONNECTED,
  AIRPLAY_PLAYING,
  AIRPLAY_PAUSED,
  AIRPLAY_DISCONNECTED,
  AIRPLAY_TRACK,      /* new title/artist/album/duration */
} airplay_event_t;

typedef struct {
  char title[64], artist[64], album[64];
  uint32_t duration_s, position_s;
} airplay_track_t;

typedef struct {
  const char *name;                      /* what senders list */
  airplay_sink_t sink;
  /* Called on the receiver's tasks; copy what you need and return. */
  void (*on_event)(airplay_event_t event, const airplay_track_t *track);
  /* The cover of what's playing, as the sender sent it (JPEG, or PNG when
   * png), on the receiver's RTSP task; len 0 means there's none. The data is
   * gone once this returns. Needs CONFIG_ENABLE_AIRPLAY_ARTWORK; may be NULL. */
  void (*on_artwork)(const uint8_t *data, size_t len, bool png);
} airplay_config_t;

/* On a task whose stack is in internal RAM: loads or makes the pairing keys
 * (an NVS write the first time). Then airplay_start can run anywhere. */
esp_err_t airplay_prepare(void);
/* Once Wi-Fi is up, on a task with an internal-RAM stack the first time:
 * that makes the pairing keys, an NVS write. airplay_stop undoes it all
 * but the keys and buffers. */
esp_err_t airplay_start(const airplay_config_t *config);
void airplay_stop(void);
bool airplay_running(void);
/* The sender's volume, 0..1, and level of what's playing now, 0..1. */
float airplay_volume(void);
float airplay_level(void);
/* Remote control of the sender (DACP), when it allows it. */
void airplay_play_pause(void);
void airplay_next(void);
void airplay_prev(void);

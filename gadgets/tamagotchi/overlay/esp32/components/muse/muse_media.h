/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Recording to and playing from the card, on the board's mic and speaker. While
 * either runs it holds the audio, so talking to Muse waits (muse_voice_lease).
 */
typedef enum { MUSE_MEDIA_IDLE, MUSE_MEDIA_RECORDING, MUSE_MEDIA_PLAYING, MUSE_MEDIA_PAUSED } muse_media_state_t;

typedef struct {
    muse_media_state_t state;
    uint32_t pos_ms, len_ms;
    float level;            /* 0..1 */
    char path[96];
} muse_media_status_t;

bool muse_media_record(const char *path);   /* a 16 kHz mono WAV */
bool muse_media_play(const char *path);     /* MP3 or 16-bit WAV */
void muse_media_pause(bool pause);
void muse_media_stop(void);
void muse_media_status(muse_media_status_t *out);

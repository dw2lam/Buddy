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

#include "muse_media.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "minimp3.h"

#include "muse_audio.h"
#include "muse_mem.h"
#include "muse_pixel_buddy.h"
#include "muse_voice.h"

static const char *TAG = "muse_media";

#define WRITE_BUF (MUSE_AUDIO_CHUNK * 2 * 16)   /* a card write about every 320 ms */
#define MP3_BUF (16 * 1024)
#define DANCE_BPM 120

static volatile bool s_stop, s_pause, s_running;
static muse_media_status_t s_st;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void set_state(muse_media_state_t state)
{
    portENTER_CRITICAL(&s_mux);
    s_st.state = state;
    portEXIT_CRITICAL(&s_mux);
}

void muse_media_status(muse_media_status_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_st;
    portEXIT_CRITICAL(&s_mux);
}

static void wav_header(uint8_t *h, uint32_t data)
{
    static const uint8_t T[44] = { 'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
                                   0x80,0x3e,0,0,0,0x7d,0,0,2,0,16,0,'d','a','t','a',0,0,0,0 };
    memcpy(h, T, 44);
    uint32_t riff = data + 36;
    memcpy(h + 4, &riff, 4);
    memcpy(h + 40, &data, 4);
}

static void record_body(void)
{
    FILE *f = fopen(s_st.path, "wb");
    uint8_t *buf = heap_caps_malloc(WRITE_BUF, MUSE_BIG_CAPS);
    if (!f || !buf) {
        ESP_LOGE(TAG, "can't record to %s", s_st.path);
        if (f) fclose(f);
        free(buf);
        return;
    }
    uint8_t h[44];
    wav_header(h, 0);
    fwrite(h, 1, sizeof(h), f);
    uint32_t data = 0;
    size_t fill = 0;
    bool ok = true;
    while (!s_stop && ok) {
        int16_t *chunk = (int16_t *)(buf + fill);
        if (muse_audio_read(chunk, MUSE_AUDIO_CHUNK) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        fill += MUSE_AUDIO_CHUNK * sizeof(int16_t);
        float level = muse_audio_level(chunk, MUSE_AUDIO_CHUNK);
        if (fill >= WRITE_BUF) {
            ok = fwrite(buf, 1, fill, f) == fill;
            data += (uint32_t)fill;
            fill = 0;
        }
        portENTER_CRITICAL(&s_mux);
        s_st.level = level;
        s_st.pos_ms = (data + (uint32_t)fill) / (MUSE_AUDIO_RATE * 2 / 1000);
        portEXIT_CRITICAL(&s_mux);
    }
    if (fill) {
        ok = fwrite(buf, 1, fill, f) == fill && ok;
        data += (uint32_t)fill;
    }
    wav_header(h, data);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), f);
    fclose(f);
    free(buf);
    ESP_LOGI(TAG, "recorded %s: %u bytes%s", s_st.path, (unsigned)data, ok ? "" : ", card write failed");
}

/* Any source down to the board's 16 kHz mono, in 20 ms writes. */
typedef struct {
    int16_t out[MUSE_AUDIO_CHUNK];
    int fill;
    uint32_t phase;         /* 16.16, into the source */
    int16_t last;
} resampler_t;

static void wait_if_paused(void)
{
    while (s_pause && !s_stop) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void push(resampler_t *r, const int16_t *pcm, int frames, int channels, int rate)
{
    uint32_t step = (uint32_t)(((uint64_t)rate << 16) / MUSE_AUDIO_RATE);
    int peak = 0;
    uint32_t i;
    while ((i = r->phase >> 16) < (uint32_t)frames) {
        uint32_t frac = r->phase & 0xffff;
        int a = i ? pcm[(i - 1) * channels] : r->last, b = pcm[i * channels];
        if (channels > 1) {
            a = i ? (pcm[(i - 1) * 2] + pcm[(i - 1) * 2 + 1]) / 2 : r->last;
            b = (pcm[i * 2] + pcm[i * 2 + 1]) / 2;
        }
        int v = a + (int)(((int64_t)(b - a) * frac) >> 16);
        r->out[r->fill++] = (int16_t)v;
        if (v < 0) v = -v;
        if (v > peak) peak = v;
        if (r->fill == MUSE_AUDIO_CHUNK) {
            muse_audio_write(r->out, MUSE_AUDIO_CHUNK);
            r->fill = 0;
        }
        r->phase += step;
    }
    r->phase -= (uint32_t)frames << 16;
    r->last = channels > 1 ? (int16_t)((pcm[(frames - 1) * 2] + pcm[(frames - 1) * 2 + 1]) / 2) : pcm[frames - 1];
    float level = (float)peak / 22000.0f;
    level = level > 1 ? 1 : level;
    s_st.level = level;
    muse_pixel_music(DANCE_BPM, level);
}

static bool is_mp3(const char *path)
{
    const char *dot = strrchr(path, '.');
    return dot && !strcasecmp(dot, ".mp3");
}

static void play_wav(FILE *f, resampler_t *r)
{
    uint8_t h[12];
    uint16_t channels = 1, bits = 16;
    uint32_t rate = MUSE_AUDIO_RATE, data = 0;
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        return;
    }
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) return;
        uint32_t n;
        memcpy(&n, c + 4, 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t fmt[16];
            if (fread(fmt, 1, 16, f) != 16) return;
            memcpy(&channels, fmt + 2, 2);
            memcpy(&rate, fmt + 4, 4);
            memcpy(&bits, fmt + 14, 2);
            fseek(f, (long)n - 16, SEEK_CUR);
        } else if (!memcmp(c, "data", 4)) {
            data = n;
            break;
        } else {
            fseek(f, (long)n, SEEK_CUR);
        }
    }
    if (bits != 16 || channels < 1 || channels > 2 || !rate) {
        ESP_LOGW(TAG, "unsupported WAV: %u bit, %u channels", bits, channels);
        return;
    }
    s_st.len_ms = (uint32_t)((uint64_t)data * 1000 / (rate * channels * 2));
    enum { FRAMES = 1024 };
    int16_t *pcm = heap_caps_malloc(FRAMES * 2 * sizeof(int16_t), MUSE_BIG_CAPS);
    if (!pcm) return;
    uint32_t played = 0;
    while (!s_stop && played < data) {
        wait_if_paused();
        size_t n = fread(pcm, channels * 2, FRAMES, f);
        if (!n) break;
        push(r, pcm, (int)n, channels, (int)rate);
        played += (uint32_t)n * channels * 2;
        s_st.pos_ms = (uint32_t)((uint64_t)played * 1000 / (rate * channels * 2));
    }
    free(pcm);
}

static void play_mp3(FILE *f, resampler_t *r)
{
    mp3dec_t *dec = heap_caps_malloc(sizeof(*dec), MUSE_BIG_CAPS);
    uint8_t *in = heap_caps_malloc(MP3_BUF, MUSE_BIG_CAPS);
    int16_t *pcm = heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t), MUSE_BIG_CAPS);
    if (dec && in && pcm) {
        mp3dec_init(dec);
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        size_t have = 0;
        long consumed = 0;
        bool eof = false;
        while (!s_stop) {
            wait_if_paused();
            if (have < MP3_BUF / 2 && !eof) {
                size_t n = fread(in + have, 1, MP3_BUF - have, f);
                eof = n == 0;
                have += n;
            }
            if (!have) break;
            mp3dec_frame_info_t info;
            int samples = mp3dec_decode_frame(dec, in, (int)have, pcm, &info);
            if (info.frame_bytes <= 0) {
                if (eof) break;
                have = 0;       /* junk between frames: skip what's buffered */
                continue;
            }
            have -= (size_t)info.frame_bytes;
            memmove(in, in + info.frame_bytes, have);
            consumed += info.frame_bytes;
            if (samples > 0) {
                push(r, pcm, samples, info.channels, info.hz);
                if (info.bitrate_kbps > 0) {
                    s_st.len_ms = (uint32_t)((int64_t)size * 8 / info.bitrate_kbps);
                    s_st.pos_ms = (uint32_t)((int64_t)consumed * 8 / info.bitrate_kbps);
                }
            }
        }
    } else {
        ESP_LOGE(TAG, "no memory for the MP3 decoder");
    }
    free(dec);
    free(in);
    free(pcm);
}

static void play_body(void)
{
    FILE *f = fopen(s_st.path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "can't open %s", s_st.path);
        return;
    }
    resampler_t *r = heap_caps_calloc(1, sizeof(*r), MUSE_BIG_CAPS);
    if (r) {
        if (is_mp3(s_st.path)) {
            play_mp3(f, r);
        } else {
            play_wav(f, r);
        }
        if (r->fill) {
            muse_audio_write(r->out, (size_t)r->fill);
        }
        free(r);
    }
    fclose(f);
    muse_pixel_music(0, 0);
}

static void media_task(void *arg)
{
    bool record = arg != NULL;
    if (record) {
        record_body();
    } else {
        play_body();
    }
    set_state(MUSE_MEDIA_IDLE);
    s_st.level = 0;
    muse_voice_lease(false);
    s_running = false;
    vTaskDeleteWithCaps(NULL);
}

static bool start(const char *path, bool record)
{
    muse_media_stop();
    if (!muse_voice_lease(true)) {
        ESP_LOGW(TAG, "audio is busy");
        return false;
    }
    s_stop = s_pause = false;
    portENTER_CRITICAL(&s_mux);
    memset(&s_st, 0, sizeof(s_st));
    strlcpy(s_st.path, path, sizeof(s_st.path));
    s_st.state = record ? MUSE_MEDIA_RECORDING : MUSE_MEDIA_PLAYING;
    portEXIT_CRITICAL(&s_mux);
    s_running = true;
    /* The MP3 decoder wants about 16 KB of stack. */
    if (xTaskCreatePinnedToCoreWithCaps(media_task, "muse_media", 24 * 1024, record ? (void *)1 : NULL, 6, NULL, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_running = false;
        set_state(MUSE_MEDIA_IDLE);
        muse_voice_lease(false);
        return false;
    }
    return true;
}

bool muse_media_record(const char *path) { return start(path, true); }
bool muse_media_play(const char *path) { return start(path, false); }

void muse_media_pause(bool pause)
{
    s_pause = pause;
    if (s_st.state == MUSE_MEDIA_PLAYING || s_st.state == MUSE_MEDIA_PAUSED) {
        set_state(pause ? MUSE_MEDIA_PAUSED : MUSE_MEDIA_PLAYING);
    }
}

void muse_media_stop(void)
{
    s_stop = true;
    s_pause = false;
    for (int i = 0; i < 200 && s_running; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

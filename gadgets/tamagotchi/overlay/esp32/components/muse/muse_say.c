/*
 * Spoken directions. Each prompt is one whole phrase ("In 300 metres, turn
 * left"), recorded on the Mac as a 16 kHz mono WAV (scripts/gen_voice.py) and
 * kept on the card in /buddy/voice, so it sounds natural and needs no network.
 *
 * A small task plays it: it takes the speaker from the idle voice loop (the
 * lease, as Music does), writes the samples, and gives it back. A newer
 * prompt replaces one still waiting; one already playing finishes.
 */
#include "muse_say.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "muse_airplay.h"
#include "muse_audio.h"
#include "muse_media.h"
#include "muse_settings.h"
#include "muse_voice.h"

#define DIR "/sdcard/buddy/voice"

static const char *TAG = "muse_say";
static SemaphoreHandle_t s_go;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_next[40];
static int s_ready = -1;   /* the card checked: -1 not yet */

bool muse_say_ready(void)
{
    if (s_ready < 0) {
        struct stat st;
        s_ready = stat(DIR "/turn_left.wav", &st) == 0;
    }
    return s_ready > 0;
}

bool muse_say_has(const char *name)
{
    char path[80];
    struct stat st;
    snprintf(path, sizeof(path), DIR "/%s.wav", name);
    return stat(path, &st) == 0;
}

static bool speaker_busy(void)
{
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state != MUSE_MEDIA_IDLE) return true;
    muse_airplay_status_t a;
    muse_airplay_status(&a);
    return a.playing;
}

static void play(const char *name)
{
    char path[80];
    snprintf(path, sizeof(path), DIR "/%s.wav", name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "no clip %s", name);
        return;
    }
    /* RIFF, then chunks up to "data"; the clips are 16 kHz mono 16-bit. */
    uint8_t h[12], c[8];
    uint32_t data = 0;
    bool ok = fread(h, 1, 12, f) == 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4);
    while (ok) {
        if (fread(c, 1, 8, f) != 8) {
            ok = false;
            break;
        }
        uint32_t n;
        memcpy(&n, c + 4, 4);
        if (!memcmp(c, "data", 4)) {
            data = n;
            break;
        }
        fseek(f, (long)(n + (n & 1)), SEEK_CUR);
    }
    int16_t *pcm = ok ? heap_caps_malloc(MUSE_AUDIO_CHUNK * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (pcm) {
        uint32_t left = data / 2;
        while (left) {
            size_t want = left < MUSE_AUDIO_CHUNK ? left : MUSE_AUDIO_CHUNK;
            size_t got = fread(pcm, 2, want, f);
            if (!got) break;
            if (got < MUSE_AUDIO_CHUNK) memset(pcm + got, 0, (MUSE_AUDIO_CHUNK - got) * 2);
            muse_audio_write(pcm, MUSE_AUDIO_CHUNK);
            left -= (uint32_t)got;
        }
        free(pcm);
    }
    fclose(f);
}

static void say_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        char name[sizeof(s_next)];
        portENTER_CRITICAL(&s_mux);
        memcpy(name, s_next, sizeof(name));
        s_next[0] = '\0';
        portEXIT_CRITICAL(&s_mux);
        if (!name[0] || speaker_busy()) continue;
        if (!muse_voice_lease(true)) {   /* Muse is talking or listening */
            ESP_LOGI(TAG, "speaker busy: \"%s\" not said", name);
            continue;
        }
        ESP_LOGI(TAG, "saying %s", name);
        play(name);
        muse_voice_lease(false);
    }
}

void muse_say(const char *name)
{
    if (!name || !name[0] || !muse_settings_nav_voice() || muse_settings_volume() == 0 || !muse_say_ready()) return;
    if (!s_go) {
        s_go = xSemaphoreCreateBinary();
        if (!s_go || xTaskCreatePinnedToCoreWithCaps(say_task, "muse_say", 4096, NULL, 5, NULL, 1,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGW(TAG, "no task");
            return;
        }
    }
    portENTER_CRITICAL(&s_mux);
    snprintf(s_next, sizeof(s_next), "%s", name);
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_go);
}

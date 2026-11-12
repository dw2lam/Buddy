/*
 * AirPlay on the gadget: an iPhone or Mac sees "Buddy" in its AirPlay list
 * and plays to the speaker (core/airplay, a non-commercial-licence receiver).
 *
 * The receiver starts once Wi-Fi is up. When audio arrives it takes the
 * speaker the way the Music app does (muse_voice_lease, stopping the card's
 * music), opens it at 44.1 kHz stereo rather than the voice path's 16 kHz,
 * and gives it back a moment after the sender stops. Muse dances to it, and
 * the Music app shows what's playing.
 */
#include "muse_airplay.h"

#include <string.h>

#include "airplay.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "muse_audio.h"
#include "muse_media.h"
#include "muse_pixel_buddy.h"
#include "muse_settings.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "muse_airplay";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static muse_airplay_status_t s_st;
static volatile bool s_has_speaker;

static bool sink_begin(int rate)
{
    muse_media_stop();   /* the card's music gives way */
    if (!muse_voice_lease(true)) {
        return false;    /* Muse is talking: this audio waits */
    }
    muse_audio_set_rate(rate);
    s_has_speaker = true;
    ESP_LOGI(TAG, "playing at %d Hz", rate);
    return true;
}

static void sink_write(const int16_t *lr, size_t frames)
{
    muse_audio_write_stereo(lr, frames);
    static int n;
    if (++n % 8 == 0) {
        float level = airplay_level();
        muse_pixel_music(120, level);
        s_st.level = level;
    }
}

static void sink_end(void)
{
    muse_audio_set_rate(0);
    muse_pixel_music(0, 0);
    s_has_speaker = false;
    s_st.level = 0;
    muse_voice_lease(false);
    ESP_LOGI(TAG, "speaker given back");
}

static void on_event(airplay_event_t ev, const airplay_track_t *t)
{
    portENTER_CRITICAL(&s_mux);
    switch (ev) {
    case AIRPLAY_CONNECTED: s_st.connected = true; break;
    case AIRPLAY_PLAYING: s_st.connected = s_st.playing = true; break;
    case AIRPLAY_PAUSED: s_st.playing = false; break;
    case AIRPLAY_DISCONNECTED:
        s_st.connected = s_st.playing = false;
        s_st.title[0] = s_st.artist[0] = s_st.album[0] = 0;
        break;
    case AIRPLAY_TRACK:
        if (t) {
            strlcpy(s_st.title, t->title, sizeof(s_st.title));
            strlcpy(s_st.artist, t->artist, sizeof(s_st.artist));
            strlcpy(s_st.album, t->album, sizeof(s_st.album));
            s_st.duration_s = t->duration_s;
            s_st.position_s = t->position_s;
        }
        break;
    }
    s_st.seq++;
    portEXIT_CRITICAL(&s_mux);
}

/* Starts and stops the receiver as wanted, once Wi-Fi is up, then goes:
 * with AirPlay off nothing of it is left running. Its stack is in PSRAM;
 * the one flash write (the keys) happened on the caller's task. */
static volatile bool s_want;
static TaskHandle_t s_worker;

static void worker(void *arg)
{
    (void)arg;
    airplay_config_t cfg = {
        .name = "Buddy",
        .sink = { .begin = sink_begin, .write = sink_write, .end = sink_end },
        .on_event = on_event,
    };
    for (;;) {
        if (s_want && !airplay_running() && muse_wifi_connected()) {
            esp_err_t err = airplay_start(&cfg);
            if (err != ESP_OK) ESP_LOGE(TAG, "receiver didn't start: %s", esp_err_to_name(err));
        } else if (!s_want && airplay_running()) {
            airplay_stop();
            portENTER_CRITICAL(&s_mux);
            memset(&s_st, 0, sizeof(s_st));
            portEXIT_CRITICAL(&s_mux);
        }
        if (!s_want && !airplay_running()) break;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
    }
    s_worker = NULL;
    vTaskDeleteWithCaps(NULL);
}

static void want(bool on)
{
    s_want = on;
    if (on && airplay_prepare() != ESP_OK) {
        ESP_LOGW(TAG, "no pairing keys: AirPlay stays off");
        s_want = false;
        return;
    }
    if (s_worker) {
        xTaskNotifyGive(s_worker);
    } else if (on) {
        xTaskCreatePinnedToCoreWithCaps(worker, "airplay_go", 6144, NULL, 3, &s_worker, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
}

/* AirPlay runs only while the Music app is open with its switch on: at
 * boot and in the background it's off, its memory (~0.8 MB of PSRAM) and
 * Wi-Fi time given back. */
void muse_airplay_start(void) {}

void muse_airplay_app(bool open)
{
    want(open && muse_settings_airplay());
}

void muse_airplay_set(bool on)
{
    muse_settings_set_airplay(on);
    want(on);
}

bool muse_airplay_wanted(void) { return s_want; }
void muse_airplay_status(muse_airplay_status_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_st;
    portEXIT_CRITICAL(&s_mux);
    out->running = airplay_running();
    out->volume = airplay_volume();
}

void muse_airplay_play_pause(void) { airplay_play_pause(); }
void muse_airplay_next(void) { airplay_next(); }
void muse_airplay_prev(void) { airplay_prev(); }

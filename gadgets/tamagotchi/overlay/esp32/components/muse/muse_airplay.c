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
#include "esp_timer.h"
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
static int s_rate;

static bool sink_begin(int rate)
{
    muse_media_stop();   /* the card's music gives way */
    if (!muse_voice_lease(true)) {
        return false;    /* Muse is talking: this audio waits */
    }
    muse_audio_set_rate(rate);
    s_rate = rate;
    s_has_speaker = true;
    ESP_LOGI(TAG, "playing at %d Hz", rate);
    return true;
}

static void sink_write(const int16_t *lr, size_t frames)
{
    muse_audio_write_stereo(lr, frames);
    muse_np_audio(lr, frames, s_rate);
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
    muse_np_stop();
    muse_voice_lease(false);
    ESP_LOGI(TAG, "speaker given back");
}

static void art_set(muse_np_art_t a);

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
    if (ev == AIRPLAY_DISCONNECTED) art_set((muse_np_art_t){ 0 });   /* the cover goes with the sender */
}

/* The cover: decoded on the RTSP task as it arrives (~0.1-0.3 s for a
 * 600 px JPEG; the sender only waits for its reply), then left for the
 * Music app to take. */
static muse_np_art_t s_art;
static bool s_art_new;

static void art_set(muse_np_art_t a)
{
    portENTER_CRITICAL(&s_mux);
    muse_np_art_t old = s_art;
    s_art = a;
    s_art_new = true;
    s_st.seq++;
    portEXIT_CRITICAL(&s_mux);
    heap_caps_free(old.px);
}

static void on_artwork(const uint8_t *data, size_t len, bool png)
{
    muse_np_art_t a = { 0 };
    if (data && len && !png) {
        int64_t t0 = esp_timer_get_time();
        if (muse_np_decode(data, len, MUSE_AIRPLAY_ART_PX, &a)) {
            ESP_LOGI(TAG, "cover %dx%d from %u bytes in %d ms", a.w, a.h, (unsigned)len,
                     (int)((esp_timer_get_time() - t0) / 1000));
        } else {
            ESP_LOGW(TAG, "couldn't decode the cover (%u bytes)", (unsigned)len);
        }
    } else if (png) {
        ESP_LOGW(TAG, "a PNG cover: not shown");
    }
    art_set(a);
}

bool muse_airplay_art(muse_np_art_t *out)
{
    portENTER_CRITICAL(&s_mux);
    bool changed = s_art_new;
    if (changed) {
        *out = s_art;
        memset(&s_art, 0, sizeof(s_art));
        s_art_new = false;
    }
    portEXIT_CRITICAL(&s_mux);
    return changed;
}

void muse_airplay_bands(uint8_t out[MUSE_NP_BANDS]) { muse_np_bands(out); }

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
        .on_artwork = on_artwork,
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
            art_set((muse_np_art_t){ 0 });
            muse_np_stop();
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

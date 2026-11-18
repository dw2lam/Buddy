/*
 * Fish Audio text-to-speech for Muse's replies (see muse_tts.h).
 *
 * One task, made the first time it's needed, its stack in PSRAM: it POSTs
 * the text to api.fish.audio/v1/tts (the free s2.1-pro-free model, 64 kbps
 * mono MP3, "balanced" latency, ~0.7-1.2 s to the first audio) and copies the
 * reply, as it streams in, into a stream buffer the voice session drains.
 * When that's full the task waits, so TCP holds the rest back.
 *
 * A generation number tags each fetch: start and cancel bump it, and a
 * fetch that's been overtaken stops at its next chunk and writes nothing
 * more. The key is only ever sent to Fish Audio, never logged.
 */
#include "muse_tts.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "muse_mem.h"
#include "muse_settings.h"

static const char *TAG = "muse_tts";

#define URL "https://api.fish.audio/v1/tts"
#define MODEL "s2.1-pro-free"
#define STREAM_BYTES (24 * 1024)   /* ~3 s of 64 kbps MP3 between the fetch and the decoder */
#define CHUNK 1024

enum { ST_IDLE, ST_FETCHING, ST_DONE, ST_FAILED };

static StreamBufferHandle_t s_mp3;
static TaskHandle_t s_task;
static atomic_uint s_gen;          /* the fetch wanted now */
static atomic_int s_state;
static atomic_uint s_state_gen;    /* the fetch s_state is about */
static char *s_text;               /* the next fetch's text (the task takes it) */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

bool muse_tts_ready(void) { return muse_settings_tts_key_len() > 0; }

static void set_state(unsigned gen, int st)
{
    if (atomic_load(&s_gen) != gen) return;   /* overtaken: the newer fetch owns the state */
    atomic_store(&s_state_gen, gen);
    atomic_store(&s_state, st);
}

/* Copies all of data in unless the fetch is overtaken first. */
static bool push(unsigned gen, const uint8_t *data, size_t n)
{
    while (n) {
        if (atomic_load(&s_gen) != gen) return false;
        size_t sent = xStreamBufferSend(s_mp3, data, n, pdMS_TO_TICKS(50));
        data += sent;
        n -= sent;
    }
    return true;
}

static void fetch(unsigned gen, const char *text)
{
    char key[MUSE_TTS_KEY_MAX + 1], voice[MUSE_TTS_VOICE_MAX + 1];
    muse_settings_tts_key(key);
    muse_settings_tts_voice(voice);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "text", text);
    if (voice[0]) cJSON_AddStringToObject(j, "reference_id", voice);
    cJSON_AddStringToObject(j, "format", "mp3");
    cJSON_AddNumberToObject(j, "mp3_bitrate", 64);
    cJSON_AddStringToObject(j, "latency", "balanced");
    char *body = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    uint8_t *chunk = heap_caps_malloc(CHUNK, MUSE_BIG_CAPS);
    char *auth = heap_caps_malloc(sizeof(key) + 8, MUSE_BIG_CAPS);
    int status = -1, total = 0;
    int64_t t0 = esp_timer_get_time(), first = 0;
    esp_http_client_handle_t c = NULL;
    if (!body || !chunk || !auth) goto out;

    esp_http_client_config_t cfg = {
        .url = URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 15000,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    c = esp_http_client_init(&cfg);
    if (!c) goto out;
    esp_http_client_set_method(c, HTTP_METHOD_POST);
    snprintf(auth, sizeof(key) + 8, "Bearer %s", key);
    esp_http_client_set_header(c, "Authorization", auth);
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_header(c, "model", MODEL);
    int blen = (int)strlen(body);
    if (esp_http_client_open(c, blen) != ESP_OK) goto out;
    if (esp_http_client_write(c, body, blen) != blen) goto out;
    esp_http_client_fetch_headers(c);
    status = esp_http_client_get_status_code(c);
    if (status != 200) {
        int n = esp_http_client_read(c, (char *)chunk, CHUNK - 1);
        chunk[n > 0 ? n : 0] = 0;
        ESP_LOGW(TAG, "HTTP %d: %.120s", status, (char *)chunk);
        goto out;
    }
    for (;;) {
        if (atomic_load(&s_gen) != gen) break;
        int n = esp_http_client_read(c, (char *)chunk, CHUNK);
        if (n <= 0) break;
        if (!first) first = esp_timer_get_time();
        total += n;
        if (!push(gen, chunk, (size_t)n)) break;
    }
out:
    if (c) {
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
    }
    if (auth) {
        memset(auth, 0, sizeof(key) + 8);
        heap_caps_free(auth);
    }
    memset(key, 0, sizeof(key));
    heap_caps_free(chunk);
    cJSON_free(body);
    bool ok = status == 200 && total > 0;
    if (atomic_load(&s_gen) == gen) {
        ESP_LOGI(TAG, "%s: HTTP %d, %d bytes, first audio after %d ms, all after %d ms", ok ? "spoken" : "failed",
                 status, total, first ? (int)((first - t0) / 1000) : -1, (int)((esp_timer_get_time() - t0) / 1000));
    }
    set_state(gen, ok ? ST_DONE : ST_FAILED);
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        portENTER_CRITICAL(&s_mux);
        char *text = s_text;
        s_text = NULL;
        unsigned gen = atomic_load(&s_gen);
        portEXIT_CRITICAL(&s_mux);
        if (!text) continue;
        fetch(gen, text);
        heap_caps_free(text);
    }
}

void muse_tts_cancel(void)
{
    atomic_fetch_add(&s_gen, 1);
    atomic_store(&s_state, ST_IDLE);
    portENTER_CRITICAL(&s_mux);
    char *old = s_text;
    s_text = NULL;
    portEXIT_CRITICAL(&s_mux);
    heap_caps_free(old);
}

bool muse_tts_start(const char *text, size_t len)
{
    if (!muse_tts_ready() || !text || !len) return false;
    if (!s_mp3) {
        s_mp3 = xStreamBufferCreateWithCaps(STREAM_BYTES, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_mp3) return false;
    }
    if (!s_task &&
        xTaskCreatePinnedToCoreWithCaps(worker, "muse_tts", 10 * 1024, NULL, 4, &s_task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        return false;
    }
    char *copy = heap_caps_malloc(len + 1, MUSE_BIG_CAPS);
    if (!copy) return false;
    memcpy(copy, text, len);
    copy[len] = 0;
    muse_tts_cancel();   /* the earlier fetch stops writing within one wait */
    /* Empty what it left; a reset fails while it's mid-send, which it
     * leaves within 50 ms once it sees it's been overtaken. */
    for (int i = 0; i < 20 && xStreamBufferReset(s_mp3) != pdPASS; i++) vTaskDelay(pdMS_TO_TICKS(10));
    portENTER_CRITICAL(&s_mux);
    s_text = copy;
    unsigned gen = atomic_load(&s_gen);
    portEXIT_CRITICAL(&s_mux);
    atomic_store(&s_state_gen, gen);
    atomic_store(&s_state, ST_FETCHING);
    xTaskNotifyGive(s_task);
    return true;
}

size_t muse_tts_read(uint8_t *buf, size_t cap, bool *done, bool *failed)
{
    *done = *failed = false;
    if (!s_mp3) {
        *done = *failed = true;
        return 0;
    }
    size_t n = cap ? xStreamBufferReceive(s_mp3, buf, cap, 0) : 0;
    unsigned gen = atomic_load(&s_gen);
    int st = atomic_load(&s_state_gen) == gen ? atomic_load(&s_state) : ST_FETCHING;
    if ((st == ST_DONE || st == ST_FAILED) && !n && xStreamBufferIsEmpty(s_mp3)) {
        *done = true;
        *failed = st == ST_FAILED;
    } else if (st == ST_IDLE) {
        *done = *failed = true;   /* nothing asked for */
    }
    return n;
}

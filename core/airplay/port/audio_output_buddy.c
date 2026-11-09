/*
 * Buddy: the playback end of the receiver, handing audio to the host's sink
 * instead of driving its own I2S channel (upstream audio_output.c, which owns
 * I2S_NUM_0 and plays silence forever, would collide with the host's codec).
 *
 * The sink is taken when audio arrives and given back after IDLE_MS without
 * any, so music from the card and voice can have the speaker in between.
 * Latency: the host's DMA ring isn't visible from here, so the timing engine
 * uses the modelled figure (audio_output_get_hardware_latency_us).
 */
#include "audio_output.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "airplay.h"
#include "audio_receiver.h"
#include "audio_resample.h"
#include "dac.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "rtsp_server.h"

#define TAG "audio_output"
#define OUTPUT_RATE 44100
#define FRAME_SAMPLES 352
#define IDLE_MS 1500
#define HOST_LATENCY_US 40000   /* the host codec's DMA ring, about */
#define MAX_RESAMPLE_FRAMES ((size_t)((FRAME_SAMPLES + 2) * ((double)OUTPUT_RATE / 44100) + 16))

static airplay_sink_t s_sink;
static volatile bool s_running, s_flush;
static TaskHandle_t s_task;
static volatile int s_source_rate = 44100;
static volatile bool s_resample_reinit;
static volatile float s_level;
static volatile float s_dac_db;   /* a local mute lands here */

void airplay_output_set_sink(const airplay_sink_t *sink) { s_sink = *sink; }
float airplay_level(void) { return s_level; }

void dac_set_volume(float volume_db) { s_dac_db = volume_db; }
float airplay_dac_volume_db(void) { return s_dac_db; }

static void apply_volume(int16_t *buf, size_t n) {
  static int32_t cur_q15 = -1;
  int32_t target = airplay_get_volume_q15();
  if (s_dac_db <= -30.0f) target = 0;
  if (cur_q15 < 0) cur_q15 = target;
  int peak = 0;
  for (size_t i = 0; i < n; i++) {
    if ((i & 1) == 0 && cur_q15 != target) {
      int32_t diff = target - cur_q15, step = diff / 256;
      cur_q15 += step ? step : (diff > 0 ? 1 : -1);
    }
    int v = (int)(((int32_t)buf[i] * cur_q15) >> 15);
    buf[i] = (int16_t)v;
    if (v < 0) v = -v;
    if (v > peak) peak = v;
  }
  float level = (float)peak / 22000.0f;
  s_level = level > 1 ? 1 : level;
}

static void playback_task(void *arg) {
  (void)arg;
  int16_t *pcm = heap_caps_malloc((FRAME_SAMPLES + 1) * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  int16_t *rs = heap_caps_malloc(MAX_RESAMPLE_FRAMES * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
  bool open = false;
  int64_t last_audio = 0;
  while (s_running && pcm && rs) {
    if (s_resample_reinit) {
      s_resample_reinit = false;
      audio_resample_init((uint32_t)s_source_rate, OUTPUT_RATE, 2);
    }
    if (s_flush) {
      s_flush = false;
      audio_resample_reset();
    }
    size_t n = audio_receiver_read(pcm, FRAME_SAMPLES + 1);
    int64_t now = esp_timer_get_time();
    if (n == 0) {
      if (open && now - last_audio > IDLE_MS * 1000LL) {
        if (s_sink.end) s_sink.end();
        open = false;
        s_level = 0;
      }
      vTaskDelay(pdMS_TO_TICKS(open ? 2 : 20));
      continue;
    }
    last_audio = now;
    if (!open) {
      open = !s_sink.begin || s_sink.begin(OUTPUT_RATE);
      if (!open) {
        vTaskDelay(pdMS_TO_TICKS(50));   /* the speaker is busy: this audio is dropped */
        continue;
      }
    }
    int16_t *out = pcm;
    size_t frames = n;
    if (audio_resample_is_active()) {
      frames = audio_resample_process(pcm, n, rs, MAX_RESAMPLE_FRAMES);
      out = rs;
    }
    apply_volume(out, frames * 2);
    if (s_sink.write) s_sink.write(out, frames);
  }
  if (open && s_sink.end) s_sink.end();
  s_level = 0;
  free(pcm);
  free(rs);
  s_task = NULL;
  vTaskDelete(NULL);
}

esp_err_t audio_output_init(void) {
  audio_resample_init(44100, OUTPUT_RATE, 2);
  return ESP_OK;
}

void audio_output_start(void) {
  if (s_task) return;
  s_running = true;
  xTaskCreatePinnedToCore(playback_task, "audio_play", 4096, NULL, AUDIO_PLAYBACK_TASK_PRIORITY, &s_task, 1);
}

void audio_output_stop(void) {
  s_running = false;
  for (int i = 0; s_task && i < 40; i++) vTaskDelay(pdMS_TO_TICKS(50));
}

esp_err_t audio_output_write(const void *data, size_t bytes, TickType_t wait) {
  (void)wait;
  if (s_sink.write) s_sink.write(data, bytes / 4);
  return ESP_OK;
}

void audio_output_set_sample_rate(uint32_t rate) { (void)rate; }
void audio_output_flush(void) { s_flush = true; }

void audio_output_set_source_rate(int rate) {
  if (rate > 0 && rate != s_source_rate) {
    s_source_rate = rate;
    s_resample_reinit = true;
  }
}

uint32_t audio_output_get_hardware_latency_us(void) { return HOST_LATENCY_US; }

bool audio_output_get_pipeline_us(int64_t *now_us, uint32_t *pipeline_us) {
  (void)now_us;
  (void)pipeline_us;
  return false;
}

uint32_t audio_output_get_underruns(void) { return 0; }
bool audio_output_channel_mode_locked(void) { return true; }
bool audio_output_channel_mode_in_dsp(void) { return false; }
audio_channel_mode_t audio_output_cycle_channel_mode(void) { return AUDIO_CHANNEL_STEREO; }
void audio_output_set_channel_mode(audio_channel_mode_t mode) { (void)mode; }
audio_channel_mode_t audio_output_get_channel_mode(void) { return AUDIO_CHANNEL_STEREO; }

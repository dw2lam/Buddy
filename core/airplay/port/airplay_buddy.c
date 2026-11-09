/*
 * Buddy: starting and stopping the receiver, and its events, for a host that
 * already has Wi-Fi, NVS and a speaker (upstream main.c does this for a
 * board that's nothing but an AirPlay receiver).
 */
#include "airplay.h"

#include <stdio.h>
#include <string.h>

#include "audio_output.h"
#include "audio_receiver.h"
#include "dacp_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "hap.h"
#include "mdns_airplay.h"
#include "playback_control.h"
#include "ptp_clock.h"
#include "rtsp_events.h"
#include "rtsp_server.h"
#include "settings.h"
#include "wifi.h"

static const char *TAG = "airplay";

void airplay_output_set_sink(const airplay_sink_t *sink);
void airplay_settings_set_name(const char *name);

static airplay_config_t s_cfg;
static bool s_ready, s_running;

void wifi_get_mac_str(char *mac_str, size_t len) {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void on_rtsp(rtsp_event_t event, const rtsp_event_data_t *data, void *arg) {
  (void)arg;
  if (!s_cfg.on_event) return;
  switch (event) {
  case RTSP_EVENT_CLIENT_CONNECTED: s_cfg.on_event(AIRPLAY_CONNECTED, NULL); break;
  case RTSP_EVENT_PLAYING: s_cfg.on_event(AIRPLAY_PLAYING, NULL); break;
  case RTSP_EVENT_PAUSED: s_cfg.on_event(AIRPLAY_PAUSED, NULL); break;
  case RTSP_EVENT_DISCONNECTED: s_cfg.on_event(AIRPLAY_DISCONNECTED, NULL); break;
  case RTSP_EVENT_METADATA: {
    if (!data) break;
    airplay_track_t t = {
        .duration_s = data->metadata.duration_secs,
        .position_s = data->metadata.position_secs,
    };
    strlcpy(t.title, data->metadata.title, sizeof(t.title));
    strlcpy(t.artist, data->metadata.artist, sizeof(t.artist));
    strlcpy(t.album, data->metadata.album, sizeof(t.album));
    s_cfg.on_event(AIRPLAY_TRACK, &t);
    break;
  }
  }
}

esp_err_t airplay_start(const airplay_config_t *config) {
  if (s_running) return ESP_OK;
  s_cfg = *config;
  airplay_settings_set_name(config->name);
  airplay_output_set_sink(&config->sink);
  if (!s_ready) {
    /* Once: PTP, the pairing keys (NVS, on this task), the receiver, mDNS. */
    esp_err_t err = ptp_clock_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
      ESP_LOGE(TAG, "PTP clock: %s", esp_err_to_name(err));
      return err;
    }
    if ((err = hap_init()) != ESP_OK) return err;
    if ((err = audio_receiver_init()) != ESP_OK) return err;
    if ((err = audio_output_init()) != ESP_OK) return err;
    if ((err = playback_control_init()) != ESP_OK) return err;
    mdns_airplay_init();
    rtsp_events_register(on_rtsp, NULL);
    s_ready = true;
  }
  audio_output_start();
  esp_err_t err = rtsp_server_start();
  if (err != ESP_OK) {
    audio_output_stop();
    return err;
  }
  playback_control_set_source(PLAYBACK_SOURCE_AIRPLAY);
  s_running = true;
  ESP_LOGI(TAG, "ready as \"%s\"", config->name ? config->name : "?");
  return ESP_OK;
}

void airplay_stop(void) {
  if (!s_running) return;
  rtsp_server_stop();
  audio_output_stop();
  playback_control_set_source(PLAYBACK_SOURCE_NONE);
  s_running = false;
}

bool airplay_running(void) { return s_running; }

float airplay_volume(void) {
  int32_t q = airplay_get_volume_q15();
  return (float)q / 32768.0f;
}

void airplay_play_pause(void) { dacp_send_playpause(); }
void airplay_next(void) { dacp_send_next(); }
void airplay_prev(void) { dacp_send_prev(); }

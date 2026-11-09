/*
 * Buddy: the receiver's settings, kept in RAM.
 *
 * Upstream keeps these in NVS and writes them from the RTSP connection task.
 * Here that task's stack is in PSRAM, which a flash write can't run on, and
 * the host firmware owns NVS anyway: the name comes from the host
 * (airplay_set_name) and the sender restates the volume every session.
 */
#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_mac.h"

static float g_volume_db = -15.0f;
static bool g_volume_loaded;
static char g_name[64] = SETTINGS_DEFAULT_DEVICE_NAME;

void airplay_settings_set_name(const char *name) {
  if (name && *name) {
    strlcpy(g_name, name, sizeof(g_name));
  }
}

esp_err_t settings_init(void) { return ESP_OK; }

esp_err_t settings_get_volume(float *volume_db) {
  if (!volume_db) {
    return ESP_ERR_INVALID_ARG;
  }
  if (!g_volume_loaded) {
    return ESP_ERR_NOT_FOUND;
  }
  *volume_db = g_volume_db;
  return ESP_OK;
}

esp_err_t settings_set_volume(float volume_db) {
  g_volume_db = volume_db;
  g_volume_loaded = true;
  return ESP_OK;
}

esp_err_t settings_persist_volume(void) { return ESP_OK; }

esp_err_t settings_get_device_name(char *name, size_t len) {
  if (!name || !len) {
    return ESP_ERR_INVALID_ARG;
  }
  strlcpy(name, g_name, len);
  return ESP_OK;
}

esp_err_t settings_get_channel_mode(uint8_t *mode) {
  (void)mode;
  return ESP_ERR_NOT_FOUND;
}

esp_err_t settings_set_channel_mode(uint8_t mode) {
  (void)mode;
  return ESP_OK;
}

void settings_device_name_to_hostname(const char *name, char *out, size_t out_len) {
  if (!out || out_len < 2) {
    return;
  }
  size_t j = 0;
  for (size_t i = 0; name && name[i] && j < out_len - 1; i++) {
    char c = name[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
      out[j++] = c;
    } else if (j > 0 && out[j - 1] != '-') {
      out[j++] = '-';
    }
  }
  while (j > 0 && out[j - 1] == '-') {
    j--;
  }
  if (j == 0) {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(out, out_len, "buddy-airplay-%02x%02x%02x", mac[3], mac[4], mac[5]);
    return;
  }
  out[j] = '\0';
}

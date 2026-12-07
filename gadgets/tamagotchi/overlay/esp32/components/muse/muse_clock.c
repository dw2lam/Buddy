/*
 * The time of day: set over the network (SNTP) once Wi-Fi is up, in the
 * local time zone the weather reports (Open-Meteo's offset for where the
 * gadget is). That's a fixed offset, refreshed with each forecast, so summer
 * time comes in with the next one.
 */
#include "muse_clock.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>

#include "buddy_weather.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "muse_settings.h"
#include "muse_wifi.h"

static const char *TAG = "muse_clock";
static bool s_started;
static int32_t s_offset = INT32_MIN;

/* A POSIX TZ for a fixed offset east of UTC: "<+0100>-1", "<-0500>5". */
static void set_zone(int32_t offset_s)
{
    if (offset_s == s_offset) return;
    s_offset = offset_s;
    int m = offset_s / 60, a = m < 0 ? -m : m;
    char tz[24];
    snprintf(tz, sizeof(tz), "<%c%02d%02d>%c%d:%02d", m < 0 ? '-' : '+', a / 60, a % 60, m < 0 ? '+' : '-', a / 60, a % 60);
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "zone %s", tz);
}

void muse_clock_tick(void)
{
    if (!s_started && muse_wifi_connected()) {
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        cfg.start = true;
        if (esp_netif_sntp_init(&cfg) == ESP_OK) {
            s_started = true;
            ESP_LOGI(TAG, "syncing the time");
        }
    }
    static buddy_weather_t w;
    if (buddy_weather_get(&w) && w.tz[0]) set_zone(w.utc_offset_s);
}

bool muse_clock_now(struct tm *out)
{
    time_t now = time(NULL);
    if (now < 1700000000) return false;   /* not set yet */
    localtime_r(&now, out);
    return s_offset != INT32_MIN;          /* and only once the zone is known */
}

static int h12(int hour) { return hour % 12 ? hour % 12 : 12; }

void muse_clock_hm(char *b, size_t n, int hour, int min)
{
    if (muse_settings_24h()) snprintf(b, n, "%02d:%02d", hour, min);
    else snprintf(b, n, "%d:%02d", h12(hour), min);
}

void muse_clock_hm_ampm(char *b, size_t n, int hour, int min)
{
    if (muse_settings_24h()) snprintf(b, n, "%02d:%02d", hour, min);
    else snprintf(b, n, "%d:%02d %s", h12(hour), min, hour < 12 ? "AM" : "PM");
}

void muse_clock_hour(char *b, size_t n, int hour)
{
    if (muse_settings_24h()) snprintf(b, n, "%02d", hour);
    else snprintf(b, n, "%d%s", h12(hour), hour < 12 ? "AM" : "PM");
}

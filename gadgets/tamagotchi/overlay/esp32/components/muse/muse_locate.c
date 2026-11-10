/*
 * Where the gadget is without GPS: the Wi-Fi access points it can hear,
 * looked up in BeaconDB (https://beacondb.net, an open community database,
 * no key), which also falls back to the IP address. Tens of metres where the
 * area is mapped, a town otherwise. Until the GPS module is fitted, Maps and
 * the weather use this.
 *
 * What goes out: the BSSIDs and signal strengths of the access points heard
 * (never their names), leaving out hidden ones and those whose name ends in
 * _nomap (the convention for "don't map me").
 */
#include "muse_locate.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "muse_wifi.h"

#define URL "https://api.beacondb.net/v1/geolocate"
#define APS_MAX 30
#define EVERY_US (120LL * 1000000)
#define BODY_MAX 512

static const char *TAG = "muse_locate";
static TaskHandle_t s_task;
static int64_t s_last_try;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool valid;
    double lat, lon;
    float acc;
    int64_t at;
} s_fix;

static char *post(const char *body)
{
    esp_http_client_config_t cfg = {
        .url = URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
        .user_agent = "BuddyGadget/1.0 (ESP32 offline maps)",
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return NULL;
    esp_http_client_set_header(c, "Content-Type", "application/json");
    char *out = NULL;
    int len = (int)strlen(body);
    if (esp_http_client_open(c, len) == ESP_OK && esp_http_client_write(c, body, len) == len &&
        esp_http_client_fetch_headers(c) >= 0) {
        int status = esp_http_client_get_status_code(c);
        out = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        int n = 0, r;
        while (out && (r = esp_http_client_read(c, out + n, BODY_MAX - 1 - n)) > 0) n += r;
        if (out) out[n] = '\0';
        if (status != 200) {
            ESP_LOGW(TAG, "HTTP %d: %.80s", status, out ? out : "");
            free(out);
            out = NULL;
        }
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return out;
}

static void locate_once(void)
{
    muse_wifi_bssid_t *aps = heap_caps_malloc(sizeof(*aps) * APS_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *body = heap_caps_malloc(APS_MAX * 80 + 64, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!aps || !body) goto done;
    int n = muse_wifi_scan_bssids(aps, APS_MAX), used = 0;
    int len = snprintf(body, 64, "{\"considerIp\":true,\"wifiAccessPoints\":[");
    for (int i = 0; i < n; i++) {
        if (aps[i].nomap) continue;
        const uint8_t *b = aps[i].bssid;
        len += snprintf(body + len, 80, "%s{\"macAddress\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"signalStrength\":%d,\"channel\":%u}",
                        used ? "," : "", b[0], b[1], b[2], b[3], b[4], b[5], aps[i].rssi, aps[i].channel);
        used++;
    }
    snprintf(body + len, 4, "]}");
    char *reply = post(body);
    cJSON *j = reply ? cJSON_Parse(reply) : NULL;
    cJSON *loc = cJSON_GetObjectItem(j, "location");
    cJSON *lat = cJSON_GetObjectItem(loc, "lat"), *lng = cJSON_GetObjectItem(loc, "lng"), *acc = cJSON_GetObjectItem(j, "accuracy");
    if (cJSON_IsNumber(lat) && cJSON_IsNumber(lng)) {
        portENTER_CRITICAL(&s_lock);
        s_fix.valid = true;
        s_fix.lat = lat->valuedouble;
        s_fix.lon = lng->valuedouble;
        s_fix.acc = cJSON_IsNumber(acc) ? (float)acc->valuedouble : 5000;
        s_fix.at = esp_timer_get_time();
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "fixed from %d access points, within %.0f m", used, (double)s_fix.acc);
    } else {
        ESP_LOGW(TAG, "no fix (%d access points heard)", n);
    }
    cJSON_Delete(j);
    free(reply);
done:
    free(aps);
    free(body);
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (muse_wifi_connected()) locate_once();
    }
}

void muse_locate_request(void) { muse_locate_request_within(EVERY_US / 1000000); }

void muse_locate_request_within(int secs)
{
    int64_t now = esp_timer_get_time();
    if (secs < 15) secs = 15;   /* BeaconDB is a community service: never hammered */
    if (s_last_try && now - s_last_try < secs * 1000000LL) return;
    if (!muse_wifi_connected()) return;
    s_last_try = now;
    if (!s_task &&
        xTaskCreatePinnedToCoreWithCaps(task, "locate", 6144, NULL, 2, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        return;
    }
    xTaskNotifyGive(s_task);
}

bool muse_locate_get(double *lat, double *lon, float *acc_m, int *age_s)
{
    portENTER_CRITICAL(&s_lock);
    bool ok = s_fix.valid;
    if (ok) {
        *lat = s_fix.lat;
        *lon = s_fix.lon;
        if (acc_m) *acc_m = s_fix.acc;
        if (age_s) *age_s = (int)((esp_timer_get_time() - s_fix.at) / 1000000);
    }
    portEXIT_CRITICAL(&s_lock);
    return ok;
}

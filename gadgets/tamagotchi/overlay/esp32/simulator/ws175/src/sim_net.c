/*
 * The network, through the Mac: esp_http_client on libcurl and SNTP.
 *
 * Requests only go out while the simulated Wi-Fi is joined and online
 * (otherwise they fail to connect, as on the board), so Weather, City search
 * (Open-Meteo geocoding / Nominatim) and online routing hit the real services.
 *
 * Wi-Fi positioning (BeaconDB) is answered locally by default with the
 * board's position from the panel (within ~40 m), since the simulator's access
 * points are made up and BeaconDB can't know them; "sim.wifiloc=real" sends it
 * to BeaconDB for real (it then places you by the Mac's IP).
 */
#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "muse_wifi.h"
#include "sim.h"

static const char *TAG = "sim_net";

void sim_net_init(void)
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
}
bool g_sim_wifiloc_real;

struct sim_http_client {
    char *url;
    char ua[128];
    esp_http_client_method_t method;
    int timeout_ms;
    struct curl_slist *headers;
    char *body;
    size_t body_len, body_cap;
    char *resp;
    size_t resp_len, resp_cap, pos;
    long status;
    bool done, failed;
    http_event_handle_cb handler;
    void *user_data;
};

static bool online(void)
{
    return muse_wifi_connected() && g_sim.net_online;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg)
{
    struct sim_http_client *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->url = strdup(cfg->url ? cfg->url : "");
    snprintf(c->ua, sizeof(c->ua), "%s", cfg->user_agent ? cfg->user_agent : "ESP32 HTTP Client/1.0");
    c->method = cfg->method;
    c->timeout_ms = cfg->timeout_ms ? cfg->timeout_ms : 5000;
    c->handler = cfg->event_handler;
    c->user_data = cfg->user_data;
    return c;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *k, const char *v)
{
    char line[512];
    snprintf(line, sizeof(line), "%s: %s", k, v);
    c->headers = curl_slist_append(c->headers, line);
    return ESP_OK;
}

esp_err_t esp_http_client_set_url(esp_http_client_handle_t c, const char *url)
{
    free(c->url);
    c->url = strdup(url);
    return ESP_OK;
}

esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, esp_http_client_method_t m)
{
    c->method = m;
    return ESP_OK;
}

static void append(char **buf, size_t *len, size_t *cap, const void *data, size_t n)
{
    if (*len + n + 1 > *cap) {
        *cap = (*len + n + 1) * 2;
        *buf = realloc(*buf, *cap);
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
}

esp_err_t esp_http_client_get_url(esp_http_client_handle_t c, char *url, const int len)
{
    if (!c || !url || len <= 0) return ESP_ERR_INVALID_ARG;
    snprintf(url, (size_t)len, "%s", c->url);
    return ESP_OK;
}

esp_err_t esp_http_client_delete_header(esp_http_client_handle_t c, const char *key)
{
    size_t kl = strlen(key);
    struct curl_slist *kept = NULL;
    for (struct curl_slist *h = c->headers; h; h = h->next) {
        if (!strncasecmp(h->data, key, kl) && h->data[kl] == ':') continue;
        kept = curl_slist_append(kept, h->data);
    }
    curl_slist_free_all(c->headers);
    c->headers = kept;
    return ESP_OK;
}

esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c)
{
    (void)c;
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *data, int len)
{
    c->body_len = 0;
    append(&c->body, &c->body_len, &c->body_cap, data, (size_t)len);
    return ESP_OK;
}

static size_t on_data(char *p, size_t sz, size_t n, void *ud)
{
    struct sim_http_client *c = ud;
    append(&c->resp, &c->resp_len, &c->resp_cap, p, sz * n);
    return sz * n;
}

/* BeaconDB, answered with where the panel says the board is. */
static bool local_beacondb(struct sim_http_client *c)
{
    if (g_sim_wifiloc_real || !strstr(c->url, "beacondb")) return false;
    char out[256];
    if (g_sim.gps_lat == 0 && g_sim.gps_lon == 0) {
        c->status = 404;
        snprintf(out, sizeof(out), "{\"error\":{\"code\":404,\"message\":\"Not found\"}}");
    } else {
        c->status = 200;
        /* Wi-Fi positioning lands within tens of metres. */
        double j = ((double)(arc4random() % 2001) / 1000.0 - 1) * 0.0002;
        snprintf(out, sizeof(out), "{\"location\":{\"lat\":%.6f,\"lng\":%.6f},\"accuracy\":%.1f}", g_sim.gps_lat + j,
                 g_sim.gps_lon - j, 38.0);
    }
    append(&c->resp, &c->resp_len, &c->resp_cap, out, strlen(out));
    ESP_LOGI(TAG, "BeaconDB (simulated): %s", out);
    return true;
}

static esp_err_t perform(struct sim_http_client *c)
{
    if (c->done) return c->failed ? ESP_FAIL : ESP_OK;
    c->done = true;
    if (!online()) {
        c->failed = true;
        ESP_LOGW(TAG, "no network: %.80s", c->url);
        return ESP_ERR_HTTP_CONNECT;
    }
    if (local_beacondb(c)) return ESP_OK;
    CURL *h = curl_easy_init();
    if (!h) {
        c->failed = true;
        return ESP_FAIL;
    }
    curl_easy_setopt(h, CURLOPT_URL, c->url);
    curl_easy_setopt(h, CURLOPT_USERAGENT, c->ua);
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, (long)c->timeout_ms);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, c);
    curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "identity");
    if (c->headers) curl_easy_setopt(h, CURLOPT_HTTPHEADER, c->headers);
    if (c->method == HTTP_METHOD_POST || c->body_len) {
        curl_easy_setopt(h, CURLOPT_POST, 1L);
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, c->body ? c->body : "");
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)c->body_len);
    }
    int64_t t0 = sim_uptime_us();
    CURLcode rc = curl_easy_perform(h);
    if (rc == CURLE_OK) {
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &c->status);
        ESP_LOGI(TAG, "%s %.90s -> %ld, %zu bytes in %d ms", c->method == HTTP_METHOD_POST ? "POST" : "GET", c->url,
                 c->status, c->resp_len, (int)((sim_uptime_us() - t0) / 1000));
    } else {
        ESP_LOGW(TAG, "%.90s: %s", c->url, curl_easy_strerror(rc));
        c->failed = true;
    }
    curl_easy_cleanup(h);
    return c->failed ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len)
{
    if (!online()) {
        ESP_LOGW(TAG, "open: no network");
        return ESP_ERR_HTTP_CONNECT;
    }
    c->body_len = 0;
    if (write_len <= 0 && c->method != HTTP_METHOD_POST) return perform(c);
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *buf, int len)
{
    append(&c->body, &c->body_len, &c->body_cap, buf, (size_t)len);
    return len;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    if (perform(c) != ESP_OK) return -1;
    return (int64_t)c->resp_len;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c) { return (int)c->status; }
int64_t esp_http_client_get_content_length(esp_http_client_handle_t c) { return (int64_t)c->resp_len; }
bool esp_http_client_is_chunked_response(esp_http_client_handle_t c) { (void)c; return false; }

int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len)
{
    if (!c->done && perform(c) != ESP_OK) return -1;
    size_t left = c->resp_len - c->pos;
    size_t n = left < (size_t)len ? left : (size_t)len;
    if (n) memcpy(buf, c->resp + c->pos, n);
    c->pos += n;
    return (int)n;
}

int esp_http_client_read_response(esp_http_client_handle_t c, char *buf, int len)
{
    return esp_http_client_read(c, buf, len);
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    return c->done && c->pos >= c->resp_len;
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    esp_err_t err = perform(c);
    if (err == ESP_OK && c->handler) {
        esp_http_client_event_t ev = { .event_id = HTTP_EVENT_ON_DATA, .client = c, .data = c->resp,
                                       .data_len = (int)c->resp_len, .user_data = c->user_data };
        if (c->resp_len) c->handler(&ev);
        ev.event_id = HTTP_EVENT_ON_FINISH;
        ev.data = NULL;
        ev.data_len = 0;
        c->handler(&ev);
    }
    return err;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    (void)c;
    return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    if (!c) return ESP_OK;
    free(c->url);
    free(c->body);
    free(c->resp);
    curl_slist_free_all(c->headers);
    free(c);
    return ESP_OK;
}

/* ---- SNTP ---- */

int sim_gettimeofday(struct timeval *tv, void *tz);
static esp_sntp_time_cb_t s_sync_cb;
static bool s_sntp;

static void *sntp_task(void *arg)
{
    (void)arg;
    pthread_setname_np("sntp");
    while (!online()) sim_sleep_us(1000000);
    sim_sleep_us(400000);   /* a round trip to pool.ntp.org */
    g_sim.rtc_synced = true;
    ESP_LOGI(TAG, "SNTP: time set (the Mac's clock%s)", g_sim.rtc_offset_s ? " plus the panel's offset" : "");
    if (s_sync_cb) {
        struct timeval tv;
        sim_gettimeofday(&tv, NULL);
        s_sync_cb(&tv);
    }
    return NULL;
}

int sim_gettimeofday(struct timeval *tv, void *tz);

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    if (s_sntp) return ESP_ERR_INVALID_STATE;
    s_sntp = true;
    s_sync_cb = config->sync_cb;
    pthread_t th;
    pthread_create(&th, NULL, sntp_task, NULL);
    pthread_detach(th);
    return ESP_OK;
}

esp_err_t esp_netif_sntp_start(void) { return ESP_OK; }
void esp_netif_sntp_deinit(void) { s_sntp = false; }
esp_err_t esp_netif_sntp_sync_wait(uint32_t ticks)
{
    int64_t until = sim_uptime_us() + (int64_t)ticks * 1000;
    while (!g_sim.rtc_synced && sim_uptime_us() < until) sim_sleep_us(10000);
    return g_sim.rtc_synced ? ESP_OK : ESP_ERR_TIMEOUT;
}

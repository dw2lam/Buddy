/* The networked half: finds where we are, fetches, caches, and hands the
 * result to readers. Parsing is in buddy_weather_parse.c. */
#include "buddy_weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "buddy_weather";

#define STACK_BYTES     8192    /* a TLS handshake runs on it */
#define BODY_MAX        (16 * 1024)     /* a forecast is ~2 KB, the cache a little more */
#define BLOCKED_MS      5000    /* offline or paused: look again this often */
#define RETRY_MS        30000   /* first retry; doubles up to the refresh period */
#define IP_EVERY_MS     (3 * 3600 * 1000LL)     /* re-ask where we are this often */
#define NAME_KM         30      /* a GPS fix this near the IP city keeps its name */
#define CLOCK_SET       1735689600      /* 2025-01-01: below this the clock isn't set */

/*
 * IP geolocation: ip-api.com, free with no key for non-commercial use, which
 * a personal gadget is. The free tier is plain HTTP only, so the answer could
 * be read or altered on the way; all it carries is a rough city, which the
 * ISP already knows, and a forged one only gives the wrong forecast. It's the
 * fallback anyway: a GPS fix is used whenever there is one.
 */
#define IP_URL "http://ip-api.com/json/?fields=status,lat,lon,city"
#define FORECAST_URL "https://api.open-meteo.com/v1/forecast"

typedef struct {
    double lat, lon;
    char name[40];
    bool valid;
} place_t;

/* In PSRAM: internal RAM is scarce and none of this is hot. */
typedef struct {
    buddy_weather_t data;       /* what readers get, under s_lock */
    buddy_weather_t next;       /* being built */
    char url[768];
    char path[96];
    place_t ip;                 /* names GPS fixes; this boot's lookup or the cached place */
    int64_t ip_at_ms;           /* uptime of this boot's lookup, -1 none */
    place_t last;               /* where the last good forecast was for */
} state_t;

static buddy_weather_config_t s_cfg;
static state_t *s;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static volatile bool s_have;

static int64_t uptime_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static double km_between(double lat1, double lon1, double lat2, double lon2)
{
    /* Flat-earth is fine at tens of km. */
    const double rad = M_PI / 180;
    double x = (lon2 - lon1) * rad * cos((lat1 + lat2) / 2 * rad);
    double y = (lat2 - lat1) * rad;
    return 6371 * sqrt(x * x + y * y);
}

/* GET into a PSRAM buffer, NUL-terminated; NULL on any failure. */
static char *http_get(const char *url, const char *what)
{
    const bool tls = strncmp(url, "https:", 6) == 0;
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 10000,
        .buffer_size = 1024,
        /* The request line carries the whole query (~550 bytes) and has to
         * fit in the transmit buffer, with the headers. */
        .buffer_size_tx = 1024,
        .user_agent = "buddy_weather",
        .crt_bundle_attach = tls ? esp_crt_bundle_attach : NULL,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return NULL;
    }
    char *body = NULL;
    int status = 0;
    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s: %s", what, esp_err_to_name(err));
    } else if (esp_http_client_fetch_headers(c) < 0) {
        ESP_LOGW(TAG, "%s: no response", what);
    } else if ((status = esp_http_client_get_status_code(c)) != 200) {
        /* ip-api answers 429 past 45 a minute; Open-Meteo 400 with a reason. */
        ESP_LOGW(TAG, "%s: HTTP %d", what, status);
    } else if ((body = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) != NULL) {
        int len = 0, n;
        while ((n = esp_http_client_read(c, body + len, BODY_MAX - 1 - len)) > 0) {
            len += n;
        }
        body[len] = 0;
        if (n < 0 || !esp_http_client_is_complete_data_received(c)) {
            ESP_LOGW(TAG, "%s: response cut short (%d bytes)", what, len);
            free(body);
            body = NULL;
        }
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return body;
}

/* GPS, else IP geolocation, else wherever worked last (from the cache after
 * a reboot). Needs nothing from the user. */
static bool locate(double *lat, double *lon, char *name, size_t n, bool *gps)
{
    double la, lo;
    name[0] = 0;
    if (s_cfg.location && s_cfg.location(&la, &lo)) {
        *lat = la;
        *lon = lo;
        *gps = true;
        const char *named = s_cfg.location_name ? s_cfg.location_name() : NULL;
        if (named && named[0]) {
            snprintf(name, n, "%s", named);
        } else if (s->ip.valid && km_between(la, lo, s->ip.lat, s->ip.lon) < NAME_KM) {
            snprintf(name, n, "%s", s->ip.name);
        }
        return true;
    }
    *gps = false;
    int64_t now = uptime_ms();
    if (s->ip_at_ms < 0 || now - s->ip_at_ms > IP_EVERY_MS) {
        char *body = http_get(IP_URL, "ip-api");
        place_t p = { 0 };
        if (body && buddy_weather_parse_place(body, &p.lat, &p.lon, p.name, sizeof(p.name))) {
            p.valid = true;
            s->ip = p;
            s->ip_at_ms = now;
            ESP_LOGI(TAG, "located by IP: %s", p.name[0] ? p.name : "(no city)");
        }
        free(body);
    }
    const place_t *p = s->ip_at_ms >= 0 ? &s->ip : &s->last;
    if (!p->valid) {
        return false;
    }
    *lat = p->lat;
    *lon = p->lon;
    snprintf(name, n, "%s", p->name);
    return true;
}

static void publish(buddy_weather_t *w)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    buddy_weather_set_units(w, s_cfg.fahrenheit);  /* switched while fetching, or cached */
    s->data = *w;
    s_have = true;
    xSemaphoreGive(s_lock);
}

/* Written beside, then swapped in: FAT's rename won't replace a file, so the
 * old one goes first and load_cache() also looks for the .tmp. */
static void save_cache(const buddy_weather_t *w, const char *forecast)
{
    char *json = buddy_weather_cache_encode(w, forecast);
    if (!json) {
        return;
    }
    char tmp[sizeof(s->path) + 4];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s->path);
    FILE *f = fopen(tmp, "w");
    bool ok = f && fputs(json, f) >= 0;
    if (f && fclose(f) != 0) {
        ok = false;
    }
    if (ok) {
        remove(s->path);
        ok = rename(tmp, s->path) == 0;
    }
    if (!ok) {
        ESP_LOGD(TAG, "cache not written to %s", s->path);   /* no card, most likely */
    }
    cJSON_free(json);
}

static bool load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }
    char *buf = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t len = buf ? fread(buf, 1, BODY_MAX - 1, f) : 0;
    fclose(f);
    bool ok = false;
    if (buf) {
        buf[len] = 0;
        ok = buddy_weather_cache_decode(buf, &s->next);
        free(buf);
    }
    return ok;
}

static bool load_cache(void)
{
    char tmp[sizeof(s->path) + 4];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s->path);
    if (!load_file(s->path) && !load_file(tmp)) {
        return false;
    }
    buddy_weather_t *w = &s->next;
    w->fetched_ms = -1;
    s->last = (place_t){ .lat = w->lat, .lon = w->lon, .valid = true };
    snprintf(s->last.name, sizeof(s->last.name), "%s", w->place);
    if (w->place[0] && s->ip_at_ms < 0) {
        s->ip = s->last;    /* names GPS fixes until IP lookup answers */
    }
    publish(w);
    ESP_LOGI(TAG, "cached: %s, %.0f %s", w->place[0] ? w->place : "last place", s->data.temp,
             buddy_weather_code_name(w->code));
    return true;
}

static bool fetch(void)
{
    double lat, lon;
    char name[sizeof(s->next.place)];
    bool gps;
    if (!locate(&lat, &lon, name, sizeof(name), &gps)) {
        ESP_LOGW(TAG, "no location yet");
        return false;
    }
    /* Two decimals is about a kilometre: plenty for weather, and no closer a
     * position goes over the wire or onto the card. */
    lat = round(lat * 100) / 100;
    lon = round(lon * 100) / 100;
    const bool f = s_cfg.fahrenheit;
    snprintf(s->url, sizeof(s->url), FORECAST_URL "?latitude=%.2f&longitude=%.2f%s" BUDDY_WEATHER_QUERY,
             lat, lon, f ? "&temperature_unit=fahrenheit&wind_speed_unit=mph" : "");
    char *body = http_get(s->url, "open-meteo");
    if (!body) {
        return false;
    }
    buddy_weather_t *w = &s->next;
    if (!buddy_weather_parse(body, w)) {
        ESP_LOGW(TAG, "unexpected forecast: %.80s", body);
        free(body);
        return false;
    }
    w->lat = lat;
    w->lon = lon;
    snprintf(w->place, sizeof(w->place), "%s", name);
    w->from_gps = gps;
    w->fetched_ms = uptime_ms();
    s->last = (place_t){ .lat = lat, .lon = lon, .valid = true };
    snprintf(s->last.name, sizeof(s->last.name), "%s", name);
    if (s->path[0]) {
        save_cache(w, body);
    }
    free(body);
    publish(w);
    ESP_LOGI(TAG, "%s: %.1f %s, %s", name[0] ? name : (gps ? "GPS" : "here"), w->temp,
             f ? "F" : "C", buddy_weather_code_name(w->code));
    return true;
}

static void weather_task(void *arg)
{
    (void)arg;
    const int64_t every = (int64_t)s_cfg.refresh_min * 60000;
    int64_t due = 0;    /* uptime ms of the next fetch */
    int fails = 0;
    for (;;) {
        const bool paused = s_cfg.paused && s_cfg.paused();
        /* The card may mount after we start, so keep looking until there's
         * something; not while paused, so a sleeping card stays asleep. */
        if (!s_have && s->path[0] && !paused && load_cache()) {
            int64_t age = buddy_weather_age_s(&s->data);
            if (age >= 0 && age * 1000 < every) {
                due = uptime_ms() + every - age * 1000;
            }
        }
        int64_t wait = due - uptime_ms();
        if (wait <= 0) {
            if (paused || !s_cfg.online()) {
                wait = BLOCKED_MS;
            } else if (fetch()) {
                fails = 0;
                due = uptime_ms() + every;
                wait = every;
            } else {
                int64_t backoff = (int64_t)RETRY_MS << (fails < 6 ? fails : 6);
                if (backoff > every) backoff = every;
                fails++;
                due = uptime_ms() + backoff;
                wait = backoff;
            }
        }
        /* pdMS_TO_TICKS overflows 32 bits past ~71 min at 1 kHz; wake each
         * minute and work it out again instead. */
        if (wait > 60000) wait = 60000;
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait)) > 0) {
            due = 0;    /* buddy_weather_refresh() */
            fails = 0;
        }
    }
}

esp_err_t buddy_weather_start(const buddy_weather_config_t *config)
{
    if (s_task) {
        return ESP_OK;
    }
    if (!config->online) {
        return ESP_ERR_INVALID_ARG;
    }
    s_cfg = *config;
    if (s_cfg.refresh_min <= 0) {
        s_cfg.refresh_min = 30;
    }
    s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (!s || !s_lock) {
        free(s);
        s = NULL;
        return ESP_ERR_NO_MEM;
    }
    s->ip_at_ms = -1;
    if (config->cache_path) {
        snprintf(s->path, sizeof(s->path), "%s", config->cache_path);
    }
    s_cfg.cache_path = s->path;
    BaseType_t ok = config->stack_in_psram
        ? xTaskCreateWithCaps(weather_task, "buddy_weather", STACK_BYTES, NULL, 2, &s_task,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : xTaskCreate(weather_task, "buddy_weather", STACK_BYTES, NULL, 2, &s_task);
    if (ok != pdPASS) {
        s_task = NULL;
        free(s);
        s = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool buddy_weather_fetch_at(double lat, double lon, const char *name, buddy_weather_t *out)
{
    char url[640];
    lat = round(lat * 100) / 100;
    lon = round(lon * 100) / 100;
    const bool f = s_cfg.fahrenheit;
    snprintf(url, sizeof(url), FORECAST_URL "?latitude=%.2f&longitude=%.2f%s" BUDDY_WEATHER_QUERY, lat, lon,
             f ? "&temperature_unit=fahrenheit&wind_speed_unit=mph" : "");
    char *body = http_get(url, name);
    if (!body) return false;
    bool ok = buddy_weather_parse(body, out);
    free(body);
    if (!ok) return false;
    out->lat = lat;
    out->lon = lon;
    snprintf(out->place, sizeof(out->place), "%s", name);
    out->from_gps = false;
    out->fetched_ms = uptime_ms();
    return true;
}

int buddy_weather_geocode(const char *query, buddy_weather_place_t *out, int max)
{
    /* The name, URL-encoded. */
    char q[96], url[200];
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)query; *c && n < sizeof(q) - 4; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '.') {
            q[n++] = (char)*c;
        } else {
            n += (size_t)snprintf(q + n, sizeof(q) - n, "%%%02X", *c);
        }
    }
    q[n] = 0;
    snprintf(url, sizeof(url), "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=%d&language=en&format=json",
             q, max);
    char *body = http_get(url, "geocode");
    if (!body) return -1;
    int got = buddy_weather_parse_geocode(body, out, max);
    free(body);
    return got;
}

bool buddy_weather_get(buddy_weather_t *out)
{
    if (!s_have) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s->data;
    xSemaphoreGive(s_lock);
    return true;
}

void buddy_weather_refresh(void)
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

void buddy_weather_set_fahrenheit(bool fahrenheit)
{
    if (!s_lock) {
        s_cfg.fahrenheit = fahrenheit;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.fahrenheit = fahrenheit;
    if (s_have) {
        buddy_weather_set_units(&s->data, fahrenheit);
    }
    xSemaphoreGive(s_lock);
}

int64_t buddy_weather_age_s(const buddy_weather_t *w)
{
    if (w->fetched_ms >= 0) {
        return (uptime_ms() - w->fetched_ms) / 1000;
    }
    time_t now = time(NULL);
    if (now < CLOCK_SET) {
        return -1;
    }
    return now > w->observed ? now - w->observed : 0;
}

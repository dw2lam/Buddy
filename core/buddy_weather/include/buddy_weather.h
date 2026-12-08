#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * Weather from Open-Meteo (no key): now, the next hours and the next days,
 * for wherever the device is. A background task refreshes it while the
 * network is up and the screen is on; readers copy the latest result.
 *
 * Location needs no setup: the host's location callback (GPS) first, then
 * IP geolocation, then the last place that worked, remembered in the cache
 * file across reboots.
 */

#define BUDDY_WEATHER_DAYS  5
#define BUDDY_WEATHER_HOURS 12

/* What to draw. PARTLY is sun-and-cloud by day, moon-and-cloud by night. */
typedef enum {
    BUDDY_WEATHER_ICON_SUN,
    BUDDY_WEATHER_ICON_MOON,
    BUDDY_WEATHER_ICON_PARTLY,
    BUDDY_WEATHER_ICON_CLOUD,
    BUDDY_WEATHER_ICON_FOG,
    BUDDY_WEATHER_ICON_DRIZZLE,
    BUDDY_WEATHER_ICON_RAIN,
    BUDDY_WEATHER_ICON_SNOW,
    BUDDY_WEATHER_ICON_STORM,
} buddy_weather_icon_t;

/* How hard it's coming down, for how dense to draw rain or snow. */
typedef enum {
    BUDDY_WEATHER_DRY,
    BUDDY_WEATHER_LIGHT,
    BUDDY_WEATHER_MODERATE,
    BUDDY_WEATHER_HEAVY,
} buddy_weather_intensity_t;

typedef struct {
    uint8_t month, mday, wday;  /* wday 0 = Sunday */
    int16_t code;               /* WMO weather code */
    float max, min;
    int8_t precip_prob;         /* %, -1 unknown */
    int16_t sunrise_min;        /* local minutes after midnight, -1 none (polar) */
    int16_t sunset_min;
} buddy_weather_day_t;

typedef struct {
    uint8_t hour;               /* local, 0-23 */
    bool is_day;
    int16_t code;
    float temp;
    int8_t precip_prob;         /* %, -1 unknown */
} buddy_weather_hour_t;

typedef struct {
    /* Where. place is a city from IP geolocation; it's kept for GPS fixes
     * near it and empty otherwise. */
    double lat, lon;
    char place[40];
    bool from_gps;

    /* Units the numbers are in: °F and mph, or °C and km/h. Rain is mm. */
    bool fahrenheit;

    /* When. observed is the forecast's own "now" (unix seconds, 15-minute
     * steps), right even when the device clock isn't set. fetched_ms is
     * uptime at the fetch, or -1 for data loaded from the cache this boot.
     * buddy_weather_age_s() turns these into an age. */
    int64_t observed;
    int64_t fetched_ms;
    int32_t utc_offset_s;       /* local = UTC + this */
    char tz[40];                /* "America/Toronto" */
    int16_t now_min;            /* local minutes after midnight at observed */

    /* Now */
    float temp, feels_like;
    int16_t code;
    bool is_day;
    int8_t humidity;            /* %, -1 unknown */
    int8_t cloud_cover;         /* %, -1 unknown */
    float precip_mm;            /* in the last observation interval (15 min) */
    float precip_rate;          /* mm per hour */
    buddy_weather_intensity_t intensity;
    float wind, gusts;
    int16_t wind_dir;           /* degrees the wind comes FROM, 0 = north */
    int16_t sunrise_min, sunset_min;    /* today, local; -1 none */

    uint8_t n_hours, n_days;
    buddy_weather_hour_t hours[BUDDY_WEATHER_HOURS];    /* [0] is this hour */
    buddy_weather_day_t days[BUDDY_WEATHER_DAYS];       /* [0] is today */
} buddy_weather_t;

/* A place found by name (Open-Meteo geocoding). */
typedef struct {
    char name[40];      /* "Waterloo" */
    char region[40];    /* "Ontario, Canada" */
    double lat, lon;
} buddy_weather_place_t;

typedef struct {
    /* Optional: a position fix. False when there's none, and IP geolocation
     * is used instead. Called on the weather task. */
    bool (*location)(double *lat, double *lon);
    /* Optional: the name of the place location() gives, when the host knows
     * it (a place set by hand); NULL or empty names it from IP as before. */
    const char *(*location_name)(void);
    /* Required: true while the network can reach the internet. */
    bool (*online)(void);
    /* Optional: true skips refreshing (screen off). */
    bool (*paused)(void);
    /* Optional: where the last good result is kept, e.g. "/sdcard/weather.json".
     * Read at start so there's something to show before the first fetch. */
    const char *cache_path;
    bool fahrenheit;
    int refresh_min;            /* 0: 30 */
    /* The task's stack goes in PSRAM. It does TLS and file I/O, never flash
     * writes, so it never runs with the cache off. */
    bool stack_in_psram;
} buddy_weather_config_t;

esp_err_t buddy_weather_start(const buddy_weather_config_t *config);
/* Copies the latest result. False until there's any, fetched or cached. */
bool buddy_weather_get(buddy_weather_t *out);
/* Fetch now, if online and not paused (otherwise as soon as it is). */
void buddy_weather_refresh(void);
/* Switches units; the current result is converted in place, no refetch. */
void buddy_weather_set_fahrenheit(bool fahrenheit);
/* Blocking, from a task of the caller's (TLS: a PSRAM stack is fine): the
 * forecast for one place (a saved city), named `name`. False on any failure. */
bool buddy_weather_fetch_at(double lat, double lon, const char *name, buddy_weather_t *out);
/* Blocking: places matching `query` (a city's name), up to max. -1 on a
 * network failure. */
int buddy_weather_geocode(const char *query, buddy_weather_place_t *out, int max);
/* Seconds since the result was current, or -1 when it can't be told (cached
 * data and the clock isn't set). */
int64_t buddy_weather_age_s(const buddy_weather_t *w);

/* ---- Pure helpers: no network, no RTOS, tested on the host. ---- */

const char *buddy_weather_code_name(int wmo_code);
buddy_weather_icon_t buddy_weather_code_icon(int wmo_code, bool day);
/* From the code, raised by the measured rate (mm/h) when that's heavier. */
buddy_weather_intensity_t buddy_weather_intensity(int wmo_code, float mm_per_hour);

/* An Open-Meteo /v1/forecast response, as requested by this component
 * (see BUDDY_WEATHER_QUERY). Sets everything but place, from_gps and
 * fetched_ms. False if it isn't one. */
bool buddy_weather_parse(const char *json, buddy_weather_t *out);
/* Converts temperatures and wind; no-op if already in those units. */
void buddy_weather_set_units(buddy_weather_t *w, bool fahrenheit);
/* An ip-api.com /json response: false unless it located the address. */
bool buddy_weather_parse_place(const char *json, double *lat, double *lon, char *city, size_t city_len);

/* An Open-Meteo /v1/search response: how many places went into out (0: none). */
int buddy_weather_parse_geocode(const char *json, buddy_weather_place_t *out, int max);

/* The cache file: the place it was for, plus the raw forecast. encode
 * returns a malloc'd string (cJSON's allocator) or NULL. */
char *buddy_weather_cache_encode(const buddy_weather_t *w, const char *forecast_json);
bool buddy_weather_cache_decode(const char *json, buddy_weather_t *out);

/* Everything asked of Open-Meteo, after the location and units. */
#define BUDDY_WEATHER_QUERY                                                         \
    "&current=temperature_2m,apparent_temperature,relative_humidity_2m,"           \
    "weather_code,is_day,cloud_cover,precipitation,wind_speed_10m,"                 \
    "wind_direction_10m,wind_gusts_10m"                                             \
    "&hourly=temperature_2m,weather_code,is_day,precipitation_probability"          \
    "&daily=weather_code,temperature_2m_max,temperature_2m_min,"                    \
    "precipitation_probability_max,sunrise,sunset"                                  \
    "&timezone=auto&forecast_days=5&forecast_hours=12"

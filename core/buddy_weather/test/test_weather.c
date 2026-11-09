/* Host test: sh run.sh [cJSON dir]. Fixtures are real responses, fetched
 * with BUDDY_WEATHER_QUERY on 2026-11-09 (San Francisco in °C and °F at the
 * same moment, Tokyo in drizzle), and ip-api for 8.8.8.8 and a private IP. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "buddy_weather.h"
#include "cJSON.h"

#define NEAR(a, b, tol) assert(fabs((double)(a) - (double)(b)) < (tol))

static char *slurp(const char *name)
{
    char path[256];
    snprintf(path, sizeof(path), "fixtures/%s", name);
    FILE *f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    assert(buf && fread(buf, 1, (size_t)n, f) == (size_t)n);
    buf[n] = 0;
    fclose(f);
    return buf;
}

static buddy_weather_t load(const char *name)
{
    char *json = slurp(name);
    buddy_weather_t w;
    assert(buddy_weather_parse(json, &w));
    free(json);
    return w;
}

static void test_codes(void)
{
    assert(buddy_weather_code_icon(0, true) == BUDDY_WEATHER_ICON_SUN);
    assert(buddy_weather_code_icon(0, false) == BUDDY_WEATHER_ICON_MOON);
    assert(buddy_weather_code_icon(1, false) == BUDDY_WEATHER_ICON_MOON);
    assert(buddy_weather_code_icon(2, true) == BUDDY_WEATHER_ICON_PARTLY);
    assert(buddy_weather_code_icon(2, false) == BUDDY_WEATHER_ICON_PARTLY);
    assert(buddy_weather_code_icon(3, true) == BUDDY_WEATHER_ICON_CLOUD);
    assert(buddy_weather_code_icon(45, true) == BUDDY_WEATHER_ICON_FOG);
    assert(buddy_weather_code_icon(48, false) == BUDDY_WEATHER_ICON_FOG);
    const int drizzle[] = { 51, 53, 55, 56, 57 };
    const int rain[] = { 61, 63, 65, 66, 67, 80, 81, 82 };
    const int snow[] = { 71, 73, 75, 77, 85, 86 };
    const int storm[] = { 95, 96, 99 };
    for (size_t i = 0; i < sizeof(drizzle) / sizeof(*drizzle); i++)
        assert(buddy_weather_code_icon(drizzle[i], true) == BUDDY_WEATHER_ICON_DRIZZLE);
    for (size_t i = 0; i < sizeof(rain) / sizeof(*rain); i++)
        assert(buddy_weather_code_icon(rain[i], true) == BUDDY_WEATHER_ICON_RAIN);
    for (size_t i = 0; i < sizeof(snow) / sizeof(*snow); i++)
        assert(buddy_weather_code_icon(snow[i], false) == BUDDY_WEATHER_ICON_SNOW);
    for (size_t i = 0; i < sizeof(storm) / sizeof(*storm); i++)
        assert(buddy_weather_code_icon(storm[i], true) == BUDDY_WEATHER_ICON_STORM);
    assert(buddy_weather_code_icon(1234, true) == BUDDY_WEATHER_ICON_CLOUD);

    /* Every code Open-Meteo documents has a name. */
    const int all[] = { 0, 1, 2, 3, 45, 48, 51, 53, 55, 56, 57, 61, 63, 65, 66, 67,
                        71, 73, 75, 77, 80, 81, 82, 85, 86, 95, 96, 99 };
    for (size_t i = 0; i < sizeof(all) / sizeof(*all); i++)
        assert(strcmp(buddy_weather_code_name(all[i]), "Unknown") != 0);
    assert(strcmp(buddy_weather_code_name(0), "Clear") == 0);
    assert(strcmp(buddy_weather_code_name(2), "Partly cloudy") == 0);
    assert(strcmp(buddy_weather_code_name(63), "Rain") == 0);
    assert(strcmp(buddy_weather_code_name(95), "Thunderstorm") == 0);
    assert(strcmp(buddy_weather_code_name(42), "Unknown") == 0);

    assert(buddy_weather_intensity(3, 0) == BUDDY_WEATHER_DRY);
    assert(buddy_weather_intensity(3, 0.05f) == BUDDY_WEATHER_DRY);
    assert(buddy_weather_intensity(3, 0.4f) == BUDDY_WEATHER_LIGHT);
    assert(buddy_weather_intensity(61, 0) == BUDDY_WEATHER_LIGHT);
    assert(buddy_weather_intensity(63, 0) == BUDDY_WEATHER_MODERATE);
    assert(buddy_weather_intensity(65, 0.2f) == BUDDY_WEATHER_HEAVY);
    assert(buddy_weather_intensity(61, 8) == BUDDY_WEATHER_HEAVY);
    assert(buddy_weather_intensity(71, 3) == BUDDY_WEATHER_MODERATE);
}

static void test_sf_celsius(void)
{
    buddy_weather_t w = load("sf_c.json");
    assert(!w.fahrenheit);
    NEAR(w.lat, 37.763, 1e-3);
    assert(strcmp(w.tz, "America/Los_Angeles") == 0);
    assert(w.utc_offset_s == -28800);
    assert(w.observed == 1794207600);   /* 2026-11-08T23:00 PST */
    assert(w.now_min == 23 * 60);
    NEAR(w.temp, 13.2, 1e-4);
    NEAR(w.feels_like, 12.4, 1e-4);
    assert(w.code == 3 && !w.is_day);
    assert(w.humidity == 91 && w.cloud_cover == 100);
    NEAR(w.precip_mm, 0, 1e-6);
    assert(w.intensity == BUDDY_WEATHER_DRY);
    NEAR(w.wind, 9.8, 1e-4);
    NEAR(w.gusts, 13.0, 1e-4);
    assert(w.wind_dir == 246);
    assert(w.fetched_ms == -1 && w.place[0] == 0 && !w.from_gps);

    assert(w.n_hours == 12);
    assert(w.hours[0].hour == 23 && w.hours[1].hour == 0 && w.hours[11].hour == 10);
    NEAR(w.hours[0].temp, 13.2, 1e-4);
    NEAR(w.hours[11].temp, 15.2, 1e-4);
    assert(w.hours[6].code == 45 && !w.hours[6].is_day);
    assert(w.hours[8].is_day && w.hours[8].precip_prob == 0);

    assert(w.n_days == 5);
    assert(w.days[0].month == 11 && w.days[0].mday == 8 && w.days[0].wday == 0);    /* Sunday */
    assert(w.days[1].wday == 1 && w.days[4].wday == 4);
    NEAR(w.days[0].max, 20.7, 1e-4);
    NEAR(w.days[0].min, 10.8, 1e-4);
    assert(w.days[1].code == 45 && w.days[1].precip_prob == 1);
    assert(w.days[0].sunrise_min == 6 * 60 + 42 && w.days[0].sunset_min == 17 * 60 + 3);
    assert(w.sunrise_min == 402 && w.sunset_min == 1023);
}

static void test_units(void)
{
    buddy_weather_t c = load("sf_c.json"), f = load("sf_f.json");
    assert(f.fahrenheit);
    NEAR(f.temp, 55.8, 1e-4);
    NEAR(f.wind, 6.1, 1e-4);    /* mph as served */

    /* Converting °C to °F lands on what Open-Meteo served in °F, to its
     * rounding (0.1 on each side). */
    buddy_weather_t cf = c;
    buddy_weather_set_units(&cf, true);
    assert(cf.fahrenheit);
    NEAR(cf.temp, f.temp, 0.15);
    NEAR(cf.feels_like, f.feels_like, 0.15);
    NEAR(cf.wind, f.wind, 0.1);
    NEAR(cf.gusts, f.gusts, 0.1);
    for (int i = 0; i < f.n_hours; i++) NEAR(cf.hours[i].temp, f.hours[i].temp, 0.15);
    for (int i = 0; i < f.n_days; i++) {
        NEAR(cf.days[i].max, f.days[i].max, 0.15);
        NEAR(cf.days[i].min, f.days[i].min, 0.15);
    }
    /* Nothing else moves. */
    assert(cf.code == c.code && cf.humidity == c.humidity && cf.wind_dir == c.wind_dir);
    NEAR(cf.precip_mm, c.precip_mm, 1e-6);

    buddy_weather_t back = cf;
    buddy_weather_set_units(&back, true);   /* already °F: no-op */
    NEAR(back.temp, cf.temp, 1e-6);
    buddy_weather_set_units(&back, false);
    assert(!back.fahrenheit);
    NEAR(back.temp, c.temp, 1e-3);
    NEAR(back.wind, c.wind, 1e-3);
    NEAR(back.days[4].min, c.days[4].min, 1e-3);

    /* Served in °F, shown in °C. */
    buddy_weather_set_units(&f, false);
    NEAR(f.temp, c.temp, 0.1);
    NEAR(f.wind, c.wind, 0.2);
}

static void test_tokyo(void)
{
    buddy_weather_t w = load("tokyo_c.json");
    assert(w.utc_offset_s == 32400 && strcmp(w.tz, "Asia/Tokyo") == 0);
    assert(w.observed == 1794207600);   /* the same instant as San Francisco */
    assert(w.is_day && w.code == 51);
    NEAR(w.precip_mm, 0.1, 1e-4);
    NEAR(w.precip_rate, 0.4, 1e-4);     /* 0.1 mm in a 15-minute interval */
    assert(w.intensity == BUDDY_WEATHER_LIGHT);
    assert(buddy_weather_code_icon(w.code, w.is_day) == BUDDY_WEATHER_ICON_DRIZZLE);
    assert(w.hours[0].hour == 16 && w.hours[0].is_day && !w.hours[1].is_day);
    assert(w.hours[2].precip_prob == 80);
    assert(w.days[0].wday == 1 && w.days[0].code == 63 && w.days[0].precip_prob == 100);
    assert(w.sunrise_min == 6 * 60 + 10 && w.sunset_min == 16 * 60 + 39);
    assert(w.now_min > w.sunrise_min && w.now_min < w.sunset_min);
}

static void test_edges(void)
{
    buddy_weather_t w;
    assert(!buddy_weather_parse(NULL, &w));
    assert(!buddy_weather_parse("", &w));
    assert(!buddy_weather_parse("{}", &w));
    assert(!buddy_weather_parse("{\"error\":true,\"reason\":\"bad\"}", &w));
    char *ip = slurp("ipapi.json");
    assert(!buddy_weather_parse(ip, &w));
    free(ip);

    /* Older hours and days are skipped, missing extras get defaults, and a
     * polar day has no sunrise. */
    const char *json =
        "{\"utc_offset_seconds\":0,\"timezone\":\"GMT\","
        "\"current_units\":{\"temperature_2m\":\"\\u00b0C\",\"wind_speed_10m\":\"m/s\"},"
        "\"current\":{\"time\":\"2026-01-01T10:30\",\"temperature_2m\":-3.5,\"weather_code\":75,"
        "\"wind_speed_10m\":10},"
        "\"hourly\":{\"time\":[\"2026-01-01T08:00\",\"2026-01-01T09:00\",\"2026-01-01T10:00\","
        "\"2026-01-01T11:00\"],\"temperature_2m\":[1,2,3,4],\"weather_code\":[0,1,2,3]},"
        "\"daily\":{\"time\":[\"2025-12-31\",\"2026-01-01\"],\"weather_code\":[0,75],"
        "\"temperature_2m_max\":[1,2],\"temperature_2m_min\":[-1,-2],"
        "\"sunrise\":[null,null],\"sunset\":[null,null]}}";
    assert(buddy_weather_parse(json, &w));
    assert(w.observed == 1767263400);   /* 2026-01-01T10:30Z */
    assert(w.n_hours == 2 && w.hours[0].hour == 10 && w.hours[0].code == 2 && w.hours[0].precip_prob == -1);
    assert(w.n_days == 1 && w.days[0].code == 75 && w.days[0].wday == 4);   /* a Thursday */
    assert(w.sunrise_min == -1 && w.sunset_min == -1);
    assert(w.humidity == -1 && w.cloud_cover == -1 && w.is_day);
    NEAR(w.feels_like, -3.5, 1e-4);
    NEAR(w.wind, 36, 1e-3);     /* 10 m/s in km/h */
    assert(w.intensity == BUDDY_WEATHER_HEAVY);
}

static void test_place(void)
{
    char *json = slurp("ipapi.json");
    double lat = 0, lon = 0;
    char city[40];
    assert(buddy_weather_parse_place(json, &lat, &lon, city, sizeof(city)));
    NEAR(lat, 39.03, 1e-6);
    NEAR(lon, -77.5, 1e-6);
    assert(strcmp(city, "Ashburn") == 0);
    char small[4];
    assert(buddy_weather_parse_place(json, &lat, &lon, small, sizeof(small)));
    assert(strcmp(small, "Ash") == 0);
    free(json);

    json = slurp("ipapi_private.json");     /* {"status":"fail"} */
    lat = 1;
    assert(!buddy_weather_parse_place(json, &lat, &lon, city, sizeof(city)));
    assert(lat == 1);
    free(json);
    assert(!buddy_weather_parse_place("not json", &lat, &lon, city, sizeof(city)));
}

static void test_cache(void)
{
    char *raw = slurp("sf_f.json");
    buddy_weather_t w;
    assert(buddy_weather_parse(raw, &w));
    w.lat = 37.77;
    w.lon = -122.42;
    snprintf(w.place, sizeof(w.place), "San \"Fran\"cisco");    /* quotes survive */
    w.from_gps = true;
    char *enc = buddy_weather_cache_encode(&w, raw);
    assert(enc);

    buddy_weather_t back;
    assert(buddy_weather_cache_decode(enc, &back));
    assert(strcmp(back.place, "San \"Fran\"cisco") == 0);
    assert(back.from_gps && back.fahrenheit);
    NEAR(back.lat, 37.77, 1e-9);
    NEAR(back.lon, -122.42, 1e-9);
    NEAR(back.temp, 55.8, 1e-4);
    assert(back.observed == w.observed && back.n_days == 5 && back.n_hours == 12);
    assert(back.fetched_ms == -1);
    cJSON_free(enc);
    free(raw);

    assert(!buddy_weather_cache_decode(NULL, &back));
    assert(!buddy_weather_cache_decode("{\"v\":2,\"forecast\":{}}", &back));
    assert(!buddy_weather_cache_decode("{\"v\":1,\"lat\":1", &back));    /* cut short */
}

static void test_geocode(void)
{
    char *json = slurp("geocode_waterloo.json");
    buddy_weather_place_t p[8];
    int n = buddy_weather_parse_geocode(json, p, 8);
    assert(n == 5);
    bool ontario = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(p[i].name, "Waterloo") && strstr(p[i].region, "Ontario, Canada")) {
            ontario = fabs(p[i].lat - 43.47) < 0.1 && fabs(p[i].lon + 80.52) < 0.1;
        }
    }
    assert(ontario);
    assert(buddy_weather_parse_geocode(json, p, 2) == 2);              /* max holds */
    assert(buddy_weather_parse_geocode("{\"generationtime_ms\":0.5}", p, 8) == 0);   /* nothing found */
    assert(buddy_weather_parse_geocode("not json", p, 8) == 0);
    free(json);
}

int main(void)
{
    test_geocode();
    test_codes();
    test_sf_celsius();
    test_units();
    test_tokyo();
    test_edges();
    test_place();
    test_cache();
    printf("buddy_weather: all tests passed\n");
    return 0;
}

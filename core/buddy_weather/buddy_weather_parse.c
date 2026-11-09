/* The pure half: JSON in, buddy_weather_t out. No ESP-IDF here, so the host
 * test (test/run.sh) compiles this file as is. */
#include "buddy_weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

const char *buddy_weather_code_name(int code)
{
    switch (code) {
    case 0:  return "Clear";
    case 1:  return "Mostly clear";
    case 2:  return "Partly cloudy";
    case 3:  return "Cloudy";
    case 45: return "Fog";
    case 48: return "Freezing fog";
    case 51: return "Light drizzle";
    case 53: return "Drizzle";
    case 55: return "Heavy drizzle";
    case 56:
    case 57: return "Freezing drizzle";
    case 61: return "Light rain";
    case 63: return "Rain";
    case 65: return "Heavy rain";
    case 66:
    case 67: return "Freezing rain";
    case 71: return "Light snow";
    case 73: return "Snow";
    case 75: return "Heavy snow";
    case 77: return "Snow grains";
    case 80: return "Light showers";
    case 81: return "Showers";
    case 82: return "Heavy showers";
    case 85: return "Snow showers";
    case 86: return "Heavy snow showers";
    case 95: return "Thunderstorm";
    case 96:
    case 99: return "Thunderstorm, hail";
    default: return "Unknown";
    }
}

buddy_weather_icon_t buddy_weather_code_icon(int code, bool day)
{
    if (code <= 1) return day ? BUDDY_WEATHER_ICON_SUN : BUDDY_WEATHER_ICON_MOON;
    if (code == 2) return BUDDY_WEATHER_ICON_PARTLY;
    if (code == 45 || code == 48) return BUDDY_WEATHER_ICON_FOG;
    if (code >= 51 && code <= 57) return BUDDY_WEATHER_ICON_DRIZZLE;
    if ((code >= 61 && code <= 67) || (code >= 80 && code <= 82)) return BUDDY_WEATHER_ICON_RAIN;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return BUDDY_WEATHER_ICON_SNOW;
    if (code >= 95 && code <= 99) return BUDDY_WEATHER_ICON_STORM;
    return BUDDY_WEATHER_ICON_CLOUD;    /* 3, and anything unknown */
}

buddy_weather_intensity_t buddy_weather_intensity(int code, float rate)
{
    buddy_weather_intensity_t by_code;
    switch (code) {
    case 51: case 56: case 61: case 66: case 71: case 77: case 80: case 85:
        by_code = BUDDY_WEATHER_LIGHT; break;
    case 53: case 63: case 73: case 81: case 95:
        by_code = BUDDY_WEATHER_MODERATE; break;
    case 55: case 57: case 65: case 67: case 75: case 82: case 86: case 96: case 99:
        by_code = BUDDY_WEATHER_HEAVY; break;
    default:
        by_code = BUDDY_WEATHER_DRY;
    }
    /* Rain-rate bands as meteorologists use them (mm/h). A code says what the
     * model expects for the hour; the rate is what fell in the last 15 min. */
    buddy_weather_intensity_t by_rate = rate >= 7.6f ? BUDDY_WEATHER_HEAVY
        : rate >= 2.5f ? BUDDY_WEATHER_MODERATE
        : rate >= 0.1f ? BUDDY_WEATHER_LIGHT
        : BUDDY_WEATHER_DRY;
    return by_rate > by_code ? by_rate : by_code;
}

/* ---- small JSON readers ---- */

static double num(const cJSON *obj, const char *key, double dflt)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(it) ? it->valuedouble : dflt;
}

static double at(const cJSON *arr, int i, double dflt)
{
    const cJSON *it = cJSON_GetArrayItem(arr, i);
    return cJSON_IsNumber(it) ? it->valuedouble : dflt;
}

static const char *str_at(const cJSON *arr, int i)
{
    const cJSON *it = cJSON_GetArrayItem(arr, i);
    return cJSON_IsString(it) ? it->valuestring : NULL;
}

static void copy_str(char *dst, size_t n, const cJSON *it)
{
    dst[0] = 0;
    if (cJSON_IsString(it) && n) {
        snprintf(dst, n, "%s", it->valuestring);
    }
}

/* Days since 1970-01-01 (Howard Hinnant's days_from_civil), so this needs
 * no timegm, which newlib and macOS spell differently. */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + doe - 719468;
}

/* Open-Meteo's local times: "2026-11-09T01:45", or just the date. */
typedef struct { int y, mo, d, h, mi; } stamp_t;

static bool stamp(const char *s, stamp_t *t)
{
    if (!s) return false;
    t->h = t->mi = 0;
    int n = sscanf(s, "%d-%d-%dT%d:%d", &t->y, &t->mo, &t->d, &t->h, &t->mi);
    return n == 3 || n == 5;
}

static int16_t minute_of(const char *s)
{
    stamp_t t;
    return stamp(s, &t) && strchr(s, 'T') ? (int16_t)(t.h * 60 + t.mi) : -1;
}

static int8_t pct(double v)
{
    return v < 0 ? -1 : v > 100 ? 100 : (int8_t)lround(v);
}

static bool parse_root(const cJSON *root, buddy_weather_t *out)
{
    memset(out, 0, sizeof(*out));
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    if (!cJSON_IsObject(cur) || !cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m"))
        || !cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(cur, "weather_code"))) {
        return false;
    }
    stamp_t now;
    const cJSON *now_s = cJSON_GetObjectItemCaseSensitive(cur, "time");
    if (!stamp(cJSON_IsString(now_s) ? now_s->valuestring : NULL, &now)) {
        return false;
    }

    out->lat = num(root, "latitude", 0);
    out->lon = num(root, "longitude", 0);
    out->utc_offset_s = (int32_t)num(root, "utc_offset_seconds", 0);
    copy_str(out->tz, sizeof(out->tz), cJSON_GetObjectItemCaseSensitive(root, "timezone"));
    out->now_min = (int16_t)(now.h * 60 + now.mi);
    out->observed = days_from_civil(now.y, now.mo, now.d) * 86400 + now.h * 3600 + now.mi * 60
        - out->utc_offset_s;

    /* Units are whatever was asked for; read them back rather than trust it. */
    const cJSON *units = cJSON_GetObjectItemCaseSensitive(root, "current_units");
    const cJSON *tu = cJSON_GetObjectItemCaseSensitive(units, "temperature_2m");
    out->fahrenheit = cJSON_IsString(tu) && strchr(tu->valuestring, 'F');
    const cJSON *wu = cJSON_GetObjectItemCaseSensitive(units, "wind_speed_10m");
    const bool mph = cJSON_IsString(wu) && strstr(wu->valuestring, "mp");
    const bool knots = cJSON_IsString(wu) && strstr(wu->valuestring, "kn");
    const bool ms = cJSON_IsString(wu) && strcmp(wu->valuestring, "m/s") == 0;
    /* Wind follows the temperature: mph with °F, km/h with °C. */
    const float to_kmh = mph ? 1.609344f : knots ? 1.852f : ms ? 3.6f : 1.0f;
    const float wind_k = (out->fahrenheit ? 1 / 1.609344f : 1.0f) * to_kmh;

    out->temp = (float)num(cur, "temperature_2m", 0);
    out->feels_like = (float)num(cur, "apparent_temperature", out->temp);
    out->code = (int16_t)num(cur, "weather_code", 0);
    out->is_day = num(cur, "is_day", 1) != 0;
    out->humidity = pct(num(cur, "relative_humidity_2m", -1));
    out->cloud_cover = pct(num(cur, "cloud_cover", -1));
    out->precip_mm = (float)num(cur, "precipitation", 0);
    const double interval = num(cur, "interval", 900);
    out->precip_rate = interval > 0 ? (float)(out->precip_mm * 3600 / interval) : out->precip_mm;
    out->intensity = buddy_weather_intensity(out->code, out->precip_rate);
    out->wind = (float)num(cur, "wind_speed_10m", 0) * wind_k;
    out->gusts = (float)num(cur, "wind_gusts_10m", 0) * wind_k;
    out->wind_dir = (int16_t)num(cur, "wind_direction_10m", 0);

    /* Hours from the one we're in: forecast_hours already starts there, but
     * a cached or differently asked response may reach back further. */
    const cJSON *hourly = cJSON_GetObjectItemCaseSensitive(root, "hourly");
    const cJSON *ht = cJSON_GetObjectItemCaseSensitive(hourly, "time");
    const cJSON *htemp = cJSON_GetObjectItemCaseSensitive(hourly, "temperature_2m");
    const cJSON *hcode = cJSON_GetObjectItemCaseSensitive(hourly, "weather_code");
    const cJSON *hday = cJSON_GetObjectItemCaseSensitive(hourly, "is_day");
    const cJSON *hprob = cJSON_GetObjectItemCaseSensitive(hourly, "precipitation_probability");
    const int64_t this_hour = days_from_civil(now.y, now.mo, now.d) * 24 + now.h;
    for (int i = 0, n = cJSON_GetArraySize(ht); i < n && out->n_hours < BUDDY_WEATHER_HOURS; i++) {
        stamp_t t;
        if (!stamp(str_at(ht, i), &t) || days_from_civil(t.y, t.mo, t.d) * 24 + t.h < this_hour) {
            continue;
        }
        buddy_weather_hour_t *h = &out->hours[out->n_hours++];
        h->hour = (uint8_t)t.h;
        h->temp = (float)at(htemp, i, 0);
        h->code = (int16_t)at(hcode, i, 0);
        h->is_day = at(hday, i, 1) != 0;
        h->precip_prob = pct(at(hprob, i, -1));
    }

    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    const cJSON *dt = cJSON_GetObjectItemCaseSensitive(daily, "time");
    const cJSON *dcode = cJSON_GetObjectItemCaseSensitive(daily, "weather_code");
    const cJSON *dmax = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_max");
    const cJSON *dmin = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_min");
    const cJSON *dprob = cJSON_GetObjectItemCaseSensitive(daily, "precipitation_probability_max");
    const cJSON *drise = cJSON_GetObjectItemCaseSensitive(daily, "sunrise");
    const cJSON *dset = cJSON_GetObjectItemCaseSensitive(daily, "sunset");
    const int64_t today = days_from_civil(now.y, now.mo, now.d);
    for (int i = 0, n = cJSON_GetArraySize(dt); i < n && out->n_days < BUDDY_WEATHER_DAYS; i++) {
        stamp_t t;
        if (!stamp(str_at(dt, i), &t)) continue;
        const int64_t day = days_from_civil(t.y, t.mo, t.d);
        if (day < today) continue;
        buddy_weather_day_t *d = &out->days[out->n_days++];
        d->month = (uint8_t)t.mo;
        d->mday = (uint8_t)t.d;
        d->wday = (uint8_t)(((day % 7) + 11) % 7);     /* 1970-01-01 was a Thursday */
        d->code = (int16_t)at(dcode, i, 0);
        d->max = (float)at(dmax, i, 0);
        d->min = (float)at(dmin, i, 0);
        d->precip_prob = pct(at(dprob, i, -1));
        d->sunrise_min = minute_of(str_at(drise, i));
        d->sunset_min = minute_of(str_at(dset, i));
    }
    out->sunrise_min = out->n_days ? out->days[0].sunrise_min : -1;
    out->sunset_min = out->n_days ? out->days[0].sunset_min : -1;
    out->fetched_ms = -1;
    return true;
}

bool buddy_weather_parse(const char *json, buddy_weather_t *out)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    bool ok = root && parse_root(root, out);
    cJSON_Delete(root);
    return ok;
}

static float c_to_f(float c) { return c * 9 / 5 + 32; }
static float f_to_c(float f) { return (f - 32) * 5 / 9; }

void buddy_weather_set_units(buddy_weather_t *w, bool fahrenheit)
{
    if (w->fahrenheit == fahrenheit) return;
    float (*t)(float) = fahrenheit ? c_to_f : f_to_c;
    const float wk = fahrenheit ? 1 / 1.609344f : 1.609344f;
    w->temp = t(w->temp);
    w->feels_like = t(w->feels_like);
    w->wind *= wk;
    w->gusts *= wk;
    for (int i = 0; i < w->n_hours; i++) w->hours[i].temp = t(w->hours[i].temp);
    for (int i = 0; i < w->n_days; i++) {
        w->days[i].max = t(w->days[i].max);
        w->days[i].min = t(w->days[i].min);
    }
    w->fahrenheit = fahrenheit;
}

bool buddy_weather_parse_place(const char *json, double *lat, double *lon, char *city, size_t city_len)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
    const cJSON *la = cJSON_GetObjectItemCaseSensitive(root, "lat");
    const cJSON *lo = cJSON_GetObjectItemCaseSensitive(root, "lon");
    bool ok = cJSON_IsString(status) && strcmp(status->valuestring, "success") == 0
        && cJSON_IsNumber(la) && cJSON_IsNumber(lo);
    if (ok) {
        *lat = la->valuedouble;
        *lon = lo->valuedouble;
        if (city && city_len) copy_str(city, city_len, cJSON_GetObjectItemCaseSensitive(root, "city"));
    }
    cJSON_Delete(root);
    return ok;
}

/* {"v":1,"lat":..,"lon":..,"place":"..","gps":false,"forecast":{raw}}. The raw
 * response is spliced in as text: it's already JSON, and re-printing it
 * would cost a second tree. */
char *buddy_weather_cache_encode(const buddy_weather_t *w, const char *forecast_json)
{
    cJSON *head = cJSON_CreateObject();
    if (!head) return NULL;
    cJSON_AddNumberToObject(head, "v", 1);
    cJSON_AddNumberToObject(head, "lat", w->lat);
    cJSON_AddNumberToObject(head, "lon", w->lon);
    cJSON_AddStringToObject(head, "place", w->place);
    cJSON_AddBoolToObject(head, "gps", w->from_gps);
    char *h = cJSON_PrintUnformatted(head);
    cJSON_Delete(head);
    if (!h) return NULL;
    size_t hl = strlen(h), fl = strlen(forecast_json);
    char *out = hl > 2 ? cJSON_malloc(hl + fl + 16) : NULL;
    if (out) {
        h[hl - 1] = 0;      /* drop the closing brace */
        snprintf(out, hl + fl + 16, "%s,\"forecast\":%s}", h, forecast_json);
    }
    cJSON_free(h);
    return out;
}

bool buddy_weather_cache_decode(const char *json, buddy_weather_t *out)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *fc = cJSON_GetObjectItemCaseSensitive(root, "forecast");
    bool ok = num(root, "v", 0) == 1 && cJSON_IsObject(fc) && parse_root(fc, out);
    if (ok) {
        /* Where it was asked for, not Open-Meteo's grid point. */
        out->lat = num(root, "lat", out->lat);
        out->lon = num(root, "lon", out->lon);
        copy_str(out->place, sizeof(out->place), cJSON_GetObjectItemCaseSensitive(root, "place"));
        out->from_gps = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "gps"));
    }
    cJSON_Delete(root);
    return ok;
}

int buddy_weather_parse_geocode(const char *json, buddy_weather_place_t *out, int max)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(root, "results");
    int n = 0;
    const cJSON *r;
    cJSON_ArrayForEach(r, results) {
        if (n >= max) break;
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(r, "name");
        const cJSON *la = cJSON_GetObjectItemCaseSensitive(r, "latitude");
        const cJSON *lo = cJSON_GetObjectItemCaseSensitive(r, "longitude");
        if (!cJSON_IsString(name) || !cJSON_IsNumber(la) || !cJSON_IsNumber(lo)) continue;
        const cJSON *admin = cJSON_GetObjectItemCaseSensitive(r, "admin1");
        const cJSON *country = cJSON_GetObjectItemCaseSensitive(r, "country");
        buddy_weather_place_t *p = &out[n++];
        snprintf(p->name, sizeof(p->name), "%s", name->valuestring);
        snprintf(p->region, sizeof(p->region), "%s%s%s", cJSON_IsString(admin) ? admin->valuestring : "",
                 cJSON_IsString(admin) && cJSON_IsString(country) ? ", " : "",
                 cJSON_IsString(country) ? country->valuestring : "");
        p->lat = la->valuedouble;
        p->lon = lo->valuedouble;
    }
    cJSON_Delete(root);
    return n;
}

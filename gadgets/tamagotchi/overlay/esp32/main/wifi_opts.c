#include "wifi_opts.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "config_store.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "lwip/ip4_addr.h"

static const char *TAG = "link.wifi_opts";

#define KEY "wifi_opts"
#define JSON_MAX 2048

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static wifi_opts_t s_opts[WIFI_OPTS_MAX];
static int s_count;
static volatile bool s_dirty;

static void defaults(const char *ssid, wifi_opts_t *out) {
    memset(out, 0, sizeof(*out));
    strlcpy(out->ssid, ssid ? ssid : "", sizeof(out->ssid));
    out->auto_join = true;
}

static bool is_default(const wifi_opts_t *o) {
    return o->auto_join && !o->manual_ip && !o->ip[0] && !o->mask[0] && !o->gw[0] && !o->dns[0] && !o->identity[0];
}

static void copy_str(cJSON *item, const char *name, char *out, size_t cap) {
    cJSON *v = cJSON_GetObjectItemCaseSensitive(item, name);
    if (cJSON_IsString(v) && v->valuestring) strlcpy(out, v->valuestring, cap);
}

void wifi_opts_init(void) {
    char *json = malloc(JSON_MAX);
    if (!json) return;
    wifi_opts_t loaded[WIFI_OPTS_MAX];
    int n = 0;
    if (config_get_str(KEY, json, JSON_MAX)) {
        cJSON *root = cJSON_Parse(json);
        cJSON *item;
        cJSON_ArrayForEach(item, root) {
            cJSON *s = cJSON_GetObjectItemCaseSensitive(item, "s");
            if (!cJSON_IsString(s) || !s->valuestring[0] || n >= WIFI_OPTS_MAX) continue;
            wifi_opts_t *o = &loaded[n++];
            defaults(s->valuestring, o);
            o->auto_join = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(item, "a"));
            o->manual_ip = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "m"));
            copy_str(item, "ip", o->ip, sizeof(o->ip));
            copy_str(item, "nm", o->mask, sizeof(o->mask));
            copy_str(item, "gw", o->gw, sizeof(o->gw));
            copy_str(item, "dns", o->dns, sizeof(o->dns));
            copy_str(item, "id", o->identity, sizeof(o->identity));
        }
        cJSON_Delete(root);
    }
    free(json);
    portENTER_CRITICAL(&s_lock);
    memcpy(s_opts, loaded, sizeof(loaded[0]) * (size_t)n);
    s_count = n;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "%d network(s) with their own options", n);
}

void wifi_opts_get(const char *ssid, wifi_opts_t *out) {
    defaults(ssid, out);
    if (!ssid || !ssid[0]) return;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < s_count; i++) {
        if (!strcmp(s_opts[i].ssid, ssid)) {
            *out = s_opts[i];
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static void remove_locked(const char *ssid) {
    for (int i = 0; i < s_count; i++) {
        if (!strcmp(s_opts[i].ssid, ssid)) {
            memmove(&s_opts[i], &s_opts[i + 1], sizeof(s_opts[0]) * (size_t)(s_count - i - 1));
            s_count--;
            return;
        }
    }
}

void wifi_opts_set(const wifi_opts_t *opts) {
    if (!opts || !opts->ssid[0]) return;
    portENTER_CRITICAL(&s_lock);
    remove_locked(opts->ssid);
    if (!is_default(opts)) {
        // Newest first; the oldest goes when it's full.
        if (s_count == WIFI_OPTS_MAX) s_count--;
        memmove(&s_opts[1], &s_opts[0], sizeof(s_opts[0]) * (size_t)s_count);
        s_opts[0] = *opts;
        s_count++;
    }
    s_dirty = true;
    portEXIT_CRITICAL(&s_lock);
}

void wifi_opts_forget(const char *ssid) {
    if (!ssid || !ssid[0]) return;
    portENTER_CRITICAL(&s_lock);
    int before = s_count;
    remove_locked(ssid);
    if (s_count != before) s_dirty = true;
    portEXIT_CRITICAL(&s_lock);
}

bool wifi_opts_save(void) {
    if (!s_dirty) return true;
    wifi_opts_t copy[WIFI_OPTS_MAX];
    portENTER_CRITICAL(&s_lock);
    s_dirty = false;
    int n = s_count;
    memcpy(copy, s_opts, sizeof(copy[0]) * (size_t)n);
    portEXIT_CRITICAL(&s_lock);
    if (n == 0) return config_erase_key(KEY);
    cJSON *root = cJSON_CreateArray();
    for (int i = 0; root && i < n; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) break;
        cJSON_AddItemToArray(root, item);
        cJSON_AddStringToObject(item, "s", copy[i].ssid);
        if (!copy[i].auto_join) cJSON_AddFalseToObject(item, "a");
        if (copy[i].manual_ip) cJSON_AddTrueToObject(item, "m");
        if (copy[i].ip[0]) cJSON_AddStringToObject(item, "ip", copy[i].ip);
        if (copy[i].mask[0]) cJSON_AddStringToObject(item, "nm", copy[i].mask);
        if (copy[i].gw[0]) cJSON_AddStringToObject(item, "gw", copy[i].gw);
        if (copy[i].dns[0]) cJSON_AddStringToObject(item, "dns", copy[i].dns);
        if (copy[i].identity[0]) cJSON_AddStringToObject(item, "id", copy[i].identity);
    }
    char *text = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    bool ok = text && strlen(text) < JSON_MAX && config_set_str(KEY, text);
    cJSON_free(text);
    if (!ok) {
        ESP_LOGW(TAG, "saving the network options failed");
        s_dirty = true;
    }
    return ok;
}

static bool quad(const char *s, bool allow_zero) {
    ip4_addr_t a;
    return s && s[0] && ip4addr_aton(s, &a) && (allow_zero || a.addr != 0);
}

bool wifi_opts_manual_valid(const wifi_opts_t *o) {
    return quad(o->ip, false) && quad(o->mask, false) && quad(o->gw, true) && (!o->dns[0] || quad(o->dns, false));
}

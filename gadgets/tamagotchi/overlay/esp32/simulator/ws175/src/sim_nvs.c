/*
 * NVS in a text file (state/nvs.txt), so settings survive a restart as they do
 * in the board's flash. Secrets never reach that file: keys that hold a token
 * or a password ("token", "pass", "psk", "secret") are kept in memory only, so
 * a device token given to Muse's settings lasts until the simulator quits.
 *
 * The one exception is Link's own pairing (namespace "homehub", config_store.c):
 * the device credentials the Muse app hands over when it pairs the simulator,
 * and the Wi-Fi password it sent, have to outlive a restart, as they do in the
 * board's flash, or every restart would be a new pairing. They go to
 * state/link_secrets.txt, readable by your user only (0600), never to nvs.txt
 * and never to the log. Reset pairing (or --fresh) erases them.
 */
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sim.h"

#define MAX_NS 16
#define MAX_ITEMS 512

typedef struct {
    char ns[16];
    char key[16];
    nvs_type_t type;
    size_t len;
    uint8_t *data;
} item_t;

static item_t s_items[MAX_ITEMS];
static int s_n;
static char s_ns[MAX_NS][16];
static int s_nns;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static char s_path[1100];
static bool s_loaded;

static bool secret(const char *key)
{
    return strcasestr(key, "token") || strcasestr(key, "pass") || strcasestr(key, "psk") || strcasestr(key, "secret");
}

#define LINK_NS "homehub"   /* main/config_store.c */
static char s_secrets_path[1100];

static void write_items(FILE *f, bool secrets)
{
    for (int i = 0; i < s_n; i++) {
        item_t *it = &s_items[i];
        if (secret(it->key) != secrets || (secrets && strcmp(it->ns, LINK_NS))) continue;
        fprintf(f, "%s|%s|%d|", it->ns, it->key, (int)it->type);
        for (size_t j = 0; j < it->len; j++) fprintf(f, "%02x", it->data[j]);
        fputc('\n', f);
    }
}

/* Link's pairing secrets, readable by this user only. */
static void save_secrets(void)
{
    if (!s_secrets_path[0]) return;
    bool any = false;
    for (int i = 0; i < s_n; i++) any |= secret(s_items[i].key) && !strcmp(s_items[i].ns, LINK_NS);
    if (!any) {
        unlink(s_secrets_path);
        return;
    }
    char tmp[1200];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s_secrets_path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return;
    fchmod(fd, 0600);
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        return;
    }
    fprintf(f, "# Muse simulator: Link's pairing credentials (namespace|key|type|hex). Keep private.\n");
    write_items(f, true);
    fclose(f);
    rename(tmp, s_secrets_path);
}

static void save(void)
{
    if (!s_path[0]) return;
    char tmp[1200];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# Muse simulator NVS (namespace|key|type|hex). Secrets are never written here.\n");
    write_items(f, false);
    fclose(f);
    rename(tmp, s_path);
    save_secrets();
}

static item_t *find(const char *ns, const char *key)
{
    for (int i = 0; i < s_n; i++) {
        if (!strcmp(s_items[i].ns, ns) && !strcmp(s_items[i].key, key)) return &s_items[i];
    }
    return NULL;
}

static void put(const char *ns, const char *key, nvs_type_t type, const void *data, size_t len)
{
    item_t *it = find(ns, key);
    if (!it) {
        if (s_n >= MAX_ITEMS) return;
        it = &s_items[s_n++];
        snprintf(it->ns, sizeof(it->ns), "%s", ns);
        snprintf(it->key, sizeof(it->key), "%s", key);
    }
    free(it->data);
    it->type = type;
    it->len = len;
    it->data = malloc(len ? len : 1);
    memcpy(it->data, data, len);
}

static void load_file(const char *path, bool secrets)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[8192];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        char *ns = strtok(line, "|"), *key = strtok(NULL, "|"), *type = strtok(NULL, "|"), *hex = strtok(NULL, "\r\n");
        if (!ns || !key || !type || secret(key) != secrets || (secrets && strcmp(ns, LINK_NS))) continue;
        size_t n = hex ? strlen(hex) / 2 : 0;
        uint8_t *buf = malloc(n ? n : 1);
        for (size_t i = 0; i < n; i++) {
            unsigned v;
            sscanf(hex + 2 * i, "%2x", &v);
            buf[i] = (uint8_t)v;
        }
        put(ns, key, (nvs_type_t)atoi(type), buf, n);
        free(buf);
    }
    fclose(f);
}

static void load(void)
{
    if (s_loaded) return;
    s_loaded = true;
    snprintf(s_path, sizeof(s_path), "%s/nvs.txt", g_sim.state_dir);
    snprintf(s_secrets_path, sizeof(s_secrets_path), "%s/link_secrets.txt", g_sim.state_dir);
    load_file(s_path, false);
    load_file(s_secrets_path, true);
}

esp_err_t nvs_flash_init(void)
{
    pthread_mutex_lock(&s_lock);
    load();
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

esp_err_t nvs_flash_init_partition(const char *label) { (void)label; return nvs_flash_init(); }
esp_err_t nvs_flash_deinit(void) { return ESP_OK; }
esp_err_t nvs_flash_erase_partition(const char *label) { (void)label; return nvs_flash_erase(); }

esp_err_t nvs_flash_erase(void)
{
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < s_n; i++) free(s_items[i].data);
    s_n = 0;
    save();
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)mode;
    pthread_mutex_lock(&s_lock);
    load();
    int i = 0;
    while (i < s_nns && strcmp(s_ns[i], ns)) i++;
    if (i == s_nns) {
        if (s_nns == MAX_NS) {
            pthread_mutex_unlock(&s_lock);
            return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
        }
        snprintf(s_ns[s_nns++], 16, "%s", ns);
    }
    *out = (nvs_handle_t)(i + 1);
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

esp_err_t nvs_open_from_partition(const char *part, const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)part;
    return nvs_open(ns, mode, out);
}

void nvs_close(nvs_handle_t h) { (void)h; }

static const char *ns_of(nvs_handle_t h)
{
    return h >= 1 && (int)h <= s_nns ? s_ns[h - 1] : NULL;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    pthread_mutex_lock(&s_lock);
    save();
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    pthread_mutex_lock(&s_lock);
    const char *ns = ns_of(h);
    item_t *it = ns ? find(ns, key) : NULL;
    if (!it) {
        pthread_mutex_unlock(&s_lock);
        return ESP_ERR_NVS_NOT_FOUND;
    }
    free(it->data);
    *it = s_items[--s_n];
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

esp_err_t nvs_erase_all(nvs_handle_t h)
{
    pthread_mutex_lock(&s_lock);
    const char *ns = ns_of(h);
    for (int i = 0; ns && i < s_n;) {
        if (!strcmp(s_items[i].ns, ns)) {
            free(s_items[i].data);
            s_items[i] = s_items[--s_n];
        } else {
            i++;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

static esp_err_t get_fixed(nvs_handle_t h, const char *key, nvs_type_t type, void *out, size_t len)
{
    pthread_mutex_lock(&s_lock);
    const char *ns = ns_of(h);
    item_t *it = ns ? find(ns, key) : NULL;
    esp_err_t err = !ns ? ESP_ERR_NVS_INVALID_HANDLE : !it ? ESP_ERR_NVS_NOT_FOUND
                    : it->type != type ? ESP_ERR_NVS_TYPE_MISMATCH : ESP_OK;
    if (err == ESP_OK) memcpy(out, it->data, len);
    pthread_mutex_unlock(&s_lock);
    return err;
}

static esp_err_t set_any(nvs_handle_t h, const char *key, nvs_type_t type, const void *v, size_t len)
{
    if (strlen(key) > 15) return ESP_ERR_NVS_INVALID_NAME;
    pthread_mutex_lock(&s_lock);
    const char *ns = ns_of(h);
    if (ns) put(ns, key, type, v, len);
    pthread_mutex_unlock(&s_lock);
    return ns ? ESP_OK : ESP_ERR_NVS_INVALID_HANDLE;
}

#define NVS_IMPL(T, N, TYPE)                                                                    \
    esp_err_t nvs_get_##N(nvs_handle_t h, const char *k, T *v) { return get_fixed(h, k, TYPE, v, sizeof(T)); } \
    esp_err_t nvs_set_##N(nvs_handle_t h, const char *k, T v) { return set_any(h, k, TYPE, &v, sizeof(T)); }
NVS_IMPL(uint8_t, u8, NVS_TYPE_U8)
NVS_IMPL(int8_t, i8, NVS_TYPE_I8)
NVS_IMPL(uint16_t, u16, NVS_TYPE_U16)
NVS_IMPL(int16_t, i16, NVS_TYPE_I16)
NVS_IMPL(uint32_t, u32, NVS_TYPE_U32)
NVS_IMPL(int32_t, i32, NVS_TYPE_I32)
NVS_IMPL(uint64_t, u64, NVS_TYPE_U64)
NVS_IMPL(int64_t, i64, NVS_TYPE_I64)

static esp_err_t get_var(nvs_handle_t h, const char *key, nvs_type_t type, void *out, size_t *len)
{
    pthread_mutex_lock(&s_lock);
    const char *ns = ns_of(h);
    item_t *it = ns ? find(ns, key) : NULL;
    esp_err_t err = ESP_OK;
    if (!ns) err = ESP_ERR_NVS_INVALID_HANDLE;
    else if (!it) err = ESP_ERR_NVS_NOT_FOUND;
    else if (it->type != type) err = ESP_ERR_NVS_TYPE_MISMATCH;
    else if (!out) *len = it->len;
    else if (*len < it->len) err = ESP_ERR_NVS_INVALID_LENGTH;
    else {
        memcpy(out, it->data, it->len);
        *len = it->len;
    }
    pthread_mutex_unlock(&s_lock);
    return err;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *out, size_t *len) { return get_var(h, k, NVS_TYPE_STR, out, len); }
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v) { return set_any(h, k, NVS_TYPE_STR, v, strlen(v) + 1); }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *out, size_t *len) { return get_var(h, k, NVS_TYPE_BLOB, out, len); }
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t len) { return set_any(h, k, NVS_TYPE_BLOB, v, len); }

esp_err_t nvs_find_key(nvs_handle_t h, const char *k, nvs_type_t *type)
{
    pthread_mutex_lock(&s_lock);
    const char *ns = ns_of(h);
    item_t *it = ns ? find(ns, k) : NULL;
    if (it && type) *type = it->type;
    pthread_mutex_unlock(&s_lock);
    return it ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

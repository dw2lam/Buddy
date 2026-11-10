/*
 * ESP-IDF system services on the host: logging, errors, time and the RTC,
 * esp_timer, randomness, the app description, power management and sleep
 * (accepted, nothing to do), base64.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_pm.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "mbedtls/base64.h"
#include "sim.h"

sim_state_t g_sim;
static pthread_mutex_t s_sim_lock = PTHREAD_MUTEX_INITIALIZER;
void sim_lock(void) { pthread_mutex_lock(&s_sim_lock); }
void sim_unlock(void) { pthread_mutex_unlock(&s_sim_lock); }

/* ---- time ---- */

static int64_t s_t0;

static int64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int64_t sim_uptime_us(void)
{
    if (!s_t0) s_t0 = mono_us();
    return mono_us() - s_t0;
}

int64_t esp_timer_get_time(void)
{
    return sim_uptime_us();
}

void sim_sleep_us(int64_t us)
{
    if (us <= 0) return;
    struct timespec ts = { (time_t)(us / 1000000), (long)(us % 1000000) * 1000 };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

void esp_rom_delay_us(uint32_t us)
{
    sim_sleep_us(us);
}

/*
 * The ESP32's RTC counts from 0 at boot (the PCF85063 isn't read), so time()
 * says 1970 until SNTP sets it. After that: the Mac's clock plus the panel's
 * offset. settimeofday() (SNTP's own path) adjusts the offset.
 */
static void wall_now(struct timeval *tv)
{
    if (!g_sim.rtc_synced) {
        int64_t up = sim_uptime_us();
        tv->tv_sec = (time_t)(up / 1000000);
        tv->tv_usec = (suseconds_t)(up % 1000000);
        return;
    }
    struct timeval mac;
#undef gettimeofday
    gettimeofday(&mac, NULL);
    tv->tv_sec = mac.tv_sec + (time_t)g_sim.rtc_offset_s;
    tv->tv_usec = mac.tv_usec;
}

time_t sim_wall_time(void)
{
    struct timeval tv;
    wall_now(&tv);
    return tv.tv_sec;
}

time_t sim_rtc_time(time_t *t)
{
    time_t v = sim_wall_time();
    if (t) *t = v;
    return v;
}

int sim_gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    if (tv) wall_now(tv);
    return 0;
}

int sim_settimeofday(const struct timeval *tv, const void *tz)
{
    (void)tz;
    struct timeval mac;
    gettimeofday(&mac, NULL);
    g_sim.rtc_offset_s = tv->tv_sec - mac.tv_sec;
    g_sim.rtc_synced = true;
    return 0;
}

/* ---- logging ---- */

static esp_log_level_t s_level = ESP_LOG_INFO;
static pthread_mutex_t s_log_lock = PTHREAD_MUTEX_INITIALIZER;

void esp_log_writev(esp_log_level_t level, const char *tag, const char *format, va_list args)
{
    if (level > s_level || level == ESP_LOG_NONE) return;
    static const char L[] = "?EWIDV";
    pthread_mutex_lock(&s_log_lock);
    fprintf(stderr, "%c (%u) %s: ", L[level], (unsigned)(sim_uptime_us() / 1000), tag ? tag : "");
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    pthread_mutex_unlock(&s_log_lock);
}

void esp_log_write(esp_log_level_t level, const char *tag, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    esp_log_writev(level, tag, format, ap);
    va_end(ap);
}

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    if (!tag || !strcmp(tag, "*")) s_level = level;
}

esp_log_level_t esp_log_level_get(const char *tag)
{
    (void)tag;
    return s_level;
}

uint32_t esp_log_timestamp(void)
{
    return (uint32_t)(sim_uptime_us() / 1000);
}

/* ---- errors ---- */

const char *esp_err_to_name(esp_err_t e)
{
    switch (e) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED: return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE: return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_NVS_NOT_FOUND: return "ESP_ERR_NVS_NOT_FOUND";
    case ESP_ERR_NVS_INVALID_LENGTH: return "ESP_ERR_NVS_INVALID_LENGTH";
    case ESP_ERR_HTTP_CONNECT: return "ESP_ERR_HTTP_CONNECT";
    case ESP_ERR_HTTP_FETCH_HEADER: return "ESP_ERR_HTTP_FETCH_HEADER";
    default: return "ESP_ERR_UNKNOWN";
    }
}

void esp_error_check_failed(esp_err_t e, const char *file, int line, const char *function, const char *expression)
{
    fprintf(stderr, "ESP_ERROR_CHECK failed: esp_err_t 0x%x (%s) at %s:%d\nfile: \"%s\" line %d\nfunc: %s\nexpression: %s\n",
            e, esp_err_to_name(e), file, line, file, line, function, expression);
    abort();
}

/* ---- system ---- */

esp_reset_reason_t esp_reset_reason(void) { return ESP_RST_POWERON; }

void esp_restart(void)
{
    fprintf(stderr, "esp_restart(): the simulator exits (relaunch to reboot)\n");
    fflush(stderr);
    exit(3);
}

esp_err_t esp_register_shutdown_handler(shutdown_handler_t h)
{
    (void)h;
    return ESP_OK;
}

uint32_t esp_random(void)
{
    return arc4random();
}

void esp_fill_random(void *buf, size_t len)
{
    arc4random_buf(buf, len);
}

/* The board's own MAC (MuseGadget-614BE0), so names derived from it match. */
static const uint8_t s_mac[6] = { 0x44, 0xbd, 0x8d, 0x61, 0x4b, 0xe0 };

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    memcpy(mac, s_mac, 6);
    if (type == ESP_MAC_BT) mac[5] += 2;
    if (type == ESP_MAC_WIFI_SOFTAP) mac[5] += 1;
    return ESP_OK;
}

esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
    memcpy(mac, s_mac, 6);
    return ESP_OK;
}

esp_err_t esp_wifi_get_mac(wifi_interface_t ifx, uint8_t mac[6])
{
    return esp_read_mac(mac, ifx == WIFI_IF_AP ? ESP_MAC_WIFI_SOFTAP : ESP_MAC_WIFI_STA);
}

const esp_app_desc_t *esp_app_get_description(void)
{
    static esp_app_desc_t d;
    if (!d.project_name[0]) {
        FILE *f = fopen(MUSE_SIM_VERSION_FILE, "r");
        char v[32] = "sim";
        if (f) {
            if (fgets(v, sizeof(v), f)) v[strcspn(v, "\r\n")] = '\0';
            fclose(f);
        }
        snprintf(d.version, sizeof(d.version), "%s-sim", v);
        snprintf(d.project_name, sizeof(d.project_name), "muse-gadget");
        snprintf(d.date, sizeof(d.date), "%s", __DATE__);
        snprintf(d.time, sizeof(d.time), "%s", __TIME__);
        snprintf(d.idf_ver, sizeof(d.idf_ver), "v6.0.3 (simulated)");
    }
    return &d;
}

int esp_app_get_elf_sha256(char *dst, int size)
{
    if (size > 0) snprintf(dst, (size_t)size, "00000000");
    return 8;
}

esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void)conf;
    return ESP_OK;
}

/* ---- power management and sleep: the firmware's requests are accepted ---- */

struct sim_pm_lock { int dummy; };
esp_err_t esp_pm_configure(const void *c) { (void)c; return ESP_OK; }
esp_err_t esp_pm_get_configuration(void *c) { (void)c; return ESP_OK; }
esp_err_t esp_pm_lock_create(esp_pm_lock_type_t t, int a, const char *n, esp_pm_lock_handle_t *out)
{
    (void)t; (void)a; (void)n;
    static struct sim_pm_lock l;
    *out = &l;
    return ESP_OK;
}
esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t h) { (void)h; return ESP_OK; }
esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t h) { (void)h; return ESP_OK; }
esp_err_t esp_pm_lock_delete(esp_pm_lock_handle_t h) { (void)h; return ESP_OK; }
esp_err_t esp_pm_dump_locks(FILE *s) { if (s) fprintf(s, "(simulator: no PM locks)\n"); return ESP_OK; }
esp_err_t esp_pm_light_sleep_register_cbs(esp_pm_sleep_cbs_register_config_t *c) { (void)c; return ESP_OK; }
esp_err_t esp_pm_light_sleep_unregister_cbs(esp_pm_sleep_cbs_register_config_t *c) { (void)c; return ESP_OK; }
esp_err_t esp_sleep_enable_gpio_wakeup(void) { return ESP_OK; }
esp_err_t esp_sleep_enable_timer_wakeup(uint64_t us) { (void)us; return ESP_OK; }
esp_err_t esp_sleep_disable_wakeup_source(esp_sleep_source_t s) { (void)s; return ESP_OK; }
esp_err_t esp_sleep_cpu_retention_init(void) { return ESP_OK; }
esp_err_t esp_sleep_cpu_retention_deinit(void) { return ESP_OK; }
esp_err_t esp_sleep_pd_config(esp_sleep_pd_domain_t d, esp_sleep_pd_option_t o) { (void)d; (void)o; return ESP_OK; }
esp_err_t esp_light_sleep_start(void) { return ESP_OK; }
esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause(void) { return ESP_SLEEP_WAKEUP_UNDEFINED; }
void esp_deep_sleep_start(void)
{
    fprintf(stderr, "esp_deep_sleep_start(): the simulator exits\n");
    exit(0);
}

/* ---- esp_timer callbacks, on one dispatch thread like ESP_TIMER_TASK ---- */

struct sim_esp_timer {
    esp_timer_create_args_t args;
    int64_t due, period;
    bool active;
    struct sim_esp_timer *next;
};
static pthread_mutex_t s_tlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_tcond = PTHREAD_COND_INITIALIZER;
static struct sim_esp_timer *s_tlist;
static bool s_tthread;

static void *esp_timer_task(void *arg)
{
    (void)arg;
    pthread_setname_np("esp_timer");
    pthread_mutex_lock(&s_tlock);
    for (;;) {
        int64_t now = sim_uptime_us(), next = now + 50000;
        struct sim_esp_timer *fire = NULL;
        for (struct sim_esp_timer *t = s_tlist; t; t = t->next) {
            if (!t->active) continue;
            if (t->due <= now) {
                fire = t;
                break;
            }
            if (t->due < next) next = t->due;
        }
        if (fire) {
            if (fire->period) fire->due += fire->period;
            else fire->active = false;
            esp_timer_cb_t cb = fire->args.callback;
            void *a = fire->args.arg;
            pthread_mutex_unlock(&s_tlock);
            cb(a);
            pthread_mutex_lock(&s_tlock);
            continue;
        }
        struct timespec ts;
        struct timeval tv;
        gettimeofday(&tv, NULL);
        int64_t wake = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec + (next - now);
        ts.tv_sec = (time_t)(wake / 1000000);
        ts.tv_nsec = (long)(wake % 1000000) * 1000;
        pthread_cond_timedwait(&s_tcond, &s_tlock, &ts);
    }
    return NULL;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    struct sim_esp_timer *t = calloc(1, sizeof(*t));
    t->args = *args;
    pthread_mutex_lock(&s_tlock);
    t->next = s_tlist;
    s_tlist = t;
    if (!s_tthread) {
        pthread_t th;
        pthread_create(&th, NULL, esp_timer_task, NULL);
        pthread_detach(th);
        s_tthread = true;
    }
    pthread_mutex_unlock(&s_tlock);
    *out = t;
    return ESP_OK;
}

static esp_err_t arm(esp_timer_handle_t t, uint64_t us, bool periodic)
{
    pthread_mutex_lock(&s_tlock);
    t->due = sim_uptime_us() + (int64_t)us;
    t->period = periodic ? (int64_t)us : 0;
    t->active = true;
    pthread_cond_broadcast(&s_tcond);
    pthread_mutex_unlock(&s_tlock);
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us) { return arm(t, us, false); }
esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us) { return arm(t, us, true); }
esp_err_t esp_timer_restart(esp_timer_handle_t t, uint64_t us) { return arm(t, us, t->period != 0); }

esp_err_t esp_timer_stop(esp_timer_handle_t t)
{
    pthread_mutex_lock(&s_tlock);
    bool was = t->active;
    t->active = false;
    pthread_mutex_unlock(&s_tlock);
    return was ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t esp_timer_delete(esp_timer_handle_t t)
{
    pthread_mutex_lock(&s_tlock);
    for (struct sim_esp_timer **pp = &s_tlist; *pp; pp = &(*pp)->next) {
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    }
    pthread_mutex_unlock(&s_tlock);
    free(t);
    return ESP_OK;
}

bool esp_timer_is_active(esp_timer_handle_t t)
{
    return t->active;
}

/* ---- base64 (mbedTLS's API) ---- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int mbedtls_base64_encode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    size_t need = 4 * ((slen + 2) / 3) + 1;
    if (!dst || dlen < need) {
        *olen = need;
        return MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL;
    }
    size_t o = 0;
    for (size_t i = 0; i < slen; i += 3) {
        uint32_t v = (uint32_t)src[i] << 16 | (i + 1 < slen ? (uint32_t)src[i + 1] << 8 : 0) |
                     (i + 2 < slen ? src[i + 2] : 0);
        dst[o++] = (unsigned char)B64[v >> 18 & 63];
        dst[o++] = (unsigned char)B64[v >> 12 & 63];
        dst[o++] = i + 1 < slen ? (unsigned char)B64[v >> 6 & 63] : '=';
        dst[o++] = i + 2 < slen ? (unsigned char)B64[v & 63] : '=';
    }
    dst[o] = '\0';
    *olen = o;
    return 0;
}

int mbedtls_base64_decode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < slen; i++) {
        const char *p = strchr(B64, src[i]);
        if (src[i] == '=' || src[i] == '\n' || src[i] == '\r') continue;
        if (!p) return MBEDTLS_ERR_BASE64_INVALID_CHARACTER;
        acc = acc << 6 | (uint32_t)(p - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (dst && o < dlen) dst[o] = (unsigned char)(acc >> bits);
            o++;
        }
    }
    *olen = o;
    return dst && o > dlen ? MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL : 0;
}

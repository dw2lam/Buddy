/*
 * What Home Link and the cloud provide on the board, stood in for:
 *
 *  - Wi-Fi (muse_wifi_*, Link's muse_glue.c on the board): saved networks, a
 *    keeper that joins the first saved one in range, scans that list the
 *    panel's made-up access points, "not nearby" with backoff, naps. Joined,
 *    traffic goes through the Mac (sim_net.c).
 *  - Link (muse_link_*): online whenever Wi-Fi is; the SDK token lives in
 *    memory only (MUSE_SDK_TOKEN at startup, or >sdk_token=); paired.
 *  - BLE (muse_ble_*): off; the BLE CMD key=value commands (muse_ble_command,
 *    the console's fallback) work as on the board.
 *  - Muse chat (muse_hatch_*): a stand-in, not your Muse. The real voice loop
 *    (muse_voice.c) runs against it: it "hears" the note, thinks ~1.8 s,
 *    replies with the panel's reply text and a few seconds of speech-like
 *    audio, so listening -> thinking -> speaking -> idle and the reply card
 *    run as on the board. Nothing is sent anywhere.
 *  - AirPlay: a pretend sender driven by sim.airplay=... (no audio out):
 *    the Now Playing page, its cover and spectrum, through the firmware's
 *    own decoder and analyser.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "muse_airplay.h"
#include "muse_audio.h"
#include "muse_ble.h"
#include "muse_chat.h"
#include "muse_link.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_voice.h"
#include "muse_wifi.h"
#include "muse_tts.h"
#include "minimp3.h"
#include "sim.h"

static const char *TAG = "sim_link";

/* ======================= Wi-Fi ======================= */

typedef struct {
    char ssid[MUSE_SSID_MAX + 1];
    char pass[MUSE_PASS_MAX + 1];
    bool hidden, forgotten;
} saved_t;

static pthread_mutex_t s_wlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wkick = PTHREAD_COND_INITIALIZER;
static saved_t s_saved[MUSE_WIFI_SAVED_MAX];
static int s_nsaved;
static volatile bool s_connected, s_joining, s_away, s_nap, s_scanning;
static char s_joined[MUSE_SSID_MAX + 1], s_fail[40];
static int s_rssi;
static uint32_t s_scan_gen;
static muse_wifi_ap_t s_results[SIM_MAX_APS];
static int s_nresults;
static int64_t s_next_try;
static bool s_chosen;   /* the first saved network was just chosen: join it even if it doesn't auto-join */

/* Each network's options (muse_wifi_set_options), by name, in wifi_opts.txt. */
static muse_wifi_saved_t s_opts[MUSE_WIFI_SAVED_MAX];
static int s_nopts;

static void opts_path(char *out, size_t cap)
{
    snprintf(out, cap, "%s/wifi_opts.txt", g_sim.state_dir);
}

static void opts_save(void)
{
    char p[1100];
    opts_path(p, sizeof(p));
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < s_nopts; i++) {
        const muse_wifi_saved_t *o = &s_opts[i];
        fprintf(f, "%d\t%d\t%s\t%s\t%s\t%s\t%s\n", o->auto_join, o->manual_ip, o->ip[0] ? o->ip : "-",
                o->mask[0] ? o->mask : "-", o->gw[0] ? o->gw : "-", o->dns[0] ? o->dns : "-", o->ssid);
    }
    fclose(f);
}

static void field(char *dst, size_t cap, const char *src)
{
    snprintf(dst, cap, "%s", strcmp(src, "-") ? src : "");
}

static void opts_load(void)
{
    char p[1100], line[200];
    opts_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (s_nopts < MUSE_WIFI_SAVED_MAX && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *t[7];
        int n = 0;
        for (char *tok = strtok(line, "\t"); tok && n < 7; tok = strtok(NULL, n == 5 ? "" : "\t")) t[n++] = tok;
        if (n < 7) continue;
        muse_wifi_saved_t *o = &s_opts[s_nopts++];
        memset(o, 0, sizeof(*o));
        o->auto_join = atoi(t[0]);
        o->manual_ip = atoi(t[1]);
        field(o->ip, sizeof(o->ip), t[2]);
        field(o->mask, sizeof(o->mask), t[3]);
        field(o->gw, sizeof(o->gw), t[4]);
        field(o->dns, sizeof(o->dns), t[5]);
        snprintf(o->ssid, sizeof(o->ssid), "%s", t[6]);
    }
    fclose(f);
}

/* With s_wlock held. */
static void opts_get_locked(const char *ssid, muse_wifi_saved_t *out)
{
    for (int i = 0; i < s_nopts; i++) {
        if (!strcmp(s_opts[i].ssid, ssid)) {
            bool hidden = out->hidden;
            *out = s_opts[i];
            out->hidden = hidden;
            return;
        }
    }
    out->auto_join = true;
    out->manual_ip = false;
    out->ip[0] = out->mask[0] = out->gw[0] = out->dns[0] = '\0';
}

static void opts_drop_locked(const char *ssid)
{
    for (int i = 0; i < s_nopts; i++) {
        if (!ssid[0] || !strcmp(s_opts[i].ssid, ssid)) {
            memmove(&s_opts[i], &s_opts[i + 1], (size_t)(s_nopts - i - 1) * sizeof(s_opts[0]));
            s_nopts--;
            i--;
        }
    }
}

static void saved_path(char *out, size_t cap)
{
    snprintf(out, cap, "%s/wifi.txt", g_sim.state_dir);
}

/* Which networks are saved (names only; passwords are never written). */
static void save_list(void)
{
    char p[1100];
    saved_path(p, sizeof(p));
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < s_nsaved; i++) {
        if (!s_saved[i].forgotten) fprintf(f, "%d %s\n", s_saved[i].hidden, s_saved[i].ssid);
    }
    fclose(f);
}

static void load_list(void)
{
    char p[1100], line[80];
    saved_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) {
        /* First run: provisioned with the "home" network, as the board is. */
        snprintf(s_saved[0].ssid, sizeof(s_saved[0].ssid), "%s", g_sim.home_ssid);
        snprintf(s_saved[0].pass, sizeof(s_saved[0].pass), "simulated");
        s_nsaved = 1;
        save_list();
        return;
    }
    while (s_nsaved < MUSE_WIFI_SAVED_MAX && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strlen(line) < 3) continue;
        saved_t *s = &s_saved[s_nsaved++];
        memset(s, 0, sizeof(*s));
        s->hidden = line[0] == '1';
        snprintf(s->ssid, sizeof(s->ssid), "%s", line + 2);
        snprintf(s->pass, sizeof(s->pass), "simulated");
    }
    fclose(f);
}

void sim_wifi_set_aps_default(void)
{
    static const sim_ap_t D[] = {
        { "Home", -47, true, { 0x3c, 0x7c, 0x3f, 0x10, 0x20, 0x01 }, 6 },
        { "Buddy-Guest", -63, false, { 0x3c, 0x7c, 0x3f, 0x10, 0x20, 0x02 }, 6 },
        { "TELUS2F41", -72, true, { 0x58, 0x6d, 0x8f, 0x41, 0x2f, 0x41 }, 1 },
        { "Rogers 5G", -78, true, { 0xa0, 0x63, 0x91, 0x77, 0x01, 0x9c }, 36 },
        { "Cafe Waterloo", -84, false, { 0x70, 0x3a, 0xcb, 0x12, 0x88, 0x40 }, 11 },
        { "DIRECT-hp-printer", -86, true, { 0xfa, 0x34, 0x12, 0x00, 0xab, 0xcd }, 6 },
    };
    sim_lock();
    g_sim.n_aps = (int)(sizeof(D) / sizeof(D[0]));
    memcpy(g_sim.aps, D, sizeof(D));
    if (!g_sim.home_ssid[0]) snprintf(g_sim.home_ssid, sizeof(g_sim.home_ssid), "Home");
    sim_unlock();
}

static const sim_ap_t *in_range(const char *ssid)
{
    if (!g_sim.wifi_radio) return NULL;
    for (int i = 0; i < g_sim.n_aps; i++) {
        if (!strcmp(g_sim.aps[i].ssid, ssid)) return &g_sim.aps[i];
    }
    return NULL;
}

static void kick(void)
{
    pthread_mutex_lock(&s_wlock);
    s_next_try = 0;
    pthread_cond_broadcast(&s_wkick);
    pthread_mutex_unlock(&s_wlock);
}

static void *keeper(void *arg)
{
    (void)arg;
    pthread_setname_np("wifi_keeper");
    int64_t backoff = 5000000;
    for (;;) {
        bool on = muse_settings_wifi_on(), have = false;
        pthread_mutex_lock(&s_wlock);
        for (int i = 0; i < s_nsaved; i++) have |= !s_saved[i].forgotten;
        pthread_mutex_unlock(&s_wlock);
        if (!on || !have || s_nap) {
            if (s_connected) ESP_LOGI(TAG, "wifi %s", !on ? "off" : s_nap ? "napping" : "forgotten");
            s_connected = false;
            s_away = false;
        } else if (s_connected) {
            sim_lock();
            const sim_ap_t *ap = in_range(s_joined);
            s_rssi = ap ? ap->rssi : 0;
            sim_unlock();
            if (!ap) {
                ESP_LOGW(TAG, "wifi: lost %s", s_joined);
                s_connected = false;
                s_next_try = sim_uptime_us() + 2000000;
            }
        } else if (sim_uptime_us() >= s_next_try) {
            s_joining = true;
            sim_sleep_us(1200000);   /* scan + association + DHCP */
            const char *found = NULL;
            pthread_mutex_lock(&s_wlock);
            sim_lock();
            for (int i = 0; i < s_nsaved && !found; i++) {
                muse_wifi_saved_t o = { 0 };
                opts_get_locked(s_saved[i].ssid, &o);
                /* One set not to join by itself only joins when just chosen. */
                if (!o.auto_join && !(i == 0 && s_chosen)) continue;
                if (!s_saved[i].forgotten && in_range(s_saved[i].ssid)) found = s_saved[i].ssid;
            }
            s_chosen = false;
            if (found) {
                snprintf(s_joined, sizeof(s_joined), "%s", found);
                s_rssi = in_range(found)->rssi;
            }
            sim_unlock();
            pthread_mutex_unlock(&s_wlock);
            s_joining = false;
            if (found) {
                s_connected = true;
                s_away = false;
                s_fail[0] = '\0';
                backoff = 5000000;
                ESP_LOGI(TAG, "wifi: joined %s (%d dBm), 192.168.1.42", s_joined, s_rssi);
            } else {
                s_away = true;
                snprintf(s_fail, sizeof(s_fail), "No saved network nearby");
                s_next_try = sim_uptime_us() + backoff;
                ESP_LOGI(TAG, "no saved wifi network nearby; looking again in %d s", (int)(backoff / 1000000));
                backoff = backoff * 2 > 120000000 ? 120000000 : backoff * 2;
            }
        }
        pthread_mutex_lock(&s_wlock);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        pthread_cond_timedwait(&s_wkick, &s_wlock, &ts);
        pthread_mutex_unlock(&s_wlock);
    }
    return NULL;
}

void sim_wifi_init(void)
{
    load_list();
    opts_load();
    pthread_t th;
    pthread_create(&th, NULL, keeper, NULL);
    pthread_detach(th);
}

esp_err_t muse_wifi_start(void) { return ESP_OK; }
void muse_wifi_apply(void) { kick(); }
bool muse_wifi_connected(void) { return s_connected; }

void muse_wifi_status(muse_wifi_status_t *out)
{
    memset(out, 0, sizeof(*out));
    snprintf(out->mac, sizeof(out->mac), "02:00:5E:10:00:42");   /* made up */
    pthread_mutex_lock(&s_wlock);
    for (int i = 0; i < s_nsaved && !out->ssid[0]; i++) {
        if (!s_saved[i].forgotten) snprintf(out->ssid, sizeof(out->ssid), "%s", s_saved[i].ssid);
    }
    pthread_mutex_unlock(&s_wlock);
    if (s_connected) {
        out->state = MUSE_WIFI_CONNECTED;
        snprintf(out->ssid, sizeof(out->ssid), "%s", s_joined);
        snprintf(out->ip, sizeof(out->ip), "192.168.1.42");
        snprintf(out->mask, sizeof(out->mask), "255.255.255.0");
        snprintf(out->gw, sizeof(out->gw), "192.168.1.1");
        snprintf(out->dns, sizeof(out->dns), "192.168.1.1");
        out->rssi = s_rssi;
        pthread_mutex_lock(&s_wlock);
        muse_wifi_saved_t o = { 0 };
        opts_get_locked(s_joined, &o);
        pthread_mutex_unlock(&s_wlock);
        if (o.manual_ip && o.ip[0] && o.mask[0]) {
            out->manual_ip = true;
            snprintf(out->ip, sizeof(out->ip), "%s", o.ip);
            snprintf(out->mask, sizeof(out->mask), "%s", o.mask);
            snprintf(out->gw, sizeof(out->gw), "%s", o.gw);
            snprintf(out->dns, sizeof(out->dns), "%s", o.dns[0] ? o.dns : o.gw);
        }
        sim_lock();
        const sim_ap_t *ap = in_range(s_joined);
        if (ap) {
            out->channel = ap->channel;
            snprintf(out->bssid, sizeof(out->bssid), "%02X:%02X:%02X:%02X:%02X:%02X", ap->bssid[0], ap->bssid[1],
                     ap->bssid[2], ap->bssid[3], ap->bssid[4], ap->bssid[5]);
            snprintf(out->security, sizeof(out->security), "%s", ap->secure ? "WPA2" : "Open");
        }
        sim_unlock();
    } else if (!muse_settings_wifi_on()) {
        out->state = MUSE_WIFI_OFF;
    } else if (!out->ssid[0]) {
        out->state = MUSE_WIFI_NO_NETWORK;
    } else if (s_joining) {
        out->state = MUSE_WIFI_CONNECTING;
        snprintf(out->detail, sizeof(out->detail), "Joining...");
    } else if (s_away) {
        out->state = MUSE_WIFI_NOT_NEARBY;
        snprintf(out->detail, sizeof(out->detail), "%s", s_fail);
    } else {
        out->state = MUSE_WIFI_CONNECTING;
        snprintf(out->detail, sizeof(out->detail), "Joining...");
    }
}

const char *sim_wifi_state_name(void)
{
    muse_wifi_status_t st;
    muse_wifi_status(&st);
    static const char *const N[] = { "off", "no network", "joining", "connected", "failed", "not nearby" };
    return N[st.state];
}

void muse_wifi_power(muse_wifi_power_t level) { (void)level; }
void muse_wifi_keep_awake(bool on) { (void)on; }

void muse_wifi_nap(bool nap)
{
    s_nap = nap;
    kick();
}

static void *scan_task(void *arg)
{
    (void)arg;
    sim_sleep_us(2200000);   /* an active scan of every channel */
    pthread_mutex_lock(&s_wlock);
    sim_lock();
    s_nresults = 0;
    if (g_sim.wifi_radio) {
        for (int i = 0; i < g_sim.n_aps && s_nresults < SIM_MAX_APS; i++) {
            muse_wifi_ap_t *r = &s_results[s_nresults++];
            snprintf(r->ssid, sizeof(r->ssid), "%s", g_sim.aps[i].ssid);
            r->rssi = (int8_t)(g_sim.aps[i].rssi + (int)(arc4random() % 5) - 2);
            r->secure = g_sim.aps[i].secure;
        }
    }
    sim_unlock();
    /* strongest first */
    for (int i = 1; i < s_nresults; i++) {
        for (int j = i; j > 0 && s_results[j].rssi > s_results[j - 1].rssi; j--) {
            muse_wifi_ap_t t = s_results[j];
            s_results[j] = s_results[j - 1];
            s_results[j - 1] = t;
        }
    }
    s_scan_gen++;
    s_scanning = false;
    pthread_mutex_unlock(&s_wlock);
    return NULL;
}

esp_err_t muse_wifi_scan(void)
{
    if (s_scanning) return ESP_OK;
    s_scanning = true;
    pthread_t th;
    pthread_create(&th, NULL, scan_task, NULL);
    pthread_detach(th);
    return ESP_OK;
}

bool muse_wifi_scanning(void) { return s_scanning; }

int muse_wifi_scan_results(muse_wifi_ap_t *out, int max, uint32_t *gen)
{
    pthread_mutex_lock(&s_wlock);
    int n = s_nresults < max ? s_nresults : max;
    memcpy(out, s_results, sizeof(muse_wifi_ap_t) * (size_t)n);
    if (gen) *gen = s_scan_gen;
    pthread_mutex_unlock(&s_wlock);
    return n;
}

int muse_wifi_scan_bssids(muse_wifi_bssid_t *out, int max)
{
    sim_sleep_us(1500000);
    int n = 0;
    sim_lock();
    for (int i = 0; g_sim.wifi_radio && i < g_sim.n_aps && n < max; i++) {
        memcpy(out[n].bssid, g_sim.aps[i].bssid, 6);
        out[n].rssi = (int8_t)g_sim.aps[i].rssi;
        out[n].channel = (uint8_t)g_sim.aps[i].channel;
        out[n].nomap = strstr(g_sim.aps[i].ssid, "_nomap") != NULL;
        n++;
    }
    sim_unlock();
    return n;
}

int muse_wifi_saved(muse_wifi_saved_t *out, int max)
{
    int n = 0;
    pthread_mutex_lock(&s_wlock);
    for (int i = 0; i < s_nsaved && n < max; i++) {
        if (s_saved[i].forgotten) continue;
        snprintf(out[n].ssid, sizeof(out[n].ssid), "%s", s_saved[i].ssid);
        out[n].hidden = s_saved[i].hidden;
        opts_get_locked(s_saved[i].ssid, &out[n]);
        n++;
    }
    pthread_mutex_unlock(&s_wlock);
    return n;
}

void muse_wifi_forget(const char *ssid)
{
    pthread_mutex_lock(&s_wlock);
    for (int i = 0; i < s_nsaved; i++) {
        if (!ssid || !ssid[0] || !strcmp(s_saved[i].ssid, ssid)) s_saved[i].forgotten = true;
    }
    if (s_connected && (!ssid || !ssid[0] || !strcmp(ssid, s_joined))) s_connected = false;
    opts_drop_locked(ssid ? ssid : "");
    opts_save();
    save_list();
    pthread_mutex_unlock(&s_wlock);
    kick();
}

void muse_wifi_set_options(const muse_wifi_saved_t *in)
{
    if (!in || !in->ssid[0]) return;
    pthread_mutex_lock(&s_wlock);
    opts_drop_locked(in->ssid);
    if (s_nopts < MUSE_WIFI_SAVED_MAX) s_opts[s_nopts++] = *in;
    opts_save();
    pthread_mutex_unlock(&s_wlock);
    ESP_LOGI(TAG, "wifi: %s %s, %s", in->ssid, in->auto_join ? "auto-joins" : "joins when chosen",
             in->manual_ip ? in->ip : "DHCP");
}

void muse_wifi_join_saved(const char *ssid)
{
    char pass[MUSE_PASS_MAX + 1] = "";
    bool have = false;
    pthread_mutex_lock(&s_wlock);
    for (int i = 0; i < s_nsaved; i++) {
        if (!s_saved[i].forgotten && !strcmp(s_saved[i].ssid, ssid)) {
            snprintf(pass, sizeof(pass), "%s", s_saved[i].pass);
            have = true;
        }
    }
    pthread_mutex_unlock(&s_wlock);
    if (have) muse_link_wifi_set(ssid, pass);
}

/* ======================= Link ======================= */

static char *s_token;   /* memory only */

void sim_link_init(void)
{
    const char *t = getenv("MUSE_SDK_TOKEN");
    if (t && t[0]) {
        s_token = strdup(t);
        ESP_LOGI(TAG, "SDK token from MUSE_SDK_TOKEN (kept in memory only)");
    }
}

muse_link_state_t muse_link_state(void) { return s_connected ? MUSE_LINK_ONLINE : MUSE_LINK_OFFLINE; }
void muse_link_set_state(muse_link_state_t st) { (void)st; }
void muse_link_register(const muse_link_ops_t *ops) { (void)ops; }

const char *muse_link_state_name(muse_link_state_t st)
{
    static const char *const N[] = { "Starting", "Not paired", "Pairing", "Confirm", "Connecting", "Online", "Offline", "Error" };
    return (unsigned)st < 8 ? N[st] : "?";
}

bool muse_link_hatch_linked(void) { return true; }
const char *muse_link_sdk_token(void) { return s_token; }

bool muse_link_sdk_token_set(const char *token)
{
    if (!token || strncmp(token, "mgst_", 5)) return false;
    free(s_token);
    s_token = strdup(token);
    ESP_LOGI(TAG, "SDK token set (memory only, gone when the simulator quits)");
    return true;
}

bool muse_link_sdk_token_changed(void) { return false; }
bool muse_link_talk_press(void) { return false; }
void muse_link_reset_setup(void) { ESP_LOGI(TAG, "Link setup reset (simulated: nothing to forget)"); }
bool muse_link_ble_started(void) { return false; }
bool muse_link_req_ready(void) { return false; }
bool muse_link_req_send(int64_t id, const void *d, size_t n, bool end, int w) { (void)id; (void)d; (void)n; (void)end; (void)w; return false; }
void muse_link_req_cancel(int64_t id) { (void)id; }
void muse_link_ble_apply(void) {}
void muse_link_ble_quiet(bool q) { (void)q; }

bool muse_link_wifi_get(char *ssid, char *pass)
{
    pthread_mutex_lock(&s_wlock);
    ssid[0] = '\0';
    if (pass) pass[0] = '\0';
    for (int i = 0; i < s_nsaved; i++) {
        if (s_saved[i].forgotten) continue;
        snprintf(ssid, MUSE_SSID_MAX + 1, "%s", s_saved[i].ssid);
        if (pass) snprintf(pass, MUSE_PASS_MAX + 1, "%s", s_saved[i].pass);
        break;
    }
    pthread_mutex_unlock(&s_wlock);
    return true;
}

bool muse_link_wifi_set(const char *ssid, const char *pass)
{
    pthread_mutex_lock(&s_wlock);
    if (!ssid[0]) {
        s_nsaved = 0;
        s_connected = false;
    } else {
        int at = 0;
        while (at < s_nsaved && strcmp(s_saved[at].ssid, ssid)) at++;
        bool seen = false;
        for (int i = 0; i < s_nresults; i++) seen |= !strcmp(s_results[i].ssid, ssid);
        bool hidden = !seen && (at == s_nsaved || s_saved[at].hidden);
        if (at == s_nsaved && s_nsaved < MUSE_WIFI_SAVED_MAX) s_nsaved++;
        if (at == MUSE_WIFI_SAVED_MAX) at--;
        memmove(&s_saved[1], &s_saved[0], (size_t)at * sizeof(saved_t));
        memset(&s_saved[0], 0, sizeof(saved_t));
        snprintf(s_saved[0].ssid, sizeof(s_saved[0].ssid), "%s", ssid);
        snprintf(s_saved[0].pass, sizeof(s_saved[0].pass), "%s", pass ? pass : "");
        s_saved[0].hidden = hidden;
        if (s_connected && strcmp(s_joined, ssid)) s_connected = false;   /* rejoin the chosen one */
        s_chosen = true;
    }
    save_list();
    pthread_mutex_unlock(&s_wlock);
    kick();
    return true;
}

/* ======================= BLE ======================= */

void muse_ble_apply(void) {}
void muse_ble_forget_all(void) {}

void muse_ble_status(muse_ble_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->state = MUSE_BLE_OFF;
    snprintf(out->name, sizeof(out->name), "MuseGadget-614BE0");
}

int muse_ble_status_json(char *out, size_t len)
{
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    return snprintf(out, len, "{\"wifi\":\"%s\",\"ssid\":\"%s\",\"ble\":\"off\",\"sim\":true}", sim_wifi_state_name(), w.ssid);
}

static int parse_int(const char *v, int lo, int hi, int *out)
{
    char *end;
    long n = strtol(v, &end, 10);
    if (!*v || *end || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

/* muse_ble.c's run_command, for the console's key=value lines. */
void muse_ble_command(char *cmd)
{
    static char pend_ssid[MUSE_SSID_MAX + 1], pend_pass[MUSE_PASS_MAX + 1];
    char *v = strchr(cmd, '=');
    if (v) *v++ = '\0';
    else v = "";
    int n;
    const char *res = "ok";
    if (!strcmp(cmd, "wifi.ssid")) {
        snprintf(pend_ssid, sizeof(pend_ssid), "%s", v);
        pend_pass[0] = '\0';
    } else if (!strcmp(cmd, "wifi.pass")) {
        snprintf(pend_pass, sizeof(pend_pass), "%s", v);
    } else if (!strcmp(cmd, "wifi.connect")) {
        if (!pend_ssid[0]) res = "error: send wifi.ssid first";
        else {
            muse_settings_set_wifi_on(true);
            muse_settings_set_wifi(pend_ssid, pend_pass);
        }
    } else if (!strcmp(cmd, "wifi.forget")) {
        if (v[0]) muse_wifi_forget(v);
        else muse_settings_set_wifi("", "");
    } else if (!strcmp(cmd, "hatch.test")) {
        muse_hatch_test();
    } else if (!strcmp(cmd, "tts.key")) {
        muse_settings_set_tts_key(v);
    } else if (!strcmp(cmd, "tts.voice")) {
        muse_settings_set_tts_voice(v);
    } else if (!strcmp(cmd, "pet_name")) {
        muse_settings_set_pet_name(v);   /* empty: not named */
    } else if (!strcmp(cmd, "volume") && parse_int(v, 0, 100, &n)) {
        muse_settings_set_volume(n);
    } else if (!strcmp(cmd, "speaker") && parse_int(v, 0, 1, &n)) {
        muse_settings_set_speaker_on(n);
    } else if (!strcmp(cmd, "mic_gain") && parse_int(v, 0, MUSE_MIC_GAIN_MAX, &n)) {
        muse_settings_set_mic_gain(n);
    } else if (!strcmp(cmd, "brightness") && parse_int(v, 10, 100, &n)) {
        muse_settings_set_brightness(n);
    } else if (!strcmp(cmd, "sleep") && parse_int(v, 0, 3600, &n)) {
        muse_settings_set_sleep_s(n);
    } else if (!strncmp(cmd, "hatch.", 6)) {
        res = "error: Muse's account isn't simulated";
    } else {
        res = "error: unknown command or bad value";
    }
    bool secret = !strcmp(cmd, "wifi.pass") || !strncmp(cmd, "hatch.token", 11) || !strcmp(cmd, "tts.key");
    ESP_LOGI("muse_ble", "cmd %s%s%s -> %s", cmd, secret ? "" : "=", secret ? "" : v, res);
    muse_state_poke();
}

/* ======================= Muse chat (a stand-in) ======================= */

typedef enum { T_IDLE, T_RECORDING, T_WAITING } tphase_t;

static pthread_mutex_t s_hlock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    tphase_t phase;
    size_t frames;
    int64_t t_end;
    bool text;
    char heard[256], reply[512];
    bool sent_heard, sent_ack, sent_reply, sent_done;
    size_t audio_left, audio_total;
    double ph;
} s_t;
static char s_last[512];
static uint32_t s_last_ver;

static bool hatch_ready(void)
{
    return s_connected && g_sim.net_online && g_sim.agent_online;
}

void muse_hatch_start(void) { ESP_LOGI("muse_chat", "Muse stand-in: replies come from the simulator, not your Muse"); }
bool muse_hatch_ready(void) { return hatch_ready(); }
void muse_hatch_test(void) {}
void muse_hatch_config_changed(void) {}
void muse_hatch_set_resting(bool r) { (void)r; }

void muse_hatch_status(muse_hatch_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->state = !s_connected ? MUSE_HATCH_OFFLINE : hatch_ready() ? MUSE_HATCH_REACHABLE : MUSE_HATCH_UNREACHABLE;
    snprintf(out->detail, sizeof(out->detail), "%s", hatch_ready() ? "Simulated agent" : "Agent offline (sim)");
    snprintf(out->vm_id, sizeof(out->vm_id), "sim-vm");
}

const char *muse_hatch_state_name(muse_hatch_state_t st)
{
    static const char *const N[] = { "Not set up", "Offline", "Not tested", "Testing", "Connected", "Can't reach" };
    return (unsigned)st < 6 ? N[st] : "?";
}

static void begin(bool text, const char *heard)
{
    pthread_mutex_lock(&s_hlock);
    memset(&s_t, 0, sizeof(s_t));
    s_t.phase = text ? T_WAITING : T_RECORDING;
    s_t.text = text;
    s_t.t_end = sim_uptime_us();
    if (heard) snprintf(s_t.heard, sizeof(s_t.heard), "%s", heard);
    pthread_mutex_unlock(&s_hlock);
}

void muse_hatch_turn_begin(void) { begin(false, NULL); }

void muse_hatch_turn_audio(const int16_t *pcm, size_t frames)
{
    (void)pcm;
    pthread_mutex_lock(&s_hlock);
    s_t.frames += frames;
    pthread_mutex_unlock(&s_hlock);
}

size_t muse_hatch_turn_audio_wait(const int16_t *pcm, size_t frames, int wait_ms)
{
    (void)wait_ms;
    muse_hatch_turn_audio(pcm, frames);
    return frames;
}

/*
 * The reply spoken by Fish Audio when a key is set (>tts.key=, as on the
 * board): the firmware's own muse_tts.c fetches it, through the Mac, and
 * the MP3 is decoded here to the voice path's 16 kHz in place of the
 * stand-in's hum. Heard only with sim.speaker=1.
 */
static struct {
    bool on, ended;
    mp3dec_t dec;
    uint8_t mp3[64 * 1024];
    size_t mp3_len;
    int16_t *pcm;               /* 16 kHz, all of it so far */
    size_t pcm_len, pcm_cap, pcm_pos;
    double frac;                /* resampling: where in the source we are */
} s_say;

static void say_append(const int16_t *src, int n, int hz)
{
    double step = (double)hz / MUSE_AUDIO_RATE;
    for (;;) {
        int i = (int)s_say.frac;
        if (i + 1 >= n) break;
        double f = s_say.frac - i;
        if (s_say.pcm_len == s_say.pcm_cap) {
            s_say.pcm_cap = s_say.pcm_cap ? s_say.pcm_cap * 2 : MUSE_AUDIO_RATE * 8;
            s_say.pcm = realloc(s_say.pcm, s_say.pcm_cap * sizeof(int16_t));
        }
        s_say.pcm[s_say.pcm_len++] = (int16_t)(src[i] + (src[i + 1] - src[i]) * f);
        s_say.frac += step;
    }
    s_say.frac -= n - 1;
    if (s_say.frac < 0) s_say.frac = 0;
}

/* What's come of the MP3, decoded; the stand-in's lock held. */
static void say_pump(void)
{
    if (!s_say.on || s_say.ended) return;
    bool done = false, failed = false;
    size_t n;
    while (s_say.mp3_len < sizeof(s_say.mp3) &&
           (n = muse_tts_read(s_say.mp3 + s_say.mp3_len, sizeof(s_say.mp3) - s_say.mp3_len, &done, &failed)) > 0) {
        s_say.mp3_len += n;
    }
    size_t off = 0;
    static int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    while (s_say.mp3_len - off > (done ? 0 : 1445)) {
        mp3dec_frame_info_t info;
        int got = mp3dec_decode_frame(&s_say.dec, s_say.mp3 + off, (int)(s_say.mp3_len - off), pcm, &info);
        if (!info.frame_bytes) {
            if (done) off = s_say.mp3_len;
            break;
        }
        off += info.frame_bytes;
        if (got && info.channels == 2) {
            for (int k = 0; k < got; k++) pcm[k] = (int16_t)((pcm[2 * k] + pcm[2 * k + 1]) / 2);
        }
        if (got) say_append(pcm, got, info.hz);
    }
    memmove(s_say.mp3, s_say.mp3 + off, s_say.mp3_len - off);
    s_say.mp3_len -= off;
    if (done) {
        s_say.ended = true;
        ESP_LOGI("sim_tts", "%s: %.1f s of speech", failed && !s_say.pcm_len ? "no speech (shown instead)" : "spoken",
                 (double)s_say.pcm_len / MUSE_AUDIO_RATE);
        if (!s_say.pcm_len) s_say.on = false;   /* back to the hum's timing, as the board falls back to reading pace */
    }
}

static void say_start(const char *text)
{
    s_say.on = s_say.ended = false;
    s_say.mp3_len = s_say.pcm_len = s_say.pcm_pos = 0;
    s_say.frac = 0;
    mp3dec_init(&s_say.dec);
    if (muse_settings_speaker_on() && muse_tts_ready() && muse_tts_start(text, strlen(text))) {
        s_say.on = true;
        ESP_LOGI("sim_tts", "speaking the reply with Fish Audio");
    }
}

static void finish_turn(void)
{
    sim_lock();
    snprintf(s_t.reply, sizeof(s_t.reply), "%s", g_sim.agent_reply);
    sim_unlock();
    if (!s_t.heard[0]) {
        snprintf(s_t.heard, sizeof(s_t.heard), "(%.1f s of voice, simulated)", (double)s_t.frames / MUSE_AUDIO_RATE);
    }
    /* ~70 ms of speech a word */
    int words = 1;
    for (const char *p = s_t.reply; *p; p++) words += *p == ' ';
    s_t.audio_total = s_t.audio_left = (size_t)words * MUSE_AUDIO_RATE * 32 / 100;
    s_t.phase = T_WAITING;
    s_t.t_end = sim_uptime_us();
}

void muse_hatch_turn_end(void)
{
    pthread_mutex_lock(&s_hlock);
    if (s_t.phase == T_RECORDING) finish_turn();
    pthread_mutex_unlock(&s_hlock);
}

void muse_hatch_turn_cancel(void)
{
    muse_tts_cancel();
    pthread_mutex_lock(&s_hlock);
    s_t.phase = T_IDLE;
    s_say.on = false;
    pthread_mutex_unlock(&s_hlock);
}

muse_hatch_ev_t muse_hatch_turn_event(char *text, size_t cap)
{
    muse_hatch_ev_t ev = MUSE_HATCH_EV_NONE;
    pthread_mutex_lock(&s_hlock);
    int64_t since = sim_uptime_us() - s_t.t_end;
    if (s_t.phase == T_WAITING) {
        if (!hatch_ready()) {
            snprintf(text, cap, "MUSE ISN'T REACHABLE (SIM)");
            s_t.phase = T_IDLE;
            ev = MUSE_HATCH_EV_ERROR;
        } else if (!s_t.sent_heard && since > (s_t.text ? 100000 : 700000)) {
            s_t.sent_heard = true;
            snprintf(text, cap, "%s", s_t.heard);
            ev = MUSE_HATCH_EV_HEARD;
        } else if (s_t.sent_heard && !s_t.sent_ack && since > 900000) {
            s_t.sent_ack = true;
            text[0] = '\0';
            ev = MUSE_HATCH_EV_SENT;
        } else if (s_t.sent_heard && !s_t.sent_reply &&
                   since > (g_sim.agent_delay_ms > 0 ? g_sim.agent_delay_ms : 1800) * 1000LL) {
            s_t.sent_reply = true;
            say_start(s_t.reply);
            snprintf(text, cap, "%s", s_t.reply);
            snprintf(s_last, sizeof(s_last), "%s", s_t.reply);
            s_last_ver++;
            ev = MUSE_HATCH_EV_REPLY;
        } else if (s_t.sent_reply && !s_t.audio_left && !s_t.sent_done &&
                   !(s_say.on && (!s_say.ended || s_say.pcm_pos < s_say.pcm_len))) {
            s_t.sent_done = true;
            s_t.phase = T_IDLE;
            text[0] = '\0';
            ev = MUSE_HATCH_EV_DONE;
        }
    }
    pthread_mutex_unlock(&s_hlock);
    return ev;
}

size_t muse_hatch_turn_read(int16_t *pcm, size_t frames, int wait_ms)
{
    pthread_mutex_lock(&s_hlock);
    size_t n = 0;
    if (s_t.sent_reply && s_say.on) {
        say_pump();
        n = s_say.pcm_len - s_say.pcm_pos < frames ? s_say.pcm_len - s_say.pcm_pos : frames;
        memcpy(pcm, s_say.pcm + s_say.pcm_pos, n * sizeof(int16_t));
        s_say.pcm_pos += n;
        s_t.audio_left = 0;   /* the hum's not wanted */
        if (s_say.on) {
            s_t.audio_total = s_say.ended ? s_say.pcm_len : s_say.pcm_len + MUSE_AUDIO_RATE;
        }
    } else if (s_t.sent_reply && s_t.audio_left) {
        n = frames < s_t.audio_left ? frames : s_t.audio_left;
        for (size_t i = 0; i < n; i++) {
            /* Syllables: a 180 Hz voice, its loudness rising and falling 4 times a second. */
            double t = (double)(s_t.audio_total - s_t.audio_left + i) / MUSE_AUDIO_RATE;
            s_t.ph += 2 * M_PI * (170 + 30 * sin(t * 3)) / MUSE_AUDIO_RATE;
            double env = 0.5 + 0.5 * sin(t * 2 * M_PI * 4);
            pcm[i] = (int16_t)(7000 * env * (0.7 * sin(s_t.ph) + 0.3 * sin(s_t.ph * 3)));
        }
        s_t.audio_left -= n;
    }
    pthread_mutex_unlock(&s_hlock);
    if (!n && wait_ms) sim_sleep_us((int64_t)wait_ms * 1000);
    return n;
}

bool muse_chat_turn_busy(void) { return false; }

float muse_chat_turn_progress(size_t played)
{
    (void)played;
    pthread_mutex_lock(&s_hlock);
    float f = s_say.on ? (s_t.audio_total ? (float)s_say.pcm_pos / (float)s_t.audio_total : 0)
              : s_t.audio_total ? 1 - (float)s_t.audio_left / (float)s_t.audio_total : 0;
    pthread_mutex_unlock(&s_hlock);
    return f;
}

bool muse_hatch_turn_caption(size_t played, char *out, size_t cap)
{
    (void)played;
    pthread_mutex_lock(&s_hlock);
    bool have = s_t.sent_reply && s_t.reply[0];
    if (have) snprintf(out, cap, "%s", s_t.reply);
    pthread_mutex_unlock(&s_hlock);
    return have;
}

size_t muse_hatch_mp3_selftest(int16_t **pcm)
{
    *pcm = NULL;
    return 0;
}

/* A typed message, from the screen's keyboard: a voice-style turn. */
void muse_hatch_say(char *text)
{
    begin(true, text);
    pthread_mutex_lock(&s_hlock);
    finish_turn();
    s_t.text = true;
    pthread_mutex_unlock(&s_hlock);
    heap_caps_free(text);   /* the firmware's allocation */
}

/* ">chat=": the reply goes back on the console, as tools/muse/chat.py reads it. */
void muse_hatch_text_turn(char *text)
{
    sim_lock();
    char reply[512];
    snprintf(reply, sizeof(reply), "%s", g_sim.agent_reply);
    sim_unlock();
    muse_hatch_console("heard", text, NULL);
    muse_hatch_console("reply", reply, NULL);
    muse_hatch_console("done", NULL, NULL);
    snprintf(s_last, sizeof(s_last), "%s", reply);
    s_last_ver++;
    heap_caps_free(text);   /* the firmware's allocation */
}

void muse_hatch_text_cancel(void) {}

uint32_t muse_hatch_last_reply(char *out, size_t cap)
{
    pthread_mutex_lock(&s_hlock);
    if (out && cap) snprintf(out, cap, "%s", s_last);
    uint32_t v = s_last_ver;
    pthread_mutex_unlock(&s_hlock);
    return v;
}

/* ======================= AirPlay ======================= */
/*
 * A pretend sender, driven from the console (sim.airplay=..., see
 * sim_airplay_cmd), so the Music app's Now Playing page can be seen: the
 * same switch logic as muse_airplay.c, the cover through the firmware's own
 * decoder (muse_np.c) and the spectrum from a synthesised beat fed through
 * the firmware's analyser as the real sink would, silently.
 */
static pthread_mutex_t s_ap_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_ap_want;
static muse_airplay_status_t s_ap;
static muse_np_art_t s_ap_art;
static bool s_ap_art_new;
static int s_ap_track;
static double s_ap_t;          /* seconds of music synthesised */
static int64_t s_ap_last_us;
static const char *const s_ap_titles[][2] = {
    { "Harbour Lights", "The Paper Moons" },
    { "Neon Tide", "Juniper Coast" },
    { "Slow Orbit", "Mara Vale" },
};

static void ap_seq(void) { s_ap.seq++; }

static void ap_want(bool on)
{
    pthread_mutex_lock(&s_ap_lock);
    s_ap_want = on;
    s_ap.running = on;
    if (!on) {
        s_ap.connected = s_ap.playing = false;
        s_ap.title[0] = s_ap.artist[0] = 0;
    }
    ap_seq();
    pthread_mutex_unlock(&s_ap_lock);
    if (!on) muse_np_stop();
}

static void ap_set_track(int i)
{
    int n = (int)(sizeof(s_ap_titles) / sizeof(s_ap_titles[0]));
    s_ap_track = ((i % n) + n) % n;
    snprintf(s_ap.title, sizeof(s_ap.title), "%s", s_ap_titles[s_ap_track][0]);
    snprintf(s_ap.artist, sizeof(s_ap.artist), "%s", s_ap_titles[s_ap_track][1]);
    snprintf(s_ap.album, sizeof(s_ap.album), "Simulated");
}

static void ap_art_set(muse_np_art_t a)
{
    pthread_mutex_lock(&s_ap_lock);
    muse_np_art_t old = s_ap_art;
    s_ap_art = a;
    s_ap_art_new = true;
    ap_seq();
    pthread_mutex_unlock(&s_ap_lock);
    heap_caps_free(old.px);
}

void sim_airplay_cmd(const char *v)
{
    if (!strcmp(v, "play") || !strcmp(v, "pause")) {
        pthread_mutex_lock(&s_ap_lock);
        if (!s_ap.running) {
            pthread_mutex_unlock(&s_ap_lock);
            ESP_LOGW("sim_airplay", "not running: open Music with AirPlay switched on");
            return;
        }
        s_ap.connected = true;
        s_ap.playing = !strcmp(v, "play");
        if (!s_ap.title[0]) ap_set_track(0);
        ap_seq();
        pthread_mutex_unlock(&s_ap_lock);
    } else if (!strcmp(v, "stop")) {
        pthread_mutex_lock(&s_ap_lock);
        s_ap.connected = s_ap.playing = false;
        s_ap.title[0] = s_ap.artist[0] = s_ap.album[0] = 0;
        ap_seq();
        pthread_mutex_unlock(&s_ap_lock);
        ap_art_set((muse_np_art_t){ 0 });
        muse_np_stop();
    } else if (!strncmp(v, "art:", 4)) {
        /* As the RTSP task would: decode on arrival, leave it for the app. */
        FILE *f = fopen(v + 4, "rb");
        if (!f) {
            ESP_LOGW("sim_airplay", "no cover at %s", v + 4);
            return;
        }
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *buf = malloc(n > 0 ? (size_t)n : 1);
        size_t got = buf ? fread(buf, 1, (size_t)n, f) : 0;
        fclose(f);
        muse_np_art_t a = { 0 };
        int64_t t0 = esp_timer_get_time();
        bool ok = got && muse_np_decode(buf, got, MUSE_AIRPLAY_ART_PX, &a);
        ESP_LOGI("sim_airplay", "cover %s: %dx%d tint %06x from %zu bytes in %lld us", ok ? "decoded" : "NOT decoded",
                 a.w, a.h, (unsigned)a.tint, got, (long long)(esp_timer_get_time() - t0));
        free(buf);
        ap_art_set(a);
    } else if (!strcmp(v, "noart")) {
        ap_art_set((muse_np_art_t){ 0 });
    } else {
        ESP_LOGW("sim_airplay", "sim.airplay=play|pause|stop|art:PATH.jpg|noart");
    }
}

void muse_airplay_start(void) {}
void muse_airplay_app(bool open) { ap_want(open && muse_settings_airplay()); }
void muse_airplay_set(bool on)
{
    muse_settings_set_airplay(on);
    ap_want(on);
}
bool muse_airplay_wanted(void) { return s_ap_want; }
void muse_airplay_status(muse_airplay_status_t *out)
{
    pthread_mutex_lock(&s_ap_lock);
    *out = s_ap;
    pthread_mutex_unlock(&s_ap_lock);
}
void muse_airplay_play_pause(void)
{
    pthread_mutex_lock(&s_ap_lock);
    if (s_ap.connected) {
        s_ap.playing = !s_ap.playing;
        ap_seq();
    }
    pthread_mutex_unlock(&s_ap_lock);
}
static void ap_skip(int d)
{
    pthread_mutex_lock(&s_ap_lock);
    if (s_ap.connected) {
        ap_set_track(s_ap_track + d);
        ap_seq();
    }
    pthread_mutex_unlock(&s_ap_lock);
}
void muse_airplay_next(void) { ap_skip(1); }
void muse_airplay_prev(void) { ap_skip(-1); }

bool muse_airplay_art(muse_np_art_t *out)
{
    pthread_mutex_lock(&s_ap_lock);
    bool changed = s_ap_art_new;
    if (changed) {
        *out = s_ap_art;
        memset(&s_ap_art, 0, sizeof(s_ap_art));
        s_ap_art_new = false;
    }
    pthread_mutex_unlock(&s_ap_lock);
    return changed;
}

/* A beat at 118 bpm: kick, bass line, a chord and hi-hats, 16-bit stereo. */
static void ap_synth(int16_t *lr, int frames, int rate)
{
    static const float bass[8] = { 55.0f, 55.0f, 65.41f, 73.42f, 49.0f, 49.0f, 61.74f, 73.42f };
    const float beat = 60.0f / 118.0f;
    uint32_t seed = (uint32_t)(s_ap_t * 1000003.0);
    for (int i = 0; i < frames; i++) {
        double t = s_ap_t + (double)i / rate;
        float tb = fmodf((float)t, beat);              /* into this beat */
        float te = fmodf((float)t, beat / 2);          /* into this eighth */
        int bar8 = (int)(t / beat) % 8;
        float kick = sinf(2 * (float)M_PI * (45.0f + 90.0f * expf(-tb * 30.0f)) * tb) * expf(-tb * 9.0f);
        float f = bass[bar8];
        float ph = fmodf((float)t * f, 1.0f);
        float bs = (2.0f * ph - 1.0f) * 0.35f * (0.6f + 0.4f * expf(-tb * 4.0f));
        float chord = 0;
        const float notes[3] = { 261.63f, 329.63f, 392.0f };
        for (int k = 0; k < 3; k++) chord += sinf(2 * (float)M_PI * notes[k] * (float)t) * 0.08f;
        seed = seed * 1664525u + 1013904223u;
        float noise = ((int)(seed >> 9) - (1 << 22)) / (float)(1 << 22);
        float hat = noise * 0.18f * expf(-te * 60.0f);
        float v = 0.55f * kick + bs + chord + hat;
        if (v > 1) v = 1;
        if (v < -1) v = -1;
        lr[2 * i] = lr[2 * i + 1] = (int16_t)(v * 26000);
    }
    s_ap_t += (double)frames / rate;
}

void muse_airplay_bands(uint8_t out[MUSE_NP_BANDS])
{
    int64_t now = esp_timer_get_time();
    bool playing;
    pthread_mutex_lock(&s_ap_lock);
    playing = s_ap.playing;
    pthread_mutex_unlock(&s_ap_lock);
    if (playing) {
        /* What would have gone to the speaker since the last frame, in the
         * sink's 352-frame writes (capped: the sim may have paused). */
        int64_t us = s_ap_last_us ? now - s_ap_last_us : 33000;
        if (us > 100000) us = 100000;
        int frames = (int)(us * 44100 / 1000000);
        static int16_t buf[352 * 2];
        while (frames > 0) {
            int n = frames < 352 ? frames : 352;
            ap_synth(buf, n, 44100);
            muse_np_audio(buf, (size_t)n, 44100);
            frames -= n;
        }
    }
    s_ap_last_us = now;
    muse_np_bands(out);
    static int dbg;
    if (getenv("SIM_NP_DEBUG") && ++dbg % 15 == 0) {
        char t[160]; int o = 0;
        for (int i = 0; i < MUSE_NP_BANDS; i++) o += snprintf(t + o, sizeof(t) - o, "%d ", out[i]);
        printf("@bands %s\n", t);
    }
}

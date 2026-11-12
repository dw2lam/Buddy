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
 *  - AirPlay: never starts (its receiver isn't simulated).
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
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
                if (!s_saved[i].forgotten && in_range(s_saved[i].ssid)) found = s_saved[i].ssid;
            }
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
    pthread_mutex_lock(&s_wlock);
    for (int i = 0; i < s_nsaved && !out->ssid[0]; i++) {
        if (!s_saved[i].forgotten) snprintf(out->ssid, sizeof(out->ssid), "%s", s_saved[i].ssid);
    }
    pthread_mutex_unlock(&s_wlock);
    if (s_connected) {
        out->state = MUSE_WIFI_CONNECTED;
        snprintf(out->ssid, sizeof(out->ssid), "%s", s_joined);
        snprintf(out->ip, sizeof(out->ip), "192.168.1.42");
        out->rssi = s_rssi;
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
    save_list();
    pthread_mutex_unlock(&s_wlock);
    kick();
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
    bool secret = !strcmp(cmd, "wifi.pass") || !strncmp(cmd, "hatch.token", 11);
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
    pthread_mutex_lock(&s_hlock);
    s_t.phase = T_IDLE;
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
            snprintf(text, cap, "%s", s_t.reply);
            snprintf(s_last, sizeof(s_last), "%s", s_t.reply);
            s_last_ver++;
            ev = MUSE_HATCH_EV_REPLY;
        } else if (s_t.sent_reply && !s_t.audio_left && !s_t.sent_done) {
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
    if (s_t.sent_reply && s_t.audio_left) {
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
    float f = s_t.audio_total ? 1 - (float)s_t.audio_left / (float)s_t.audio_total : 0;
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

void muse_airplay_start(void) {}
void muse_airplay_app(bool open) { (void)open; }
void muse_airplay_set(bool on)
{
    if (on) ESP_LOGW("muse_airplay", "AirPlay isn't simulated: the receiver stays off");
}
bool muse_airplay_wanted(void) { return false; }
void muse_airplay_status(muse_airplay_status_t *out) { memset(out, 0, sizeof(*out)); }
void muse_airplay_play_pause(void) {}
void muse_airplay_next(void) {}
void muse_airplay_prev(void) {}

/*
 * The board's serial console on stdin/stdout, plus the simulator's own lines.
 *
 * Everything typed goes to the firmware's console exactly as over USB: the
 * one-letter bench keys (d/u talk, p, z/w, a/s) and ">key=value" lines
 * (>tap=, >path=, >gps=, >pin=, >ui=, >app=, >mem ... see muse_input.c),
 * whose "@..." answers come back on stdout. Lines the firmware never sees:
 *
 *   shot:PATH            save the screen (the panel's memory) as a PNG
 *   shot:seen:PATH       ... as you'd see it (brightness, asleep = black)
 *   wait:MS              (scripts) pause
 *   wait:ready           (scripts) until the UI is up and the heap calibrated
 *   sim.KEY=VALUE        drive the emulated hardware (sim.help lists them)
 *   quit                 exit
 */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "muse_console.h"
#include "muse_link.h"
#include "muse_wifi.h"
#include "sim.h"

static const char *TAG = "sim";
bool g_sim_stdin_quits;

/* ---- the firmware's console (muse_console.h) ---- */

#define RX 16384
static uint8_t s_rx[RX];
static int s_rh, s_rt;
static pthread_mutex_t s_rxl = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_rxc = PTHREAD_COND_INITIALIZER;

esp_err_t muse_console_install(size_t rx_buf)
{
    (void)rx_buf;
    return ESP_OK;
}

bool muse_console_getc(uint8_t *c)
{
    pthread_mutex_lock(&s_rxl);
    while (s_rh == s_rt) pthread_cond_wait(&s_rxc, &s_rxl);
    *c = s_rx[s_rt];
    s_rt = (s_rt + 1) % RX;
    pthread_mutex_unlock(&s_rxl);
    return true;
}

size_t muse_console_read(uint8_t *buf, size_t n, int quiet_ms)
{
    (void)quiet_ms;
    size_t got = 0;
    while (got < n && muse_console_getc(buf + got)) got++;
    return got;
}

bool muse_console_write(const void *buf, size_t n)
{
    fwrite(buf, 1, n, stdout);
    fflush(stdout);
    return true;
}

bool muse_console_host(void)
{
    return g_sim.usb;   /* a cable to a computer: the bench's case */
}

void sim_console_inject(const char *text)
{
    pthread_mutex_lock(&s_rxl);
    for (const char *p = text; *p; p++) {
        int next = (s_rh + 1) % RX;
        if (next == s_rt) break;
        s_rx[s_rh] = (uint8_t)*p;
        s_rh = next;
    }
    pthread_cond_broadcast(&s_rxc);
    pthread_mutex_unlock(&s_rxl);
}

/* ">sdk_token=": kept in memory only (main/sdk_token_console.c on the board
 * stores it in NVS and restarts). */
bool sim_console_hook(const char *line)
{
    if (strncmp(line, "sdk_token=", 10)) return false;
    bool ok = muse_link_sdk_token_set(line + 10);
    printf("@sdk_token %s\n", ok ? "ok (simulator: memory only)" : "error invalid");
    fflush(stdout);
    return true;
}

/* ---- the simulator's commands ---- */

void sim_hw_status(char *out, size_t cap);
bool sim_sd_mounted(void);
void sim_main_power_on(void);
void sim_board_set_calibration(size_t int_free, size_t psram_free, bool on);
extern bool g_sim_wifiloc_real;

static void *pwr_click(void *arg)
{
    int ms = (int)(intptr_t)arg;
    sim_board_power_key(true);
    sim_sleep_us((int64_t)ms * 1000);
    sim_board_power_key(false);
    return NULL;
}

static void *boot_click(void *arg)
{
    int ms = (int)(intptr_t)arg;
    sim_board_boot_key(true);
    sim_sleep_us((int64_t)ms * 1000);
    sim_board_boot_key(false);
    return NULL;
}

/* A case button: arg = button | presses << 4 | held ms << 8 (0: a quick press). */
static void *case_button(void *arg)
{
    int a = (int)(intptr_t)arg, i = a & 15, n = (a >> 4) & 15, ms = a >> 8;
    for (int k = 0; k < n; k++) {
        sim_board_case_button(i, true);
        sim_sleep_us((int64_t)(ms ? ms : 90) * 1000);
        sim_board_case_button(i, false);
        if (k + 1 < n) sim_sleep_us(130 * 1000);
    }
    return NULL;
}

/* Talking: BOOT held with the mic hearing a voice, then let go. */
static void *talk(void *arg)
{
    int ms = (int)(intptr_t)arg;
    float was = g_sim.mic_level;
    g_sim.mic_level = 0.5f;
    sim_board_boot_key(true);
    sim_sleep_us((int64_t)ms * 1000);
    sim_board_boot_key(false);
    g_sim.mic_level = was;
    return NULL;
}

typedef struct {
    int x1, y1, x2, y2, ms;
    float scale;
    char *path;
} gesture_t;

static void *path_move(void *arg)
{
    gesture_t *g = arg;
    int px[64], py[64], np = 0;
    for (char *c = g->path; c && *c && np < 64; c = strchr(c, ';') ? strchr(c, ';') + 1 : NULL) {
        if (sscanf(c, "%d,%d", &px[np], &py[np]) == 2) np++;
    }
    for (int k = 0; k + 1 < np; k++) {
        int len = abs(px[k + 1] - px[k]) + abs(py[k + 1] - py[k]), steps = len / 6 + 1;
        for (int i = 0; i < steps; i++) {
            sim_touch_set(true, px[k] + (px[k + 1] - px[k]) * i / steps, py[k] + (py[k + 1] - py[k]) * i / steps);
            sim_sleep_us(10000);
        }
    }
    if (np) {
        sim_touch_set(true, px[np - 1], py[np - 1]);
        sim_sleep_us(20000);
        sim_touch_set(false, px[np - 1], py[np - 1]);
    }
    free(g->path);
    free(g);
    return NULL;
}

static void *swipe(void *arg)
{
    gesture_t g = *(gesture_t *)arg;
    free(arg);
    int steps = g.ms / 10 > 2 ? g.ms / 10 : 2;
    for (int i = 0; i <= steps; i++) {
        sim_touch_set(true, g.x1 + (g.x2 - g.x1) * i / steps, g.y1 + (g.y2 - g.y1) * i / steps);
        sim_sleep_us(10000);
    }
    sim_sleep_us(20000);
    sim_touch_set(false, g.x2, g.y2);
    return NULL;
}

static void *press_hold(void *arg)
{
    gesture_t g = *(gesture_t *)arg;
    free(arg);
    sim_touch_set(true, g.x1, g.y1);
    sim_sleep_us((int64_t)g.ms * 1000);
    sim_touch_set(false, g.x1, g.y1);
    return NULL;
}

static void *pinch(void *arg)
{
    gesture_t g = *(gesture_t *)arg;
    free(arg);
    for (int i = 0; i <= 30; i++) {
        sim_touch_pinch(true, 1 + (g.scale - 1) * i / 30.0f);
        sim_sleep_us(16000);
    }
    sim_sleep_us(50000);
    sim_touch_pinch(false, g.scale);
    return NULL;
}

static void spawn(void *(*fn)(void *), void *arg)
{
    pthread_t th;
    pthread_create(&th, NULL, fn, arg);
    pthread_detach(th);
}

static bool on(const char *v)
{
    return !strcmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "in") || !strcasecmp(v, "yes") || !strcasecmp(v, "true");
}

void sim_print_status(void)
{
    char a[256], b[256];
    sim_heap_stats_t m;
    sim_heap_stats(&m);
    sim_hw_status(a, sizeof(a));
    sim_gps_status(b, sizeof(b));
    struct tm lt;
    time_t t = sim_wall_time();
    localtime_r(&t, &lt);
    printf("@sim %s\n@sim %s\n@sim wifi=%s radio=%d online=%d sd=%s%s rtc=%04d-%02d-%02d %02d:%02d:%02d%s offset=%llds\n"
           "@sim panel bright=%d sleep=%d paused=%d fps=%.0f frame=%.1fms speed=%s cpu=%.1fx\n"
           "@sim mem int=%zuK/%zuK (largest %zu, min %zuK, fails %u) psram=%zuK/%zuK (min %zuK, fails %u) set-aside %zuK/%zuK"
           " lvgl-small=%zu blocks %zuK at 64-bit\n",
           a, b, sim_wifi_state_name(), g_sim.wifi_radio, g_sim.net_online, g_sim.sd_inserted ? "in" : "out",
           sim_sd_mounted() ? " (mounted)" : "", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min,
           lt.tm_sec, g_sim.rtc_synced ? "" : " (not synced)", (long long)g_sim.rtc_offset_s, g_sim.brightness,
           g_sim.panel_sleep, g_sim.display_paused, (double)g_sim.fps, (double)g_sim.frame_ms,
           g_sim.board_speed ? "board" : "fast", (double)g_sim.cpu_scale, m.int_free / 1024, m.int_total / 1024,
           m.int_largest, m.int_min / 1024, m.fails_int, m.psram_free / 1024, m.psram_total / 1024, m.psram_min / 1024,
           m.fails_psram, m.reserved_int / 1024, m.reserved_psram / 1024, m.lv_small_n, m.lv_small_bytes / 1024);
    fflush(stdout);
}

static const char HELP[] =
    "@sim commands (stdin, scripts, or the panel does the same):\n"
    "  shot:PATH | shot:seen:PATH          PNG of the panel's memory / as seen\n"
    "  wait:MS | wait:ready                (scripts)\n"
    "  sim.status | sim.mem | sim.tasks | sim.help | quit\n"
    "  sim.battery=0..100  sim.usb=0|1  sim.charge=0|1  sim.nobattery=0|1  sim.battrate=X\n"
    "  sim.pwr=click|long|down|up|MS       PWR key (AXP2101)\n"
    "  sim.boot=click|down|up|MS           BOOT key (talk)\n"
    "  sim.btn=a|b|c,click|double|triple|down|up|MS  the case's buttons\n"
    "  sim.talk=MS                         hold BOOT while the mic hears a voice\n"
    "  sim.mic=0..1  sim.speaker=0|1 (Mac audio out, default 0)\n"
    "  sim.tilt=ROLL,PITCH (deg)  sim.shake  sim.nudge\n"
    "  sim.type=TEXT  sim.key=return|backspace|left|right   into the text field on screen\n"
    "  sim.touch=X,Y,1|0  sim.tap=X,Y  sim.hold=X,Y[,MS]  sim.swipe=X1,Y1,X2,Y2[,MS]\n"
    "  sim.path=X,Y;X,Y;...  sim.pinch=SCALE\n"
    "  sim.speed=board|fast  sim.cpu=X  sim.perf (cost a frame since the last)\n"
    "  sim.time=HH:MM  sim.timeoffset=SECONDS  sim.rtc=sync\n"
    "  sim.wifi=0|1 (in range)  sim.net=0|1 (internet)  sim.wifiloc=sim|real\n"
    "  sim.sd=in|out  sim.sddir=PATH\n"
    "  sim.gps=none|nofix|fix|replay  sim.pos=LAT,LON  sim.acc=M  sim.gspeed=M/S  sim.course=DEG\n"
    "  sim.baud=RATE  sim.replay=FILE  sim.replayspeed=M/S (0: a point a second)  sim.replayrate=PTS/S\n"
    "  sim.replayloop=0|1  sim.replayseek=N\n"
    "  sim.agent=0|1  sim.reply=TEXT  sim.replydelay=MS\n"
    "  sim.ble=connect|disconnect  sim.ble.mtu=N  sim.ble.sub=0|1  sim.ble.write=HEX  sim.ble.read\n"
    "                                      a virtual phone on Link's setup (--no-ble; notifications: @ble.notify)\n"
    "  sim.airplay=play|pause|stop|art:PATH.jpg|noart (Music open, AirPlay on)\n"
    "  sim.calibrate=INT_KB,PSRAM_KB  sim.largest=BYTES\n"
    "  sim.power=on (after a power-off)  sim.scale=1|actual|2  sim.panel  sim.winshot=PATH.png\n";

bool sim_command(const char *raw)
{
    char line[1200];
    snprintf(line, sizeof(line), "%s", raw);
    line[strcspn(line, "\r\n")] = '\0';
    if (!strncmp(line, "pic:", 4)) {
        extern bool sim_display_pic_shot(int page, const char *path);
        int page = atoi(line + 4);
        const char *c = strchr(line + 4, ':');
        if (c) sim_display_pic_shot(page, c + 1);
        return true;
    }
    if (!strncmp(line, "shot:", 5)) {
        sim_display_shot(line + 5);
        return true;
    }
    if (!strcmp(line, "quit") || !strcmp(line, "sim.quit")) {
        g_sim.quit = true;
        return true;
    }
    if (!strncmp(line, "wait:", 5)) {
        if (!strcmp(line + 5, "ready")) {
            while (!g_sim.heap_calibrated && !g_sim.quit) sim_sleep_us(20000);
        } else {
            sim_sleep_us((int64_t)atoi(line + 5) * 1000);
        }
        return true;
    }
    if (strncmp(line, "sim.", 4)) return false;
    char *k = line + 4, *v = strchr(k, '=');
    if (v) *v++ = '\0';
    else v = "";
    double a = 0, b = 0;
    int x, y, x2, y2, ms;

    if (!strcmp(k, "help")) {
        fputs(HELP, stdout);
    } else if (!strcmp(k, "status") || !strcmp(k, "mem")) {
        sim_print_status();
        return true;
    } else if (!strcmp(k, "tasks")) {
        char buf[2048];
        sim_task_list(buf, sizeof(buf));
        printf("@sim tasks %s\n", buf);
    } else if (!strcmp(k, "battery")) {
        g_sim.battery_pct = atoi(v) < 0 ? 0 : atoi(v) > 100 ? 100 : atoi(v);
    } else if (!strcmp(k, "usb")) {
        g_sim.usb = on(v);
    } else if (!strcmp(k, "charge")) {
        g_sim.charge_enabled = on(v);
    } else if (!strcmp(k, "nobattery")) {
        g_sim.battery_present = !on(v);
    } else if (!strcmp(k, "battrate")) {
        g_sim.batt_rate = (float)atof(v);
    } else if (!strcmp(k, "pwr")) {
        if (!strcmp(v, "down")) sim_board_power_key(true);
        else if (!strcmp(v, "up")) sim_board_power_key(false);
        else spawn(pwr_click, (void *)(intptr_t)(!strcmp(v, "long") ? 2200 : atoi(v) > 0 ? atoi(v) : 150));
    } else if (!strcmp(k, "btn")) {
        /* sim.btn=a|b|c,click|double|triple|down|up|MS */
        int i = (v[0] | 0x20) - 'a';
        const char *how = strchr(v, ',') ? strchr(v, ',') + 1 : "click";
        if (i >= 0 && i < 3) {
            if (!strcmp(how, "down")) sim_board_case_button(i, true);
            else if (!strcmp(how, "up")) sim_board_case_button(i, false);
            else {
                int n = !strcmp(how, "double") ? 2 : !strcmp(how, "triple") ? 3 : 1, ms = atoi(how);
                spawn(case_button, (void *)(intptr_t)(i | n << 4 | (ms > 0 ? ms : 0) << 8));
            }
        }
    } else if (!strcmp(k, "boot")) {
        if (!strcmp(v, "down")) sim_board_boot_key(true);
        else if (!strcmp(v, "up")) sim_board_boot_key(false);
        else spawn(boot_click, (void *)(intptr_t)(atoi(v) > 0 ? atoi(v) : 150));
    } else if (!strcmp(k, "talk")) {
        spawn(talk, (void *)(intptr_t)(atoi(v) > 0 ? atoi(v) : 2000));
    } else if (!strcmp(k, "mic")) {
        g_sim.mic_level = (float)atof(v);
    } else if (!strcmp(k, "speaker")) {
        g_sim.speaker_out = on(v);
    } else if (!strcmp(k, "tilt") && sscanf(v, "%lf,%lf", &a, &b) >= 1) {
        g_sim.tilt_x_deg = (float)a;
        g_sim.tilt_y_deg = (float)b;
    } else if (!strcmp(k, "shake")) {
        g_sim.shake_until_us = sim_uptime_us() + 700000;
    } else if (!strcmp(k, "nudge")) {
        g_sim.nudge_until_us = sim_uptime_us() + 600000;
    } else if (!strcmp(k, "touch") && sscanf(v, "%d,%d,%d", &x, &y, &ms) == 3) {
        sim_touch_set(ms != 0, x, y);
    } else if (!strcmp(k, "type")) {
        /* Into the text field on screen, as the Mac keyboard types. */
        printf("@sim %s\n", sim_text_key(SIM_KEY_TEXT, v) ? "ok typed" : "error no text field");
    } else if (!strcmp(k, "key")) {
        int key = !strcmp(v, "return") ? SIM_KEY_RETURN : !strcmp(v, "backspace") ? SIM_KEY_BACKSPACE
                : !strcmp(v, "left") ? SIM_KEY_LEFT : !strcmp(v, "right") ? SIM_KEY_RIGHT : -1;
        printf("@sim %s\n", key >= 0 && sim_text_key(key, NULL) ? "ok key" : "error no text field or key");
    } else if (!strcmp(k, "tap") && sscanf(v, "%d,%d", &x, &y) == 2) {
        gesture_t *g = calloc(1, sizeof(*g));
        *g = (gesture_t){ x, y, x, y, 60, 1, NULL };
        spawn(swipe, g);
    } else if (!strcmp(k, "hold") && sscanf(v, "%d,%d", &x, &y) == 2) {
        int n2 = 0;
        ms = 800;
        sscanf(v, "%*d,%*d,%d%n", &ms, &n2);
        gesture_t *g = calloc(1, sizeof(*g));
        *g = (gesture_t){ x, y, x, y, ms, 1, NULL };
        spawn(press_hold, g);
    } else if (!strcmp(k, "swipe") && sscanf(v, "%d,%d,%d,%d", &x, &y, &x2, &y2) == 4) {
        int n = 0;
        ms = 250;
        sscanf(v, "%*d,%*d,%*d,%*d,%d%n", &ms, &n);
        gesture_t *g = calloc(1, sizeof(*g));
        *g = (gesture_t){ x, y, x2, y2, ms, 1, NULL };
        spawn(swipe, g);
    } else if (!strcmp(k, "pinch")) {
        gesture_t *g = calloc(1, sizeof(*g));
        g->scale = (float)atof(v);
        spawn(pinch, g);
    } else if (!strcmp(k, "perf")) {
        extern void sim_display_perf(void);
        sim_display_perf();
        return true;
    } else if (!strcmp(k, "speed")) {
        g_sim.board_speed = strcmp(v, "fast") != 0;
    } else if (!strcmp(k, "cpu")) {
        g_sim.cpu_scale = (float)atof(v) < 1 ? 1 : (float)atof(v);
    } else if (!strcmp(k, "time") && sscanf(v, "%d:%d", &x, &y) == 2) {
        /* The device's local time of day: shift the offset by the difference. */
        time_t t = sim_wall_time();
        struct tm lt;
        localtime_r(&t, &lt);
        long have = lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec, want = x * 3600 + y * 60;
        long d = want - have;
        if (d > 43200) d -= 86400;
        if (d < -43200) d += 86400;
        g_sim.rtc_offset_s += d;
    } else if (!strcmp(k, "timeoffset")) {
        g_sim.rtc_offset_s = atoll(v);
    } else if (!strcmp(k, "rtc")) {
        g_sim.rtc_synced = true;
    } else if (!strcmp(k, "wifi")) {
        g_sim.wifi_radio = on(v);
        muse_wifi_apply();
    } else if (!strcmp(k, "net")) {
        g_sim.net_online = on(v);
    } else if (!strcmp(k, "wifiloc")) {
        g_sim_wifiloc_real = !strcmp(v, "real");
    } else if (!strcmp(k, "sd")) {
        g_sim.sd_inserted = on(v);
    } else if (!strcmp(k, "sddir")) {
        sim_lock();
        snprintf(g_sim.sd_dir, sizeof(g_sim.sd_dir), "%s", v);
        sim_unlock();
    } else if (!strcmp(k, "gps")) {
        g_sim.gps_mode = !strcmp(v, "fix") ? SIM_GPS_FIX : !strcmp(v, "nofix") ? SIM_GPS_NOFIX
                         : !strcmp(v, "replay") ? SIM_GPS_REPLAY : SIM_GPS_NONE;
    } else if (!strcmp(k, "pos") && sscanf(v, "%lf,%lf", &a, &b) == 2) {
        g_sim.gps_lat = a;
        g_sim.gps_lon = b;
    } else if (!strcmp(k, "acc")) {
        g_sim.gps_acc_m = (float)atof(v);
    } else if (!strcmp(k, "gspeed")) {
        g_sim.gps_speed_mps = (float)atof(v);
    } else if (!strcmp(k, "course")) {
        g_sim.gps_course_deg = (float)atof(v);
    } else if (!strcmp(k, "baud")) {
        g_sim.gps_baud = atoi(v);
    } else if (!strcmp(k, "replay")) {
        if (sim_gps_load_replay(v) && g_sim.gps_mode != SIM_GPS_REPLAY) g_sim.gps_mode = SIM_GPS_REPLAY;
    } else if (!strcmp(k, "replayspeed")) {
        g_sim.gps_replay_speed = (float)atof(v);
    } else if (!strcmp(k, "path")) {
        /* A finger through x,y;x,y;... at ~600 px/s (as >path= does on the bench input). */
        gesture_t *g = calloc(1, sizeof(*g));
        char *copy = strdup(v);
        g->path = copy;
        spawn(path_move, g);
    } else if (!strcmp(k, "replayrate")) {
        g_sim.gps_replay_rate = (float)atof(v);
    } else if (!strcmp(k, "replayloop")) {
        g_sim.gps_replay_loop = on(v);
    } else if (!strcmp(k, "replayseek")) {
        g_sim.gps_replay_pos = atoi(v);
    } else if (!strcmp(k, "replydelay")) {
        g_sim.agent_delay_ms = atoi(v);
    } else if (!strncmp(k, "ble", 3) && (!k[3] || k[3] == '.')) {
        /* The virtual phone on Link's GATT server (sim_ble.m), with --no-ble. */
        bool sim_ble_console(const char *key, const char *v, char *res, size_t cap);
        char full[64], res[160] = "";
        snprintf(full, sizeof(full), "sim.%s", k);
        if (!sim_ble_console(full, v, res, sizeof(res))) snprintf(res, sizeof(res), "unknown %s (sim.help)", k);
        if (res[0]) {
            printf("@sim error: %s\n", res);
            fflush(stdout);
            return true;
        }
    } else if (!strcmp(k, "airplay")) {
        sim_airplay_cmd(v);
    } else if (!strcmp(k, "agent")) {
        g_sim.agent_online = on(v);
    } else if (!strcmp(k, "reply")) {
        sim_lock();
        snprintf(g_sim.agent_reply, sizeof(g_sim.agent_reply), "%s", v);
        sim_unlock();
    } else if (!strcmp(k, "calibrate") && sscanf(v, "%lf,%lf", &a, &b) == 2) {
        sim_heap_calibrate((size_t)(a * 1024), (size_t)(b * 1024));
    } else if (!strcmp(k, "largest")) {
        sim_heap_set_largest((size_t)atol(v));
    } else if (!strcmp(k, "power")) {
        if (g_sim.powered_off && on(v)) sim_main_power_on();
    } else if (!strcmp(k, "scale")) {
        sim_main_set_scale(!strcmp(v, "actual") ? 1 : atoi(v) == 2 ? 2 : 0);
    } else if (!strcmp(k, "winshot")) {
        /* The window and the panel as the app draws them (its own views, not the Mac's screen). */
        void sim_window_png(const char *path);
        void sim_panel_png(const char *path);
        char p2[1100];
        snprintf(p2, sizeof(p2), "%.*s-panel.png", (int)(strlen(v) > 4 ? strlen(v) - 4 : strlen(v)), v);
        sim_window_png(v);
        sim_panel_png(p2);
    } else if (!strcmp(k, "panel")) {
        sim_panel_open();
    } else {
        printf("@sim error: unknown %s (sim.help)\n", k);
        fflush(stdout);
        return true;
    }
    printf("@sim ok %s%s%s\n", k, *v ? "=" : "", v);
    fflush(stdout);
    sim_panel_refresh();
    return true;
}

/* One line from stdin or a script. */
static void run_line(const char *line)
{
    if (sim_command(line)) return;
    sim_console_inject(line);
    sim_console_inject("\n");
}

static void *stdin_task(void *arg)
{
    (void)arg;
    pthread_setname_np("stdin");
    char line[8192];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;
        run_line(line);
    }
    if (g_sim.headless && g_sim_stdin_quits) {
        /* Piped commands: done once they've had time to act. */
        sim_sleep_us(300000);
        g_sim.quit = true;
    }
    return NULL;
}

void sim_console_start(void)
{
    pthread_t th;
    pthread_create(&th, NULL, stdin_task, NULL);
    pthread_detach(th);
}

typedef struct {
    char path[1024];
} script_t;

static void *script_task(void *arg)
{
    script_t *s = arg;
    pthread_setname_np("script");
    FILE *f = fopen(s->path, "r");
    if (!f) {
        ESP_LOGE(TAG, "script %s: %s", s->path, strerror(errno));
        free(s);
        return NULL;
    }
    char line[8192];
    while (fgets(line, sizeof(line), f) && !g_sim.quit) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#') continue;
        run_line(p);
    }
    fclose(f);
    free(s);
    return NULL;
}

void sim_script_run(const char *path)
{
    script_t *s = calloc(1, sizeof(*s));
    snprintf(s->path, sizeof(s->path), "%s", path);
    spawn(script_task, s);
}

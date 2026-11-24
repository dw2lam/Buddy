/*
 * Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator: shared state.
 *
 * g_sim is the emulated hardware's front panel: the control panel window,
 * stdin "sim." commands and scripted runs write it; the chip models
 * (sim_hw.c, sim_gps.c, sim_audio.c, sim_sd in sim_fs.c, sim_net.c) read it.
 * Scalars are read without locks (one writer at a time, torn reads harmless);
 * strings go through sim_lock().
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SIM_W 466
#define SIM_H 466
#define SIM_PANEL_DIAG_IN 1.75   /* the visible circle's diameter on the board, inches (~44.5 mm) */
#define SIM_MAX_APS 12

typedef struct {
    char ssid[33];
    int rssi;
    bool secure;
    uint8_t bssid[6];
    int channel;
} sim_ap_t;

typedef enum { SIM_GPS_NONE, SIM_GPS_NOFIX, SIM_GPS_FIX, SIM_GPS_REPLAY } sim_gps_mode_t;

typedef struct {
    /* ---- AXP2101: battery and USB ---- */
    volatile int battery_pct;      /* 0..100 */
    volatile bool battery_present;
    volatile float batt_rate;   /* how many times faster the cell charges and drains */
    volatile bool usb;             /* VBUS present */
    volatile bool charge_enabled;  /* charging while on USB until full */
    volatile bool powered_off;     /* the firmware wrote REG10 bit0 */

    /* ---- buttons ---- */
    volatile bool boot_held;       /* BOOT (GPIO0): talk */
    volatile bool pwr_held;        /* PWR, through the PMU's key latch */
    volatile bool case_held[3];    /* the case's A, B, C (header IO16/17/18) */

    /* ---- QMI8658 ---- */
    volatile float tilt_x_deg, tilt_y_deg;   /* the panel's tilt sliders */
    volatile int64_t shake_until_us;         /* jolting until then */
    volatile int64_t nudge_until_us;         /* a gentle pick-up (wake on motion) */

    /* ---- audio ---- */
    volatile float mic_level;      /* 0..1, what the mic hears */
    volatile bool speaker_out;     /* play the speaker on the Mac (off: muted, metered only) */
    volatile float speaker_level;  /* last write's level, 0..1 */
    volatile int volume;           /* the codec's volume (firmware) */

    /* ---- panel ---- */
    volatile int brightness;       /* 0..255 (CO5300 0x51) */
    volatile bool panel_sleep;     /* SLPIN */
    volatile bool display_paused;  /* LVGL stopped, touch in deep sleep */
    volatile bool board_speed;     /* throttle flushes to the QSPI link */
    volatile float cpu_scale;      /* LVGL drawing slowed by this (1 = Mac speed) */
    volatile float fps;            /* frames flushed per second */
    volatile float frame_ms;       /* last frame: render + transfer */

    /* ---- RTC ---- */
    volatile int64_t rtc_offset_s; /* added to the Mac's clock once synced */
    volatile bool rtc_synced;

    /* ---- Wi-Fi ---- */
    volatile bool wifi_radio;      /* the AP is there (panel: Wi-Fi in range) */
    volatile bool net_online;      /* traffic reaches the internet */
    sim_ap_t aps[SIM_MAX_APS];
    volatile int n_aps;
    char home_ssid[33];            /* the network the panel says is "home" */

    /* ---- microSD ---- */
    volatile bool sd_inserted;
    char sd_dir[1024];

    /* ---- GPS on UART1 ---- */
    volatile sim_gps_mode_t gps_mode;
    volatile double gps_lat, gps_lon;
    volatile float gps_acc_m, gps_speed_mps, gps_course_deg;
    volatile int gps_baud;         /* the module's rate */
    volatile int gps_sats;
    char gps_replay[1024];         /* a points or NMEA file */
    volatile int gps_replay_pos, gps_replay_len;
    volatile bool gps_replay_loop;
    volatile float gps_replay_rate; /* points per second (1 Hz like a module) */
    volatile float gps_replay_speed; /* m/s along the route (0: one point a second) */
    volatile double gps_replay_dist; /* metres along it so far */

    /* ---- memory (sim_heap.c) ---- */
    volatile bool heap_calibrated;

    /* ---- Hatch stand-in ---- */
    volatile bool agent_online;
    char agent_reply[512];
    volatile int agent_delay_ms;   /* note sent to reply (default 1800) */

    /* ---- misc ---- */
    volatile bool headless;
    volatile bool quit;
    char state_dir[1024];
} sim_state_t;

extern sim_state_t g_sim;

void sim_lock(void);
void sim_unlock(void);

/* ---- time (sim_esp.c) ---- */
int64_t sim_uptime_us(void);
void sim_sleep_us(int64_t us);
time_t sim_wall_time(void);   /* the device's RTC as the firmware sees it */

/* ---- heap (sim_heap.c) ---- */
void *sim_heap_charge(size_t bytes, uint32_t caps, const char *what);
void sim_heap_uncharge(void *charge);
typedef struct {
    size_t int_total, int_free, int_min, int_largest;
    size_t psram_total, psram_free, psram_min, psram_largest;
    size_t reserved_int, reserved_psram;
    unsigned fails_int, fails_psram;
    size_t lv_small_bytes, lv_small_n;   /* LVGL blocks under 512 B, at 64-bit size (cumulative) */
} sim_heap_stats_t;
void sim_heap_stats(sim_heap_stats_t *out);
void sim_heap_configure(size_t int_total, size_t psram_total, size_t int_largest);
void sim_heap_calibrate(size_t int_free_target, size_t psram_free_target);
void sim_heap_set_largest(size_t int_largest);

/* ---- tasks (sim_rtos.c) ---- */
int sim_task_list(char *out, size_t cap);

/* ---- display (sim_display.c) ---- */
/* The panel's memory (GRAM), RGB565 as the CO5300 holds it, plus a lock. */
const uint16_t *sim_display_gram(void);
void sim_display_gram_lock(void);
void sim_display_gram_unlock(void);
uint32_t sim_display_frame_count(void);   /* changes when the GRAM does */
/* The screen as you'd see it: brightness and sleep applied, black outside the circle. RGBA8888. */
void sim_display_compose(uint8_t *rgba, bool mask_circle);
bool sim_display_shot(const char *png_path);
void sim_display_start_lvgl(void);
/* Touch (CST9217, single finger) from the window, and a two-finger pinch. */
void sim_touch_set(bool down, int x, int y);
void sim_touch_pinch(bool active, float scale);
/* The Mac keyboard into the text field on screen, if there is one. */
enum { SIM_KEY_TEXT, SIM_KEY_BACKSPACE, SIM_KEY_DELETE, SIM_KEY_LEFT, SIM_KEY_RIGHT, SIM_KEY_RETURN };
bool sim_text_field_open(void);
bool sim_text_key(int key, const char *utf8);   /* true if a field took it */

/* ---- console (sim_console.c) ---- */
void sim_console_start(void);
bool sim_command(const char *line);   /* a "sim." / "shot:" line; false if not one */
void sim_console_inject(const char *text);   /* as if typed on the serial console */
void sim_script_run(const char *path);

/* ---- GPS (sim_gps.c) ---- */
bool sim_gps_load_replay(const char *path);
void sim_gps_status(char *out, size_t cap);
int sim_gps_points(double *lat, double *lon, int max);

/* ---- AirPlay (sim_services.c): a pretend sender ---- */
void sim_airplay_cmd(const char *v);

/* ---- Wi-Fi (sim_services.c) ---- */
void sim_wifi_set_aps_default(void);
void sim_wifi_add_ap(const char *ssid, bool remember);
void sim_wifi_tick(void);
const char *sim_wifi_state_name(void);

/* ---- board (sim_board175.c) ---- */
void sim_board_power_key(bool down);
void sim_board_boot_key(bool down);
/* The case's buttons A, B, C (0..2): switching to 3V3, so pressed reads high. */
void sim_board_case_button(int i, bool down);
void sim_board_sleep_ms(int ms);

/* ---- front end (sim_main.m / sim_panel.m) ---- */
void sim_panel_open(void);
void sim_panel_refresh(void);
void sim_main_set_scale(int mode);   /* 0 = 1x, 1 = actual size, 2 = 2x */

/* ---- PNG (sim_png.c) ---- */
bool sim_png_write(const char *path, const uint8_t *rgba, int w, int h);

#ifdef __cplusplus
}
#endif

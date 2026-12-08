#include "buddy_gps.h"

#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

static const char *TAG = "buddy_gps";

static buddy_gps_config_t s_cfg;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static buddy_gps_fix_t s_fix;
static bool s_heard;
static int64_t s_fix_us, s_rmc_us;
static uint32_t s_rmc_seq;
static uint32_t s_good, s_bad;

static buddy_nmea_t s_parser;
static buddy_gps_fix_t s_work;
static int s_baud;
static bool s_started;   /* the UART is ours: only then is anything sent */
static volatile int64_t s_echo_until;   /* buddy_gps_echo: raw sentences to the console until then */
/* buddy_gps_set_led: the module's time-pulse light. -1 leaves the module's own (blinks once it has the time). */
static volatile int s_led_period = -1, s_led_on;
static volatile bool s_led_dirty;

static void take(const uint8_t *buf, int n)
{
    for (int i = 0; i < n; i++) {
        if (buddy_nmea_feed(&s_parser, (char)buf[i], &s_work)) {
            portENTER_CRITICAL(&s_mux);
            s_fix = s_work;
            s_heard = true;
            int64_t now = esp_timer_get_time();
            if (s_work.valid) {
                s_fix_us = now;
            }
            if (s_work.rmc_seq != s_rmc_seq) {
                s_rmc_seq = s_work.rmc_seq;
                s_rmc_us = now;
            }
            portEXIT_CRITICAL(&s_mux);
        }
    }
    portENTER_CRITICAL(&s_mux);
    s_good = s_parser.good;
    s_bad = s_parser.bad;
    portEXIT_CRITICAL(&s_mux);
}

void buddy_gps_inject(const char *nmea)
{
    take((const uint8_t *)nmea, (int)strlen(nmea));
}

static void ubx_valset(const uint32_t *keys, const uint32_t *vals, const uint8_t *sizes, int n);
static void apply_led(void);

static void gps_task(void *arg)
{
    (void)arg;
    /* Modules ship at different rates, and few datasheets are public. */
    static const int RATES[] = { 115200, 38400, 9600, 57600 };
    uint8_t buf[128];
    int rate = 0;
    int64_t tried = esp_timer_get_time();
    for (;;) {
        int n = uart_read_bytes(s_cfg.uart, buf, sizeof(buf), pdMS_TO_TICKS(200));
        if (n > 0 && s_echo_until && esp_timer_get_time() < s_echo_until) {
            fwrite(buf, 1, (size_t)n, stdout);
            fflush(stdout);
        }
        take(buf, n);
        /* The light's setting lives in the module's RAM, which a power cycle
         * clears (on battery it may lose power): send it again now and then. */
        static int64_t led_sent;
        int64_t now = esp_timer_get_time();
        if (s_heard && s_led_period >= 0 && s_cfg.tx_gpio >= 0 && (s_led_dirty || now - led_sent > 30000000)) {
            s_led_dirty = false;
            led_sent = now;
            apply_led();
        }
        if (!s_cfg.baud && !s_heard && esp_timer_get_time() - tried > 2500000) {
            rate = (rate + 1) % (int)(sizeof(RATES) / sizeof(RATES[0]));
            s_baud = RATES[rate];
            uart_set_baudrate(s_cfg.uart, (uint32_t)s_baud);
            tried = esp_timer_get_time();
        }
    }
}

esp_err_t buddy_gps_start(const buddy_gps_config_t *config)
{
    s_cfg = *config;
    s_baud = config->baud ? config->baud : 115200;
    buddy_nmea_init(&s_parser);
    const uart_config_t uart = {
        .baud_rate = s_baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_LOGI(TAG, "starting on UART%d", config->uart);
    ESP_RETURN_ON_ERROR(uart_driver_install(config->uart, 1024, 0, 0, NULL, 0), TAG, "uart");
    ESP_RETURN_ON_ERROR(uart_param_config(config->uart, &uart), TAG, "uart config");
    ESP_RETURN_ON_ERROR(uart_set_pin(config->uart, config->tx_gpio, config->rx_gpio, UART_PIN_NO_CHANGE,
                                     UART_PIN_NO_CHANGE), TAG, "uart pins");
    BaseType_t ok = config->stack_in_psram
        ? xTaskCreateWithCaps(gps_task, "buddy_gps", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : xTaskCreate(gps_task, "buddy_gps", 3072, NULL, 3, NULL);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;
    s_started = true;
    ESP_LOGI(TAG, "listening on UART%d (RX %d, TX %d) at %s", config->uart, config->rx_gpio, config->tx_gpio,
             config->baud ? "a set rate" : "the rate it's heard at");
    return ESP_OK;
}

void buddy_gps_echo(int seconds)
{
    s_echo_until = seconds > 0 ? esp_timer_get_time() + (int64_t)seconds * 1000000 : 0;
}

static bool s_mock;
static double s_mock_lat, s_mock_lon;

void buddy_gps_set_mock(bool on, double lat, double lon)
{
    portENTER_CRITICAL(&s_mux);
    s_mock = on;
    s_mock_lat = lat;
    s_mock_lon = lon;
    portEXIT_CRITICAL(&s_mux);
}

void buddy_gps_status(buddy_gps_status_t *out)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    if (s_mock && !s_fix.valid) {
        /* Standing still at the mock point, with a good fix. */
        memset(out, 0, sizeof(*out));
        out->fix.valid = true;
        out->fix.lat = s_mock_lat;
        out->fix.lon = s_mock_lon;
        out->fix.hdop = 0.9f;
        out->fix.sats = 9;
        out->fix.sky_view = out->fix.sky_heard = 12;
        out->fix.sky_best = 40;
        out->fix.rmc_ms = -1;
        out->heard = true;
        out->baud = s_baud;
        out->speed_age_ms = UINT32_MAX;
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    out->fix = s_fix;
    out->heard = s_heard;
    out->good = s_good;
    out->bad = s_bad;
    out->baud = s_baud;
    out->fix_age_ms = s_fix_us ? (uint32_t)((now - s_fix_us) / 1000) : UINT32_MAX;
    out->speed_age_ms = s_rmc_us ? (uint32_t)((now - s_rmc_us) / 1000) : UINT32_MAX;
    portEXIT_CRITICAL(&s_mux);
}

/* UBX-CFG-VALSET to the RAM layer: (key, value, size) items. */
static void ubx_valset(const uint32_t *keys, const uint32_t *vals, const uint8_t *sizes, int n)
{
    uint8_t m[8 + 4 + 8 * 8];
    int len = 4;
    m[6] = 0x00; m[7] = 0x01; m[8] = 0x00; m[9] = 0x00;   /* version 0, RAM, reserved */
    for (int i = 0; i < n; i++) {
        for (int b = 0; b < 4; b++) m[6 + len++] = (uint8_t)(keys[i] >> (8 * b));
        for (int b = 0; b < sizes[i]; b++) m[6 + len++] = (uint8_t)(vals[i] >> (8 * b));
    }
    m[0] = 0xb5; m[1] = 0x62; m[2] = 0x06; m[3] = 0x8a;
    m[4] = (uint8_t)len; m[5] = (uint8_t)(len >> 8);
    uint8_t a = 0, b = 0;
    for (int i = 2; i < 6 + len; i++) {
        a = (uint8_t)(a + m[i]);
        b = (uint8_t)(b + a);
    }
    m[6 + len] = a;
    m[7 + len] = b;
    uart_write_bytes(s_cfg.uart, m, 8 + len);
}

/* CFG-TP (u-blox M10) keys for TIMEPULSE, which the BE-220's blue light is on. */
#define TP_PULSE_DEF 0x20050023u      /* E1: 0 = period */
#define TP_LENGTH_DEF 0x20050030u     /* E1: 1 = length in us */
#define TP_PERIOD 0x40050002u         /* U4 us, before the time is known */
#define TP_PERIOD_LOCK 0x40050003u    /* U4 us, once it is */
#define TP_LEN 0x40050004u            /* U4 us */
#define TP_LEN_LOCK 0x40050005u       /* U4 us */
#define TP_ENA 0x10050007u            /* L */

static void apply_led(void)
{
    int period = s_led_period, on = s_led_on;
    if (on <= 0) {
        const uint32_t keys[] = { TP_ENA };
        const uint32_t vals[] = { 0 };
        const uint8_t sizes[] = { 1 };
        ubx_valset(keys, vals, sizes, 1);
        return;
    }
    if (period < 2) period = 1000;
    uint32_t p_us = (uint32_t)period * 1000u;
    uint32_t len_us = on >= period ? p_us - 1000u : (uint32_t)on * 1000u;   /* "solid": off 1 ms a period */
    /* The same pulse whether or not the module knows the time yet. */
    const uint32_t keys[] = { TP_ENA, TP_PULSE_DEF, TP_LENGTH_DEF, TP_PERIOD, TP_PERIOD_LOCK, TP_LEN, TP_LEN_LOCK };
    const uint32_t vals[] = { 1, 0, 1, p_us, p_us, len_us, len_us };
    const uint8_t sizes[] = { 1, 1, 1, 4, 4, 4, 4 };
    ubx_valset(keys, vals, sizes, 7);
}

void buddy_gps_valset(uint32_t key, uint32_t value, int size)
{
    if (!s_started || s_cfg.tx_gpio < 0) return;
    const uint8_t sz = (uint8_t)(size == 2 || size == 4 ? size : 1);
    ubx_valset(&key, &value, &sz, 1);
}

void buddy_gps_set_led(int period_ms, int on_ms)
{
    s_led_period = period_ms < 0 ? 0 : period_ms;
    s_led_on = on_ms;
    s_led_dirty = true;   /* the GPS task sends it (it owns the UART) */
}

int buddy_gps_set_rate(int hz)
{
    bool heard;
    portENTER_CRITICAL(&s_mux);
    heard = s_heard;
    portEXIT_CRITICAL(&s_mux);
    if (!s_started || s_cfg.tx_gpio < 0 || !heard) return 0;
    if (hz < 1) hz = 1;
    if (hz > 10) hz = 10;
    if (hz > 5 && s_baud < 38400) hz = 5;
    /* CFG-RATE-MEAS (ms); CFG-MSGOUT-NMEA_ID_{GSV,GSA,GLL,VTG}_UART1 */
    const uint32_t keys[] = { 0x30210001, 0x209100c5, 0x209100c0, 0x209100ca, 0x209100b1 };
    const uint8_t sizes[] = { 2, 1, 1, 1, 1 };
    uint32_t on = hz == 1;
    const uint32_t vals[] = { (uint32_t)(1000 / hz), on, on, on, on };
    ubx_valset(keys, vals, sizes, 5);
    ESP_LOGI(TAG, "asked for %d fixes a second at %d baud", hz, s_baud);
    return hz;
}

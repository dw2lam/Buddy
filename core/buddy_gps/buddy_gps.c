#include "buddy_gps.h"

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
        take(buf, n);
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

void buddy_gps_status(buddy_gps_status_t *out)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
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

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
static int64_t s_fix_us;
static uint32_t s_good, s_bad;

static buddy_nmea_t s_parser;
static buddy_gps_fix_t s_work;
static int s_baud;

static void take(const uint8_t *buf, int n)
{
    for (int i = 0; i < n; i++) {
        if (buddy_nmea_feed(&s_parser, (char)buf[i], &s_work)) {
            portENTER_CRITICAL(&s_mux);
            s_fix = s_work;
            s_heard = true;
            if (s_work.valid) {
                s_fix_us = esp_timer_get_time();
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
    ESP_RETURN_ON_ERROR(uart_driver_install(config->uart, 1024, 0, 0, NULL, 0), TAG, "uart");
    ESP_RETURN_ON_ERROR(uart_param_config(config->uart, &uart), TAG, "uart config");
    ESP_RETURN_ON_ERROR(uart_set_pin(config->uart, config->tx_gpio, config->rx_gpio, UART_PIN_NO_CHANGE,
                                     UART_PIN_NO_CHANGE), TAG, "uart pins");
    BaseType_t ok = config->stack_in_psram
        ? xTaskCreateWithCaps(gps_task, "buddy_gps", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : xTaskCreate(gps_task, "buddy_gps", 3072, NULL, 3, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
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
    portEXIT_CRITICAL(&s_mux);
}

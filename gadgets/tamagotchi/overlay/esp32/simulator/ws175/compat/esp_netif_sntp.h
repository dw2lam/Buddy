#pragma once
/*
 * SNTP: the simulated RTC reads 1970 + uptime (as the ESP32's does at boot;
 * the board's PCF85063 isn't read by the firmware) until SNTP is started with
 * Wi-Fi up; then, after a short delay, the Mac's clock plus the panel's offset.
 */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef void (*esp_sntp_time_cb_t)(struct timeval *tv);
typedef struct {
    bool smooth_sync, server_from_dhcp, wait_for_sync, start;
    esp_sntp_time_cb_t sync_cb;
    bool renew_servers_after_new_IP;
    int ip_event_to_renew;
    int index_of_first_server;
    int num_of_servers;
    const char *servers[1];
} esp_sntp_config_t;
#define ESP_NETIF_SNTP_DEFAULT_CONFIG(server) { .smooth_sync = false, .server_from_dhcp = false, .wait_for_sync = true, .start = true, .sync_cb = NULL, .renew_servers_after_new_IP = false, .ip_event_to_renew = 0, .index_of_first_server = 0, .num_of_servers = 1, .servers = { server } }
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config);
esp_err_t esp_netif_sntp_start(void);
void esp_netif_sntp_deinit(void);
esp_err_t esp_netif_sntp_sync_wait(uint32_t ticks);
#ifdef __cplusplus
}
#endif

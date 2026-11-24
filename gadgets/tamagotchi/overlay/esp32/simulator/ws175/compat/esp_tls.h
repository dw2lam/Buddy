#pragma once
/*
 * esp_tls over libcurl (sim_tls.c): a raw TLS byte stream, CONNECT_ONLY, through
 * the Mac's network and trust store. Connects only while the simulated Wi-Fi is
 * joined and online, and reads/writes fail once it isn't, as a dropped link
 * would on the board.
 */
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

#define ESP_TLS_ERR_SSL_WANT_READ (-0x6900)
#define ESP_TLS_ERR_SSL_WANT_WRITE (-0x6880)
#define ESP_TLS_ERR_SSL_TIMEOUT (-0x6800)

typedef struct sim_tls esp_tls_t;

typedef struct esp_tls_cfg {
    const char **alpn_protos;
    const unsigned char *cacert_buf;
    unsigned int cacert_bytes;
    bool non_block;
    bool use_global_ca_store;
    int timeout_ms;
    const char *common_name;
    bool skip_common_name;
    esp_err_t (*crt_bundle_attach)(void *conf);
} esp_tls_cfg_t;

esp_tls_t *esp_tls_init(void);
/* 1 connected, -1 failed (no network, DNS, TCP or TLS). */
int esp_tls_conn_new_sync(const char *hostname, int hostlen, int port, const esp_tls_cfg_t *cfg, esp_tls_t *tls);
ssize_t esp_tls_conn_write(esp_tls_t *tls, const void *data, size_t datalen);
ssize_t esp_tls_conn_read(esp_tls_t *tls, void *data, size_t datalen);
int esp_tls_conn_destroy(esp_tls_t *tls);
esp_err_t esp_tls_get_conn_sockfd(esp_tls_t *tls, int *sockfd);
ssize_t esp_tls_get_bytes_avail(esp_tls_t *tls);

#ifdef __cplusplus
}
#endif

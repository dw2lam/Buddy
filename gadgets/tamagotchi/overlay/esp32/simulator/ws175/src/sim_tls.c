/*
 * esp_tls on libcurl: the real Muse chat client (muse_chat_session.cpp) opens a
 * TLS socket to the VM's host, speaks WebSocket and Noise over it itself, and
 * polls it non-blocking once connected. CONNECT_ONLY gives exactly that: curl
 * does DNS, TCP and TLS (the Mac's trust store, as esp_crt_bundle does on the
 * board), then curl_easy_send/recv move raw bytes.
 *
 * Like sim_net.c, nothing goes out unless the simulated Wi-Fi is joined and
 * online, and an open connection fails its next read or write once it isn't,
 * as a dropped link would on the board. Nothing that passes through is logged.
 */
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_tls.h"
#include "muse_wifi.h"
#include "sim.h"

static const char *TAG = "sim_tls";

struct sim_tls {
    CURL *h;
    int fd;
    int timeout_ms;
};

/* Sockets the firmware switched to non-blocking (lwip_fcntl), by fd. */
#define NB_MAX 4096
static volatile bool s_nb[NB_MAX];

static bool online(void)
{
    return muse_wifi_connected() && g_sim.net_online;
}

int sim_lwip_fcntl(int fd, int cmd, int val)
{
    int r = fcntl(fd, cmd, val);
    if (cmd == F_SETFL && r == 0 && fd >= 0 && fd < NB_MAX) s_nb[fd] = (val & O_NONBLOCK) != 0;
    return r;
}

esp_tls_t *esp_tls_init(void)
{
    esp_tls_t *t = calloc(1, sizeof(*t));
    if (t) t->fd = -1;
    return t;
}

int esp_tls_conn_new_sync(const char *hostname, int hostlen, int port, const esp_tls_cfg_t *cfg, esp_tls_t *tls)
{
    if (!tls) return -1;
    if (!online()) {
        ESP_LOGW(TAG, "no network: %.*s", hostlen, hostname);
        errno = ENETUNREACH;
        return -1;
    }
    char url[300];
    snprintf(url, sizeof(url), "https://%.*s:%d/", hostlen, hostname, port);
    tls->h = curl_easy_init();
    if (!tls->h) return -1;
    tls->timeout_ms = cfg && cfg->timeout_ms > 0 ? cfg->timeout_ms : 10000;
    curl_easy_setopt(tls->h, CURLOPT_URL, url);
    curl_easy_setopt(tls->h, CURLOPT_CONNECT_ONLY, 1L);
    curl_easy_setopt(tls->h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(tls->h, CURLOPT_CONNECTTIMEOUT_MS, (long)tls->timeout_ms);
    curl_easy_setopt(tls->h, CURLOPT_SSL_ENABLE_ALPN, 0L);   /* a plain byte stream: an HTTP/1.1 upgrade follows */
    int64_t t0 = sim_uptime_us();
    CURLcode rc = curl_easy_perform(tls->h);
    if (rc != CURLE_OK) {
        ESP_LOGW(TAG, "%.*s:%d: %s", hostlen, hostname, port, curl_easy_strerror(rc));
        curl_easy_cleanup(tls->h);
        tls->h = NULL;
        return -1;
    }
    curl_socket_t s = CURL_SOCKET_BAD;
    curl_easy_getinfo(tls->h, CURLINFO_ACTIVESOCKET, &s);
    tls->fd = (int)s;
    if (tls->fd >= 0 && tls->fd < NB_MAX) s_nb[tls->fd] = false;
    ESP_LOGI(TAG, "TLS to %.*s:%d in %d ms", hostlen, hostname, port, (int)((sim_uptime_us() - t0) / 1000));
    return 1;
}

static bool nonblocking(const esp_tls_t *t)
{
    return t->fd >= 0 && t->fd < NB_MAX && s_nb[t->fd];
}

ssize_t esp_tls_conn_write(esp_tls_t *tls, const void *data, size_t len)
{
    if (!tls || !tls->h) return -1;
    if (!online()) {
        errno = ENETDOWN;
        return -1;
    }
    size_t sent = 0;
    CURLcode rc = curl_easy_send(tls->h, data, len, &sent);
    if (rc == CURLE_AGAIN) {
        if (!nonblocking(tls)) {
            struct pollfd p = { .fd = tls->fd, .events = POLLOUT };
            poll(&p, 1, 50);
        }
        return ESP_TLS_ERR_SSL_WANT_WRITE;
    }
    if (rc != CURLE_OK) {
        ESP_LOGW(TAG, "send: %s", curl_easy_strerror(rc));
        return -1;
    }
    return (ssize_t)sent;
}

ssize_t esp_tls_conn_read(esp_tls_t *tls, void *data, size_t len)
{
    if (!tls || !tls->h) return -1;
    if (!online()) {
        errno = ENETDOWN;
        return -1;
    }
    for (int tries = 0;; tries++) {
        size_t got = 0;
        CURLcode rc = curl_easy_recv(tls->h, data, len, &got);
        if (rc == CURLE_OK) return (ssize_t)got;   /* 0: the peer closed */
        if (rc != CURLE_AGAIN) {
            ESP_LOGW(TAG, "recv: %s", curl_easy_strerror(rc));
            return -1;
        }
        /* Blocking (before the firmware's fcntl): wait a little for data, so
         * its WANT_READ loops don't spin; the callers keep their own deadlines. */
        if (nonblocking(tls) || tries) return ESP_TLS_ERR_SSL_WANT_READ;
        struct pollfd p = { .fd = tls->fd, .events = POLLIN };
        if (poll(&p, 1, 50) <= 0) return ESP_TLS_ERR_SSL_WANT_READ;
    }
}

ssize_t esp_tls_get_bytes_avail(esp_tls_t *tls)
{
    (void)tls;
    return 0;
}

esp_err_t esp_tls_get_conn_sockfd(esp_tls_t *tls, int *sockfd)
{
    if (!tls || !sockfd || tls->fd < 0) return ESP_ERR_INVALID_ARG;
    *sockfd = tls->fd;
    return ESP_OK;
}

int esp_tls_conn_destroy(esp_tls_t *tls)
{
    if (!tls) return -1;
    if (tls->fd >= 0 && tls->fd < NB_MAX) s_nb[tls->fd] = false;
    if (tls->h) curl_easy_cleanup(tls->h);
    free(tls);
    return 0;
}

/*
 * Files to the SD card over Wi-Fi, for what's too big for the serial console
 * (the map packs: hundreds of MB at 4.6 KB/s would take days). Off until the
 * console's sd.serve=1 turns it on with a one-time code, and off again after
 * ten idle minutes or sd.serve=0. scripts/sd_send.py is the other end.
 *
 * One file a connection: "CODE /sdcard/PATH SIZE\n", then SIZE bytes; the
 * reply is "OK SIZE\n" once it's on the card, or "ERR why\n". A file is
 * written as PATH.part and renamed when whole, so a dropped one never looks
 * finished. Only paths under /sdcard/, with no "..".
 */
#include "muse_sdrecv.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "muse_wifi.h"

#define PORT 7767
#define BUF (32 * 1024)
#define IDLE_US (10LL * 60 * 1000000)

static const char *TAG = "sd_recv";
static TaskHandle_t s_task;
static volatile bool s_stop;
static int s_listen = -1;
static char s_token[9];

static bool send_all(int s, const char *msg)
{
    return send(s, msg, strlen(msg), 0) == (int)strlen(msg);
}

static void one_file(int c, uint8_t *buf)
{
    /* The header line. */
    char head[200];
    size_t n = 0;
    while (n < sizeof(head) - 1) {
        int r = recv(c, head + n, 1, 0);
        if (r <= 0) return;
        if (head[n] == '\n') break;
        n++;
    }
    head[n] = '\0';
    char code[16], path[160];
    unsigned long long size;
    if (sscanf(head, "%15s %159s %llu", code, path, &size) != 3 || strcmp(code, s_token)) {
        send_all(c, "ERR code\n");
        ESP_LOGW(TAG, "refused a file: wrong code");
        return;
    }
    if (strncmp(path, "/sdcard/", 8) || strstr(path, "..") || size > 3900000000ULL) {
        send_all(c, "ERR path\n");
        return;
    }
    /* Its folders, then the file as .part. */
    for (char *p = path + 8; (p = strchr(p, '/')); p++) {
        *p = '\0';
        mkdir(path, 0775);
        *p = '/';
    }
    char part[170];
    snprintf(part, sizeof(part), "%s.part", path);
    FILE *f = fopen(part, "wb");
    if (!f) {
        send_all(c, "ERR open\n");
        return;
    }
    int64_t t0 = esp_timer_get_time();
    unsigned long long got = 0;
    size_t fill = 0;
    bool ok = true;
    while (got < size && ok && !s_stop) {
        size_t want = BUF - fill;
        if (want > size - got) want = (size_t)(size - got);
        int r = recv(c, buf + fill, want, 0);
        if (r <= 0) {
            ok = false;
            break;
        }
        fill += (size_t)r;
        got += (size_t)r;
        if (fill == BUF || got == size) {
            ok = fwrite(buf, 1, fill, f) == fill;
            fill = 0;
        }
    }
    ok = fclose(f) == 0 && ok && got == size;
    if (ok) {
        remove(path);
        ok = rename(part, path) == 0;
    }
    if (!ok) remove(part);
    float s = (float)(esp_timer_get_time() - t0) / 1e6f;
    ESP_LOGI(TAG, "%s: %llu bytes in %.1f s (%.0f KB/s)%s", path, got, (double)s, (double)(got / 1024.0 / (s > 0 ? s : 1)),
             ok ? "" : ", FAILED");
    char reply[48];
    snprintf(reply, sizeof(reply), ok ? "OK %llu\n" : "ERR write\n", got);
    send_all(c, reply);
}

static void serve(void *arg)
{
    (void)arg;
    uint8_t *buf = heap_caps_malloc(BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    muse_wifi_keep_awake(true);
    int64_t last = esp_timer_get_time();
    while (buf && !s_stop && esp_timer_get_time() - last < IDLE_US) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s_listen, &rd);
        struct timeval tv = { .tv_sec = 1 };
        if (select(s_listen + 1, &rd, NULL, NULL, &tv) <= 0) continue;
        int c = accept(s_listen, NULL, NULL);
        if (c < 0) continue;
        struct timeval to = { .tv_sec = 15 };
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
        one_file(c, buf);
        close(c);
        last = esp_timer_get_time();
    }
    close(s_listen);
    s_listen = -1;
    heap_caps_free(buf);
    muse_wifi_keep_awake(false);
    ESP_LOGI(TAG, "stopped");
    s_task = NULL;
    vTaskDeleteWithCaps(NULL);
}

bool muse_sdrecv_start(uint16_t *port, char token[9])
{
    if (s_task) {
        *port = PORT;
        memcpy(token, s_token, 9);
        return true;
    }
    if (!muse_wifi_connected()) return false;
    snprintf(s_token, sizeof(s_token), "%08lx", (unsigned long)esp_random());
    s_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s_listen < 0) return false;
    int yes = 1;
    setsockopt(s_listen, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(s_listen, (struct sockaddr *)&a, sizeof(a)) || listen(s_listen, 1)) {
        close(s_listen);
        s_listen = -1;
        return false;
    }
    s_stop = false;
    if (xTaskCreatePinnedToCoreWithCaps(serve, "sd_recv", 6144, NULL, 4, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        close(s_listen);
        s_listen = -1;
        return false;
    }
    *port = PORT;
    memcpy(token, s_token, 9);
    return true;
}

void muse_sdrecv_stop(void)
{
    s_stop = true;
}

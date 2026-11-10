/*
 * A serial GPS module on UART1 (header pins 6/7, GPIO17/18), as a BE-220
 * would be: NMEA GGA + RMC once a second at its own baud rate. The firmware's
 * driver (core/buddy_gps) reads it through uart_read_bytes and finds the rate
 * itself, so a module at 9600 is heard only once the driver tries 9600; at the
 * wrong rate it reads framing garbage, as on the wire.
 *
 * Modes (panel / "sim.gps="):
 *   none     no module fitted (David's board today): reads time out
 *   nofix    fitted, searching: sentences with no fix
 *   fix      a fix at the board's position, with accuracy, speed and course
 *   replay   a route (a "lat lon" or "lat,lon" points file like the host
 *            route dumper's, or an NMEA log, played a line a second): at a
 *            set speed along the line through the points (sim.replayspeed,
 *            m/s, as tools' replay.py does), or one point a second; a fix a
 *            second either way, with course and speed from the movement
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "sim.h"

static const char *TAG = "sim_gps";

#define RING 4096
static uint8_t s_ring[RING];
static int s_head, s_tail;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static bool s_installed;
static int s_uart_baud = 115200;

typedef struct {
    double lat, lon;
    char nmea[200];   /* a raw sentence from an NMEA log, else empty */
} point_t;
static point_t *s_pts;
static int s_npts;

/* ---- UART driver ---- */

esp_err_t uart_driver_install(uart_port_t port, int rx, int tx, int qsize, void *queue, int flags)
{
    (void)rx; (void)tx; (void)qsize; (void)queue; (void)flags;
    if (port == 1) s_installed = true;
    return ESP_OK;
}

esp_err_t uart_driver_delete(uart_port_t port) { if (port == 1) s_installed = false; return ESP_OK; }
bool uart_is_driver_installed(uart_port_t port) { return port == 1 && s_installed; }

esp_err_t uart_param_config(uart_port_t port, const uart_config_t *cfg)
{
    if (port == 1) s_uart_baud = cfg->baud_rate;
    return ESP_OK;
}

esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts)
{
    (void)port; (void)tx; (void)rx; (void)rts; (void)cts;
    return ESP_OK;
}

esp_err_t uart_set_baudrate(uart_port_t port, uint32_t baud)
{
    if (port == 1) s_uart_baud = (int)baud;
    return ESP_OK;
}

esp_err_t uart_get_baudrate(uart_port_t port, uint32_t *baud)
{
    *baud = port == 1 ? (uint32_t)s_uart_baud : 115200;
    return ESP_OK;
}

int uart_read_bytes(uart_port_t port, void *buf, uint32_t len, TickType_t ticks)
{
    if (port != 1) {
        sim_sleep_us((int64_t)ticks * 1000);
        return 0;
    }
    uint8_t *out = buf;
    pthread_mutex_lock(&s_lock);
    if (s_head == s_tail && ticks) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        int64_t ns = ts.tv_nsec + (int64_t)ticks * 1000000;
        ts.tv_sec += ns / 1000000000;
        ts.tv_nsec = ns % 1000000000;
        while (s_head == s_tail && pthread_cond_timedwait(&s_cond, &s_lock, &ts) == 0) {
        }
    }
    uint32_t n = 0;
    while (n < len && s_tail != s_head) {
        out[n++] = s_ring[s_tail];
        s_tail = (s_tail + 1) % RING;
    }
    pthread_mutex_unlock(&s_lock);
    return (int)n;
}

int uart_write_bytes(uart_port_t port, const void *buf, size_t len)
{
    (void)port;
    (void)buf;
    return (int)len;   /* the module ignores what it's sent */
}

esp_err_t uart_flush_input(uart_port_t port)
{
    if (port == 1) {
        pthread_mutex_lock(&s_lock);
        s_tail = s_head;
        pthread_mutex_unlock(&s_lock);
    }
    return ESP_OK;
}

esp_err_t uart_get_buffered_data_len(uart_port_t port, size_t *size)
{
    pthread_mutex_lock(&s_lock);
    *size = port == 1 ? (size_t)((s_head - s_tail + RING) % RING) : 0;
    pthread_mutex_unlock(&s_lock);
    return ESP_OK;
}

/* The module sends; at the wrong rate the UART sees framing noise. */
static void wire(const char *s)
{
    size_t n = strlen(s);
    bool match = g_sim.gps_baud == s_uart_baud;
    pthread_mutex_lock(&s_lock);
    for (size_t i = 0; i < n; i++) {
        uint8_t c = match ? (uint8_t)s[i] : (uint8_t)(arc4random() & 0xFF);
        if (!match && (arc4random() % 3)) continue;   /* fewer bytes than sent, garbled */
        int next = (s_head + 1) % RING;
        if (next == s_tail) break;   /* overrun: dropped, as the driver's buffer would */
        s_ring[s_head] = c;
        s_head = next;
    }
    pthread_cond_broadcast(&s_cond);
    pthread_mutex_unlock(&s_lock);
}

/* ---- NMEA ---- */

static void sentence(char *out, size_t cap, const char *body)
{
    uint8_t sum = 0;
    for (const char *c = body; *c; c++) sum ^= (uint8_t)*c;
    snprintf(out, cap, "$%s*%02X\r\n", body, sum);
}

static void ddmm(double v, bool lat, char *out, size_t cap, char *hemi)
{
    *hemi = lat ? (v < 0 ? 'S' : 'N') : (v < 0 ? 'W' : 'E');
    v = fabs(v);
    int d = (int)v;
    double m = (v - d) * 60.0;
    snprintf(out, cap, lat ? "%02d%08.5f" : "%03d%08.5f", d, m);
}

static void emit(bool fix, double lat, double lon, float speed_mps, float course, float acc_m)
{
    time_t t = time(NULL);   /* the module's own clock: real UTC */
    struct tm u;
    gmtime_r(&t, &u);
    char hms[16], date[8], la[20], lo[20], body[160], s[200];
    char hla = 'N', hlo = 'E';
    snprintf(hms, sizeof(hms), "%02d%02d%02d.00", u.tm_hour, u.tm_min, u.tm_sec);
    snprintf(date, sizeof(date), "%02d%02d%02d", u.tm_mday, u.tm_mon + 1, u.tm_year % 100);
    float hdop = acc_m > 0 ? acc_m / 4.0f : 0.9f;
    int sats = g_sim.gps_sats > 0 ? g_sim.gps_sats : 9;
    if (fix) {
        ddmm(lat, true, la, sizeof(la), &hla);
        ddmm(lon, false, lo, sizeof(lo), &hlo);
        snprintf(body, sizeof(body), "GNGGA,%s,%s,%c,%s,%c,1,%02d,%.1f,%.1f,M,-34.0,M,,", hms, la, hla, lo, hlo, sats,
                 (double)hdop, 120.0);
        sentence(s, sizeof(s), body);
        wire(s);
        snprintf(body, sizeof(body), "GNRMC,%s,A,%s,%c,%s,%c,%.2f,%.1f,%s,,,A", hms, la, hla, lo, hlo,
                 (double)(speed_mps / 0.514444f), (double)course, date);
    } else {
        snprintf(body, sizeof(body), "GNGGA,%s,,,,,0,%02d,99.9,,M,,M,,", hms, sats / 3);
        sentence(s, sizeof(s), body);
        wire(s);
        snprintf(body, sizeof(body), "GNRMC,%s,V,,,,,,,%s,,,N", hms, date);
    }
    sentence(s, sizeof(s), body);
    wire(s);
}

static double rad(double d) { return d * M_PI / 180; }

static double dist_m(double la1, double lo1, double la2, double lo2)
{
    double dla = rad(la2 - la1), dlo = rad(lo2 - lo1);
    double a = sin(dla / 2) * sin(dla / 2) + cos(rad(la1)) * cos(rad(la2)) * sin(dlo / 2) * sin(dlo / 2);
    return 6371000 * 2 * atan2(sqrt(a), sqrt(1 - a));
}

static double bearing(double la1, double lo1, double la2, double lo2)
{
    double y = sin(rad(lo2 - lo1)) * cos(rad(la2));
    double x = cos(rad(la1)) * sin(rad(la2)) - sin(rad(la1)) * cos(rad(la2)) * cos(rad(lo2 - lo1));
    double b = atan2(y, x) * 180 / M_PI;
    return b < 0 ? b + 360 : b;
}

bool sim_gps_load_replay(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        ESP_LOGW(TAG, "can't open %s", path);
        return false;
    }
    point_t *pts = NULL;
    int n = 0, cap = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        point_t p = { 0 };
        if (line[0] == '$') {
            line[strcspn(line, "\r\n")] = '\0';
            snprintf(p.nmea, sizeof(p.nmea), "%s\r\n", line);
        } else {
            char *s = line;
            while (*s == ' ' || *s == '\t') s++;
            if (*s == '#' || !*s || *s == '\n') continue;
            for (char *c = s; *c; c++) if (*c == ',' || *c == ';') *c = ' ';
            if (sscanf(s, "%lf %lf", &p.lat, &p.lon) != 2) continue;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 256;
            pts = realloc(pts, sizeof(point_t) * (size_t)cap);
        }
        pts[n++] = p;
    }
    fclose(f);
    if (!n) {
        free(pts);
        ESP_LOGW(TAG, "%s: no points", path);
        return false;
    }
    sim_lock();
    free(s_pts);
    s_pts = pts;
    s_npts = n;
    snprintf(g_sim.gps_replay, sizeof(g_sim.gps_replay), "%s", path);
    g_sim.gps_replay_len = n;
    g_sim.gps_replay_pos = 0;
    g_sim.gps_replay_dist = 0;
    sim_unlock();
    ESP_LOGI(TAG, "replay: %d points from %s", n, path);
    return true;
}

static void *module(void *arg)
{
    (void)arg;
    pthread_setname_np("sim_gps");
    double acc_rate = 0;   /* points carried over, at rates other than 1 Hz */
    for (;;) {
        sim_sleep_us(1000000);
        switch (g_sim.gps_mode) {
        case SIM_GPS_NONE:
            break;
        case SIM_GPS_NOFIX:
            emit(false, 0, 0, 0, 0, 0);
            break;
        case SIM_GPS_FIX:
            emit(true, g_sim.gps_lat, g_sim.gps_lon, g_sim.gps_speed_mps, g_sim.gps_course_deg, g_sim.gps_acc_m);
            break;
        case SIM_GPS_REPLAY: {
            sim_lock();
            int n = s_npts, i = g_sim.gps_replay_pos;
            point_t p = n ? s_pts[i < n ? i : n - 1] : (point_t){ 0 };
            point_t q = n && i > 0 ? s_pts[i - 1 < n ? i - 1 : n - 1] : p;
            sim_unlock();
            if (!n) {
                emit(false, 0, 0, 0, 0, 0);
                break;
            }
            if (p.nmea[0]) {
                wire(p.nmea);
            } else if (g_sim.gps_replay_speed > 0) {
                /* Along the polyline at the set speed. */
                double want = g_sim.gps_replay_dist, cum = 0;
                double la = s_pts[n - 1].lat, lo = s_pts[n - 1].lon, crs = g_sim.gps_course_deg;
                int seg = n - 1;
                for (int k = 1; k < n; k++) {
                    double d = dist_m(s_pts[k - 1].lat, s_pts[k - 1].lon, s_pts[k].lat, s_pts[k].lon);
                    if (cum + d >= want) {
                        double t = d > 0 ? (want - cum) / d : 0;
                        la = s_pts[k - 1].lat + t * (s_pts[k].lat - s_pts[k - 1].lat);
                        lo = s_pts[k - 1].lon + t * (s_pts[k].lon - s_pts[k - 1].lon);
                        if (d > 0.5) crs = bearing(s_pts[k - 1].lat, s_pts[k - 1].lon, s_pts[k].lat, s_pts[k].lon);
                        seg = k;
                        break;
                    }
                    cum += d;
                }
                bool end = seg == n - 1 && want >= cum;
                g_sim.gps_lat = la;
                g_sim.gps_lon = lo;
                g_sim.gps_course_deg = (float)crs;
                g_sim.gps_speed_mps = end ? 0 : g_sim.gps_replay_speed;
                emit(true, la, lo, g_sim.gps_speed_mps, (float)crs, g_sim.gps_acc_m);
                sim_lock();
                g_sim.gps_replay_pos = seg;
                if (end && g_sim.gps_replay_loop) g_sim.gps_replay_dist = 0;
                else if (!end) g_sim.gps_replay_dist += g_sim.gps_replay_speed;
                sim_unlock();
                break;
            } else {
                double d = dist_m(q.lat, q.lon, p.lat, p.lon);
                float course = d > 0.5 ? (float)bearing(q.lat, q.lon, p.lat, p.lon) : g_sim.gps_course_deg;
                g_sim.gps_lat = p.lat;
                g_sim.gps_lon = p.lon;
                g_sim.gps_speed_mps = (float)d * (g_sim.gps_replay_rate > 0 ? g_sim.gps_replay_rate : 1);
                g_sim.gps_course_deg = course;
                emit(true, p.lat, p.lon, g_sim.gps_speed_mps, course, g_sim.gps_acc_m);
            }
            acc_rate += g_sim.gps_replay_rate > 0 ? g_sim.gps_replay_rate : 1;
            int step = (int)acc_rate;
            acc_rate -= step;
            sim_lock();
            int next = g_sim.gps_replay_pos + step;
            if (next >= n) next = g_sim.gps_replay_loop ? 0 : n - 1;
            g_sim.gps_replay_pos = next;
            sim_unlock();
            break;
        }
        }
    }
    return NULL;
}

void sim_gps_init(void)
{
    if (!g_sim.gps_baud) g_sim.gps_baud = 9600;
    pthread_t th;
    pthread_create(&th, NULL, module, NULL);
    pthread_detach(th);
}

void sim_gps_status(char *out, size_t cap)
{
    static const char *const M[] = { "none", "nofix", "fix", "replay" };
    snprintf(out, cap, "gps=%s baud=%d (uart %d) pos=%.6f,%.6f acc=%.0fm speed=%.1fm/s course=%.0f replay=%d/%d %.0fm",
             M[g_sim.gps_mode], g_sim.gps_baud, s_uart_baud, g_sim.gps_lat, g_sim.gps_lon, (double)g_sim.gps_acc_m,
             (double)g_sim.gps_speed_mps, (double)g_sim.gps_course_deg, g_sim.gps_replay_pos, g_sim.gps_replay_len,
             g_sim.gps_replay_dist);
}

/* The loaded route's points, for the panel's map. */
int sim_gps_points(double *lat, double *lon, int max)
{
    sim_lock();
    int n = s_npts < max ? s_npts : max, k = 0;
    for (int i = 0; i < n; i++) {
        if (s_pts[i].nmea[0]) continue;
        lat[k] = s_pts[i].lat;
        lon[k] = s_pts[i].lon;
        k++;
    }
    sim_unlock();
    return k;
}

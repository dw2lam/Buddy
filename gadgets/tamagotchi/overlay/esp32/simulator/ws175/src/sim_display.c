/*
 * The CO5300 panel and its link, LVGL's task, and the CST9217 touch.
 *
 * LVGL is set up as the board's display_start() leaves it (board_waveshare_
 * s3_175c.c + muse_lcd_bands.c + esp_lvgl_adapter): 466x466 RGB565_SWAPPED,
 * partial rendering into two 118-line bands in PSRAM (110 KB each), the CO5300
 * even-area rounding, and a worker task that runs lv_timer_handler under the
 * display lock, sleeping 1..15 ms between calls. Flushed bands land in the
 * panel's memory (GRAM); the window shows the GRAM at the panel's brightness.
 *
 * "Board speed" (default on) paces the flushes like the board's QSPI link at
 * 80 MHz: each band takes ~150 us + 48 us/KB on the wire (a full 466 px screen
 * ~22 ms, as measured), LVGL draws the next band meanwhile into the other
 * buffer, and a band is held until its write won't cross the panel's scan
 * (tearing effect, 16.8 ms refresh), as muse_lcd_bands.c does. Fast mode
 * skips all of it. "CPU x" also slows LVGL's drawing (the S3 at 240 MHz draws
 * far slower than a Mac); 1 = no slowdown.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boards/muse_lcd_bands.h"
#include "muse_scroll.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "lvgl.h"
#include "muse_mem.h"
#include "sim.h"

static const char *TAG = "sim_display";

#define W SIM_W
#define H SIM_H
#define BAND_LINES 118
#define CHUNK_BYTES (W * 8 * 2)
#define TE_PERIOD_US 16800
#define TE_BLANK_US 600
#define WIRE_FIXED_US 150
#define WIRE_NS_PER_KB 48000

static uint16_t s_gram[W * H];
static pthread_mutex_t s_gram_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t s_frames;

static lv_display_t *s_disp;
static SemaphoreHandle_t s_lv_lock;
static TaskHandle_t s_lv_task;
static volatile bool s_paused;
static int64_t s_wire_free_at;
static int64_t s_band_t0;
static volatile bool s_te_paused;

/* fps: frame completion times over the last second */
#define FPS_N 128
static int64_t s_fts[FPS_N];
static int s_fi;
static int64_t s_frame_start;

const uint16_t *sim_display_gram(void) { return s_gram; }
void sim_display_gram_lock(void) { pthread_mutex_lock(&s_gram_lock); }
void sim_display_gram_unlock(void) { pthread_mutex_unlock(&s_gram_lock); }
uint32_t sim_display_frame_count(void) { return s_frames; }

static void frame_done(void)
{
    int64_t now = sim_uptime_us();
    s_fts[s_fi++ % FPS_N] = now;
    int n = 0;
    for (int i = 0; i < FPS_N; i++) n += s_fts[i] && now - s_fts[i] < 1000000;
    g_sim.fps = (float)n;
    if (s_frame_start) g_sim.frame_ms = (float)(now - s_frame_start) / 1000.0f;
    s_frames++;
}

/* ---- the link's timing ---- */

static int64_t wire_us(size_t bytes)
{
    return WIRE_FIXED_US + (int64_t)bytes * WIRE_NS_PER_KB / 1024 / 1000;
}

/* As muse_lcd_bands.c: does a write of rows [y1, y2) from t0 taking w meet a scan? */
static bool te_meets(int64_t t0, int64_t w, int y1, int y2)
{
    const int64_t p = TE_PERIOD_US, scan = TE_PERIOD_US - TE_BLANK_US;
    int64_t fall = t0 / p * p;
    for (int k = -1; k <= 3; k++) {
        int64_t f = fall + k * p;
        int64_t ta = f + scan * y1 / H, tb = f + scan * y2 / H;
        if ((t0 < ta) != (t0 + w < tb)) return true;
    }
    return false;
}

static void te_hold(int y1, int y2, int64_t w)
{
    if (s_te_paused || g_sim.panel_sleep) return;
    for (int tries = 0; tries < 3; tries++) {
        int64_t now = sim_uptime_us();
        int64_t lo = w / 2 + 400, hi = w * 3 / 2 + 400, d = 0;
        while (d < 2 * TE_PERIOD_US && (te_meets(now + d - 300, lo, y1, y2) ||
                                         te_meets(now + d - 300, (lo + hi) / 2, y1, y2) ||
                                         te_meets(now + d - 300, hi, y1, y2))) {
            d += 500;
        }
        if (d == 0 || d >= 2 * TE_PERIOD_US) return;
        sim_sleep_us((d + 999) / 1000 * 1000);
    }
}

/* Waits for the wire, then books a write of `bytes` to rows [y1, y2). */
static void wire_send(int y1, int y2, size_t bytes)
{
    if (!g_sim.board_speed) return;
    int64_t now = sim_uptime_us();
    if (s_wire_free_at > now) sim_sleep_us(s_wire_free_at - now);
    te_hold(y1, y2, wire_us(bytes));
    s_wire_free_at = sim_uptime_us() + wire_us(bytes);
}

/* ---- LVGL's flush ---- */

/* sim.perf: what each frame cost, since it was last asked. */
static uint64_t s_perf_bytes, s_perf_draw_us, s_perf_frame_bytes, s_perf_max_bytes;
static uint32_t s_perf_frames, s_perf_bands;
static int64_t s_perf_t0;

void sim_display_perf(void)
{
    int64_t now = sim_uptime_us();
    double secs = s_perf_t0 ? (double)(now - s_perf_t0) / 1e6 : 0;
    uint32_t f = s_perf_frames ? s_perf_frames : 1;
    printf("@perf frames=%u secs=%.1f fps=%.1f kb_per_frame=%.1f max_kb=%.1f bands_per_frame=%.1f "
           "wire_ms_per_frame=%.2f mac_draw_us_per_frame=%u\n",
           (unsigned)s_perf_frames, secs, secs > 0 ? s_perf_frames / secs : 0, s_perf_bytes / 1024.0 / f,
           s_perf_max_bytes / 1024.0, (double)s_perf_bands / f,
           (double)(s_perf_bands * WIRE_FIXED_US + s_perf_bytes * WIRE_NS_PER_KB / 1024 / 1000) / 1000.0 / f,
           (unsigned)(s_perf_draw_us / f));
    fflush(stdout);
    s_perf_bytes = s_perf_draw_us = s_perf_frame_bytes = s_perf_max_bytes = 0;
    s_perf_frames = s_perf_bands = 0;
    s_perf_t0 = now;
}

static uint8_t *s_mirror[MUSE_LCD_MIRROR_PARTS];   /* muse_lcd_bands_mirror */
static int s_mirror_n, s_mirror_rows;
static size_t s_mirror_stride;

void muse_lcd_bands_mirror(uint8_t *const *parts, int n, int part_rows, size_t stride)
{
    pthread_mutex_lock(&s_gram_lock);
    s_mirror_n = part_rows > 0 && n <= MUSE_LCD_MIRROR_PARTS ? n : 0;
    for (int i = 0; i < s_mirror_n; i++) s_mirror[i] = parts[i];
    s_mirror_rows = part_rows;
    s_mirror_stride = stride;
    pthread_mutex_unlock(&s_gram_lock);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    int64_t now = sim_uptime_us();
    if (s_band_t0 && now > s_band_t0) s_perf_draw_us += (uint64_t)(now - s_band_t0);
    float cpu = g_sim.cpu_scale;
    if (cpu > 1.01f && s_band_t0 && now > s_band_t0) {
        int64_t drew = now - s_band_t0;
        if (drew < 200000) sim_sleep_us((int64_t)(drew * (cpu - 1)));
    }
    int w = a->x2 - a->x1 + 1, h = a->y2 - a->y1 + 1;
    s_perf_bytes += (uint64_t)w * h * 2;
    s_perf_frame_bytes += (uint64_t)w * h * 2;
    s_perf_bands++;
    wire_send(a->y1, a->y2 + 1, (size_t)w * h * 2);
    pthread_mutex_lock(&s_gram_lock);
    for (int y = 0; y < h; y++) {
        const uint8_t *src = px + (size_t)y * w * 2;
        uint16_t *dst = s_gram + (size_t)(a->y1 + y) * W + a->x1;
        for (int x = 0; x < w; x++) dst[x] = (uint16_t)(src[2 * x] << 8 | src[2 * x + 1]);   /* swapped */
        int r = a->y1 + y, part = s_mirror_rows ? r / s_mirror_rows : 0;
        if (part < s_mirror_n)
            memcpy(s_mirror[part] + (size_t)(r - part * s_mirror_rows) * s_mirror_stride + (size_t)a->x1 * 2, src, (size_t)w * 2);
    }
    pthread_mutex_unlock(&s_gram_lock);
    bool last = lv_display_flush_is_last(disp);
    lv_display_flush_ready(disp);
    s_band_t0 = sim_uptime_us();
    if (last) {
        if (s_perf_frame_bytes > s_perf_max_bytes) s_perf_max_bytes = s_perf_frame_bytes;
        s_perf_frame_bytes = 0;
        s_perf_frames++;
        frame_done();
    }
}

static void on_refr_start(lv_event_t *e)
{
    (void)e;
    s_frame_start = s_band_t0 = sim_uptime_us();
}

/* The CO5300 needs even-aligned update windows (board_waveshare_s3_175c.c). */
static void round_area(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

/* ---- the LVGL task (esp_lvgl_adapter's lvgl_worker) ---- */

bool sim_display_lock(int timeout_ms)
{
    return xSemaphoreTakeRecursive(s_lv_lock, timeout_ms < 0 ? portMAX_DELAY : (TickType_t)timeout_ms) == pdTRUE;
}

void sim_display_unlock(void)
{
    xSemaphoreGiveRecursive(s_lv_lock);
}

static void lvgl_worker(void *arg)
{
    (void)arg;
    for (;;) {
        if (s_paused) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        uint32_t ms = 15;
        if (sim_display_lock(-1)) {
            ms = lv_timer_handler();
            sim_display_unlock();
        }
        ms = ms > 15 ? 15 : ms < 1 ? 1 : ms;
        ulTaskNotifyTake(pdTRUE, ms);
    }
}

void sim_display_pause(bool pause)
{
    s_paused = pause;
    g_sim.display_paused = pause;
    if (!pause && s_lv_task) xTaskNotifyGive(s_lv_task);
}

/* ---- touch: one finger from the mouse, two for a pinch ---- */

static pthread_mutex_t s_touch_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_down, s_pinch;
static int s_tx, s_ty;
static float s_pinch_scale = 1;
static int s_px, s_py;   /* the pinch's centre */
static int s_last_count;
static lv_point_t s_last_pts[2];

void sim_touch_set(bool down, int x, int y)
{
    pthread_mutex_lock(&s_touch_lock);
    s_down = down;
    s_tx = x < 0 ? 0 : x >= W ? W - 1 : x;
    s_ty = y < 0 ? 0 : y >= H ? H - 1 : y;
    pthread_mutex_unlock(&s_touch_lock);
}

void sim_touch_pinch(bool active, float scale)
{
    pthread_mutex_lock(&s_touch_lock);
    if (active && !s_pinch) {
        s_px = s_down ? s_tx : W / 2;
        s_py = s_down ? s_ty : H / 2;
    }
    s_pinch = active;
    s_pinch_scale = scale;
    pthread_mutex_unlock(&s_touch_lock);
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    pthread_mutex_lock(&s_touch_lock);
    bool ignore = s_paused || g_sim.powered_off;   /* the CST9217 sleeps with the display */
    lv_indev_touch_data_t t[4];
    memset(t, 0, sizeof(t));
    int n = 0, count = 0;
    uint32_t ts = lv_tick_get();
    lv_point_t primary = { s_tx, s_ty };
    if (!ignore && s_pinch) {
        /* Two fingers either side of the centre, 60 px apart times the scale. */
        int d = (int)(60 * s_pinch_scale);
        lv_point_t a = { s_px - d, s_py }, b = { s_px + d, s_py };
        t[n++] = (lv_indev_touch_data_t){ .id = 0, .point = a, .state = LV_INDEV_STATE_PRESSED, .timestamp = ts };
        t[n++] = (lv_indev_touch_data_t){ .id = 1, .point = b, .state = LV_INDEV_STATE_PRESSED, .timestamp = ts };
        s_last_pts[0] = a;
        s_last_pts[1] = b;
        primary = a;
        count = 2;
    } else if (!ignore && s_down) {
        t[n++] = (lv_indev_touch_data_t){ .id = 0, .point = primary, .state = LV_INDEV_STATE_PRESSED, .timestamp = ts };
        if (s_last_count == 2) {
            t[n++] = (lv_indev_touch_data_t){ .id = 1, .point = s_last_pts[1], .state = LV_INDEV_STATE_RELEASED, .timestamp = ts };
        }
        s_last_pts[0] = primary;
        count = 1;
    } else {
        for (int i = 0; i < s_last_count; i++) {
            t[n++] = (lv_indev_touch_data_t){ .id = (int8_t)i, .point = s_last_pts[i], .state = LV_INDEV_STATE_RELEASED, .timestamp = ts };
        }
        if (s_last_count) primary = s_last_pts[0];
    }
    s_last_count = count;
    pthread_mutex_unlock(&s_touch_lock);
#if LV_USE_GESTURE_RECOGNITION
    if (n) {
        lv_indev_gesture_recognizers_update(indev, t, (uint16_t)n);
        lv_indev_gesture_recognizers_set_data(indev, data);
    }
#endif
    data->point = primary;
    data->state = count ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("MUSE_SIM_DEBUG_TOUCH") != NULL;
    if (dbg && (count || n)) {
        lv_obj_t *so = lv_indev_get_scroll_obj(indev), *act = lv_indev_get_active_obj();
        fprintf(stderr, "@touch %d,%d %s scroll_obj=%p act=%p gesture=%d\n", (int)primary.x, (int)primary.y,
                count ? "down" : "up", (void *)so, (void *)act, (int)lv_indev_get_gesture_dir(indev));
    }
}

/* ---- display_start ---- */

static uint32_t tick_cb(void)
{
    return (uint32_t)(sim_uptime_us() / 1000);
}

lv_display_t *sim_display_start(lv_indev_t **touch)
{
    s_lv_lock = xSemaphoreCreateRecursiveMutex();
    lv_init();
    lv_tick_set_cb(tick_cb);
    s_disp = lv_display_create(W, H);
    if (!s_disp) return NULL;
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    /* The board's buffers: two 118-line bands in PSRAM, two 7 KB internal DMA
     * chunks for the wire, LVGL's two draw threads' 8 KB stacks. */
    size_t band = (size_t)W * BAND_LINES * 2;
    void *b1 = heap_caps_aligned_alloc(64, band, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    void *b2 = heap_caps_aligned_alloc(64, band, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    void *c1 = heap_caps_aligned_alloc(16, CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *c2 = heap_caps_aligned_alloc(16, CHUNK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *draw_stacks = sim_heap_charge(2 * 8192, MALLOC_CAP_INTERNAL, "LVGL draw threads");
    if (!b1 || !b2 || !c1 || !c2 || !draw_stacks) {
        ESP_LOGE(TAG, "no memory for the display's buffers");
        return NULL;
    }
    (void)c1;
    (void)c2;
    lv_display_set_buffers(s_disp, b1, b2, (uint32_t)band, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    lv_display_add_event_cb(s_disp, round_area, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(s_disp, on_refr_start, LV_EVENT_REFR_START, NULL);
    /* The send task (muse_lcd_bands.c) would take 2.5 KB of internal stack. */
    sim_heap_charge(2560 + 360, MALLOC_CAP_INTERNAL, "lcd_send");

    lv_indev_t *tp = lv_indev_create();
    lv_indev_set_type(tp, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(tp, touch_read);
    if (touch) *touch = tp;

    /* The adapter's worker: 8 KB of internal stack, priority MUSE_UI_PRIORITY. */
    if (xTaskCreatePinnedToCore(lvgl_worker, "lvgl", 8192, NULL, MUSE_UI_PRIORITY, &s_lv_task, MUSE_UI_CORE) != pdPASS) {
        ESP_LOGE(TAG, "no room for the LVGL task");
        return NULL;
    }
    ESP_LOGI(TAG, "panel 466x466 CO5300 (simulated), QSPI 80 MHz model, bands of %d lines", BAND_LINES);
    return s_disp;
}

/* ---- the direct path (boards/muse_lcd_bands.h) ---- */

void muse_lcd_bands_set_gap(int x, int y) { (void)x; (void)y; }
void muse_lcd_bands_set_te(int gpio) { (void)gpio; }
void muse_lcd_bands_te_pause(bool paused) { s_te_paused = paused; }
void muse_lcd_bands_te_stats(void)
{
    printf("@te sim refresh %d us (blank %d us), wire %d us + %d us/KB, board speed %s\n", TE_PERIOD_US, TE_BLANK_US,
           WIRE_FIXED_US, WIRE_NS_PER_KB / 1000, g_sim.board_speed ? "on" : "off");
}

void muse_lcd_bands_run(void (*fn)(void *arg), void *arg) { fn(arg); }

void muse_lcd_bands_frame(int x1, int y1, int x2, int y2, int rows, muse_lcd_fill_fn fill, void *arg)
{
    int w = x2 - x1, h = y2 - y1;
    if (w <= 0 || h <= 0) return;
    if (rows < 2) rows = 2;
    while (rows > 2 && (size_t)w * 2 * rows > CHUNK_BYTES) rows -= 2;
    if (!s_frame_start || sim_uptime_us() - s_frame_start > 200000) s_frame_start = sim_uptime_us();
    int64_t t0 = sim_uptime_us();
    wire_send(y1, y2, (size_t)w * h * 2);
    static uint8_t chunk[CHUNK_BYTES * 2] __attribute__((aligned(16)));
    for (int row = 0; row < h; row += rows) {
        int n = h - row < rows ? h - row : rows;
        fill(chunk, w * 2, row, n, arg);
        pthread_mutex_lock(&s_gram_lock);
        for (int y = 0; y < n; y++) {
            const uint8_t *src = chunk + (size_t)y * w * 2;
            uint16_t *dst = s_gram + (size_t)(y1 + row + y) * W + x1;
            for (int x = 0; x < w; x++) dst[x] = (uint16_t)(src[2 * x] << 8 | src[2 * x + 1]);
        }
        pthread_mutex_unlock(&s_gram_lock);
    }
    s_frame_start = t0;
    frame_done();
    s_frame_start = 0;
}

void muse_lcd_bands_send_below_ui(bool below) { (void)below; }
void muse_lcd_bands_set_bus_max(size_t bytes) { (void)bytes; }
size_t muse_lcd_bands_big_pieces(bool on) { (void)on; return 0; }

/* The board's frame stats (scan holds, write times): none here. */
void muse_lcd_bands_take_stats(int64_t *hold_us, int64_t *write_us, int64_t *fill_us, int *frames)
{
    *hold_us = *write_us = *fill_us = 0;
    *frames = 0;
}

void muse_lcd_bands_frames(int n, const int (*rect)[4], int rows, muse_lcd_fill_fn fill, void *const *args)
{
    for (int i = 0; i < n; i++) muse_lcd_bands_frame(rect[i][0], rect[i][1], rect[i][2], rect[i][3], rows, fill, args[i]);
}

/* ---- what you see ---- */

void sim_display_compose(uint8_t *rgba, bool seen)
{
    float k = seen ? (g_sim.panel_sleep || g_sim.powered_off ? 0 : g_sim.brightness / 255.0f) : 1;
    /* AMOLED brightness scales emission; a gamma-ish curve keeps low levels visible. */
    if (seen && k > 0) k = powf(k, 0.6f);
    const float r = W / 2.0f, cx = (W - 1) / 2.0f, cy = (H - 1) / 2.0f;
    pthread_mutex_lock(&s_gram_lock);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint16_t v = s_gram[y * W + x];
            uint8_t *o = rgba + ((size_t)y * W + x) * 4;
            float R = (float)((v >> 11) & 31) * 255 / 31, G = (float)((v >> 5) & 63) * 255 / 63,
                  B = (float)(v & 31) * 255 / 31;
            float dx = x - cx, dy = y - cy, d = sqrtf(dx * dx + dy * dy);
            float a = d <= r - 1 ? 1 : d >= r ? 0 : r - d;
            o[0] = (uint8_t)(R * k * a);
            o[1] = (uint8_t)(G * k * a);
            o[2] = (uint8_t)(B * k * a);
            o[3] = (uint8_t)(255 * a);
        }
    }
    pthread_mutex_unlock(&s_gram_lock);
}

/* "pic:N:PATH": page N's swipe picture (muse_scroll), for tests. */
bool sim_display_pic_shot(int page, const char *path)
{
    uint8_t *rgba = malloc((size_t)W * H * 4);
    if (!rgba) return false;
    bool ok = sim_display_lock(1000);
    for (int y = 0; ok && y < H; y++) {
        const uint16_t *row = muse_scroll_picture_row(page, y);
        if (!row) { ok = false; break; }
        for (int x = 0; x < W; x++) {
            uint16_t c = (uint16_t)(row[x] >> 8 | row[x] << 8);
            uint8_t *o = rgba + ((size_t)y * W + x) * 4;
            o[0] = (uint8_t)((c >> 11) << 3); o[1] = (uint8_t)(((c >> 5) & 63) << 2); o[2] = (uint8_t)((c & 31) << 3); o[3] = 255;
        }
    }
    sim_display_unlock();
    ok = ok && sim_png_write(path, rgba, W, H);
    free(rgba);
    fprintf(stderr, "%s %s\n", ok ? "@pic" : "@pic FAILED", path);
    return ok;
}

bool sim_display_shot(const char *path)
{
    bool seen = false;
    const char *p = path;
    if (!strncmp(p, "seen:", 5)) {
        seen = true;
        p += 5;
    }
    uint8_t *rgba = malloc((size_t)W * H * 4);
    if (!rgba) return false;
    sim_display_compose(rgba, seen);
    /* Outside the circle: black, as the board's glass looks. */
    for (size_t i = 0; i < (size_t)W * H; i++) rgba[i * 4 + 3] = 255;
    bool ok = sim_png_write(p, rgba, W, H);
    free(rgba);
    fprintf(stderr, "%s %s\n", ok ? "@shot" : "@shot FAILED", p);
    return ok;
}

/* ---- The Mac keyboard into the firmware's text fields ----
 * The text field on screen now (the focused one, or else the only visible one),
 * found under the display lock. Return sends READY to the visible keyboard
 * beside it, as its OK key would. */
static lv_obj_t *find_ta(lv_obj_t *o, lv_obj_t **any)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (lv_obj_check_type(o, &lv_textarea_class) && lv_obj_is_visible(o)) {
        if (lv_obj_has_state(o, LV_STATE_FOCUSED)) return o;
        if (!*any) *any = o;
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *f = find_ta(lv_obj_get_child(o, (int32_t)i), any);
        if (f) return f;
    }
    return NULL;
}

static lv_obj_t *text_field(void)
{
    lv_obj_t *any = NULL, *f = NULL;
    lv_obj_t *roots[] = { lv_layer_sys(), lv_layer_top(), lv_screen_active() };
    for (int i = 0; i < 3 && !f; i++) f = find_ta(roots[i], &any);
    return f ? f : any;
}

static void send_ready(lv_obj_t *o, lv_obj_t *ta)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (o != ta && lv_obj_is_visible(o)) lv_obj_send_event(o, LV_EVENT_READY, NULL);
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) send_ready(lv_obj_get_child(o, (int32_t)i), ta);
}

bool sim_text_field_open(void)
{
    if (!sim_display_lock(50)) return false;
    bool open = text_field() != NULL;
    sim_display_unlock();
    return open;
}

bool sim_text_key(int key, const char *utf8)
{
    if (!sim_display_lock(50)) return false;
    lv_obj_t *ta = text_field();
    bool used = ta != NULL;
    if (ta) {
        switch (key) {
        case SIM_KEY_BACKSPACE: lv_textarea_delete_char(ta); break;
        case SIM_KEY_DELETE:    lv_textarea_delete_char_forward(ta); break;
        case SIM_KEY_LEFT:      lv_textarea_cursor_left(ta); break;
        case SIM_KEY_RIGHT:     lv_textarea_cursor_right(ta); break;
        case SIM_KEY_RETURN:    send_ready(lv_obj_get_parent(ta), ta); break;
        default:
            if (utf8 && *utf8) lv_textarea_add_text(ta, utf8);
            else used = false;
        }
    }
    sim_display_unlock();
    return used;
}

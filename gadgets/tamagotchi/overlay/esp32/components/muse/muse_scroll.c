/*
 * Swipes between the main pages (face, Quick Actions, apps, Settings) at the
 * panel's pace, ~60 fps, where LVGL redrawing whole pages manages ~30.
 *
 * Each page is pictured once into PSRAM, in the panel's byte order (by
 * LVGL's own renderer, as a snapshot is). While the tileview scrolls, LVGL's
 * invalidation is off, so it draws nothing; each scroll step instead sends the
 * pictures of the pages in view, offset, straight to the panel
 * (muse_board->draw_frame): one copy a pixel. When the scroll ends LVGL takes
 * over again and redraws the page live.
 *
 * The page's neighbours are pictured ahead while it sits idle (one a tick,
 * after a second and a half), so a swipe starts at once; the page itself is
 * pictured when the swipe starts (it's what's on the screen). Opening an app
 * frees them all: apps need the memory.
 */
#include "muse_scroll.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "muse_board.h"
#include "src/core/lv_refr_private.h"
#include "src/display/lv_display_private.h"
#include "src/draw/lv_draw_private.h"

#define TILES_MAX 4
#define STALE_US (20LL * 1000000)    /* a neighbour's picture is redone after this, idle */
#define IDLE_US 1500000

static const char *TAG = "muse_scroll";

typedef struct {
    lv_obj_t *tile;
    lv_draw_buf_t *buf;
    int64_t at;
} pic_t;

static lv_obj_t *s_tv;
static pic_t s_pic[TILES_MAX];
static int s_n;
static bool s_active;
static int64_t s_idle_since;
static int s_w, s_h;
static int32_t s_sx, s_sy;          /* the scroll, for the frame being sent */
static volatile bool s_paused;      /* an app is open: no pictures */
static int s_frames;
static int64_t s_t0;
static int64_t s_send_us, s_last_end;   /* where a swipe's time goes: sending, and between */
static int64_t s_gap_us;
static lv_timer_t *s_timer;   /* frames back to back while a swipe lasts */

static void send_frame(void);
static void finish(void);
static int32_t s_last_x = -1, s_last_y = -1;
static int64_t s_moved_at;

static void on_frame(lv_timer_t *t)
{
    (void)t;
    /* A swipe that never says it ended (a press lost, a gesture cut short) must
     * never leave LVGL's drawing off: still for 400 ms, or 2 s in all, it's over. */
    int64_t now = esp_timer_get_time();
    int32_t x = lv_obj_get_scroll_x(s_tv), y = lv_obj_get_scroll_y(s_tv);
    if (x != s_last_x || y != s_last_y) {
        s_last_x = x;
        s_last_y = y;
        s_moved_at = now;
    }
    if (now - s_moved_at > 400000 || now - s_t0 > 2000000) {
        ESP_LOGW(TAG, "swipe didn't end: drawing back on");
        finish();
        return;
    }
    send_frame();
}

static pic_t *pic_of(lv_obj_t *tile)
{
    for (int i = 0; i < s_n; i++) {
        if (s_pic[i].tile == tile) return &s_pic[i];
    }
    return NULL;
}

/* A page into its buffer, as lv_snapshot does it. */
static bool picture(pic_t *p)
{
    if (!p->buf) {
        p->buf = lv_draw_buf_create(s_w, s_h, LV_COLOR_FORMAT_RGB565_SWAPPED, LV_STRIDE_AUTO);
        if (!p->buf) return false;
    }
    lv_draw_buf_clear(p->buf, NULL);   /* black: the screen's own colour under every page */
    lv_area_t area;
    lv_obj_get_coords(p->tile, &area);
    lv_layer_t layer;
    lv_layer_init(&layer);
    layer.draw_buf = p->buf;
    layer.buf_area = (lv_area_t){ area.x1, area.y1, area.x1 + s_w - 1, area.y1 + s_h - 1 };
    layer.color_format = LV_COLOR_FORMAT_RGB565_SWAPPED;
    layer._clip_area = layer.buf_area;
    layer.phy_clip_area = layer.buf_area;
    lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_CREATED, &layer);
    lv_display_t *disp = lv_obj_get_display(p->tile), *was = lv_refr_get_disp_refreshing();
    lv_layer_t *head = disp->layer_head;
    disp->layer_head = &layer;
    lv_refr_set_disp_refreshing(disp);
    lv_obj_redraw(&layer, p->tile);
    layer.all_tasks_added = true;
    while (layer.draw_task_head) {
        lv_draw_dispatch_wait_for_request();
        lv_draw_dispatch();
    }
    disp->layer_head = head;
    lv_refr_set_disp_refreshing(was);
    lv_draw_unit_send_event(NULL, LV_EVENT_SCREEN_LOAD_START, &layer);
    lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_DELETED, &layer);
    p->at = esp_timer_get_time();
    return true;
}

static void drop_all(void)
{
    for (int i = 0; i < s_n; i++) {
        if (s_pic[i].buf) lv_draw_buf_destroy(s_pic[i].buf);
        s_pic[i].buf = NULL;
        s_pic[i].at = 0;
    }
}

/* The page under content point (x, y), and that point within it. */
static const uint16_t *page_px(int32_t x, int32_t y, int *ox)
{
    for (int i = 0; i < s_n; i++) {
        lv_obj_t *t = s_pic[i].tile;
        int32_t tx = lv_obj_get_x(t), ty = lv_obj_get_y(t);
        if (x >= tx && x < tx + s_w && y >= ty && y < ty + s_h) {
            if (!s_pic[i].buf) return NULL;
            *ox = x - tx;
            return (const uint16_t *)(s_pic[i].buf->data + (size_t)(y - ty) * s_pic[i].buf->header.stride);
        }
    }
    return NULL;
}

static void fill(uint8_t *dst, int stride, int row, int rows, void *arg)
{
    (void)arg;
    for (int i = 0; i < rows; i++) {
        uint16_t *out = (uint16_t *)(dst + i * stride);
        int32_t cy = s_sy + row + i;
        for (int x = 0; x < s_w;) {
            int ox = 0;
            const uint16_t *src = page_px(s_sx + x, cy, &ox);
            int n = s_w - ox < s_w - x ? s_w - ox : s_w - x;   /* to the page's edge or the screen's */
            if (src) memcpy(out + x, src + ox, (size_t)n * 2);
            else memset(out + x, 0, (size_t)n * 2);
            x += n;
        }
    }
}

static void send_frame(void)
{
    s_sx = lv_obj_get_scroll_x(s_tv);
    s_sy = lv_obj_get_scroll_y(s_tv);
    int64_t t = esp_timer_get_time();
    if (s_frames) s_gap_us += t - s_last_end;
    muse_board->draw_frame(0, 0, s_w, s_h, 8, fill, NULL);
    s_last_end = esp_timer_get_time();
    s_send_us += s_last_end - t;
    s_frames++;
}

static void on_scroll(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_SCROLL_BEGIN) {
        if (s_paused || s_active || !muse_board->draw_frame) return;
        /* The page in view, freshly; its neighbours from ahead, or now. */
        lv_obj_t *cur = lv_tileview_get_tile_active(s_tv);
        int32_t cx = lv_obj_get_x(cur), cy = lv_obj_get_y(cur);
        int64_t t_pic = esp_timer_get_time();
        bool ok = true;
        for (int i = 0; i < s_n && ok; i++) {
            lv_obj_t *t = s_pic[i].tile;
            int32_t dx = lv_obj_get_x(t) - cx, dy = lv_obj_get_y(t) - cy;
            bool near = (dx == 0 && (dy == s_h || dy == -s_h)) || (dy == 0 && (dx == s_w || dx == -s_w));
            /* The page in view only if it's had time to change since it was pictured
             * (the settling after a drag is the same swipe: no picture again). */
            bool stale = !s_pic[i].buf || !s_pic[i].at;
            if ((t == cur && stale) || (near && !s_pic[i].buf)) ok = picture(&s_pic[i]);
        }
        if (!ok) return;   /* short of memory: LVGL draws it, as before */
        ESP_LOGI(TAG, "pictured in %d ms", (int)((esp_timer_get_time() - t_pic) / 1000));
        s_active = true;
        s_frames = 0;
        s_send_us = s_gap_us = 0;
        s_t0 = s_moved_at = esp_timer_get_time();
        s_last_x = s_last_y = -1;
        if (!s_timer) s_timer = lv_timer_create(on_frame, 1, NULL);
        else lv_timer_resume(s_timer);
        lv_display_enable_invalidation(lv_obj_get_display(s_tv), false);
        send_frame();
    } else if (c == LV_EVENT_SCROLL_END) {
        finish();
    }
}

static void finish(void)
{
    {
        if (!s_active) return;
        s_active = false;
        if (s_timer) lv_timer_pause(s_timer);
        int64_t us = esp_timer_get_time() - s_t0;
        ESP_LOGI(TAG, "swipe: %d frames in %d ms (%.0f fps); a frame sent in %d us, %d us between", s_frames,
                 (int)(us / 1000), s_frames * 1e6 / (double)(us ? us : 1), s_frames ? (int)(s_send_us / s_frames) : 0,
                 s_frames > 1 ? (int)(s_gap_us / (s_frames - 1)) : 0);
        lv_display_t *d = lv_obj_get_display(s_tv);
        lv_display_enable_invalidation(d, true);
        lv_obj_invalidate(lv_screen_active());   /* LVGL's again, live */
        s_idle_since = esp_timer_get_time();
    }
}

void muse_scroll_attach(lv_obj_t *tv, lv_obj_t *const *tiles, int n)
{
    s_tv = tv;
    s_w = lv_obj_get_width(lv_screen_active());
    s_h = lv_obj_get_height(lv_screen_active());
    s_n = 0;
    for (int i = 0; i < n && s_n < TILES_MAX; i++) {
        if (tiles[i]) s_pic[s_n++] = (pic_t){ .tile = tiles[i] };
    }
    lv_obj_add_event_cb(tv, on_scroll, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(tv, on_scroll, LV_EVENT_SCROLL_END, NULL);
    s_idle_since = esp_timer_get_time();
    ESP_LOGI(TAG, "%d pages", s_n);
}

bool muse_scroll_active(void) { return s_active; }

void muse_scroll_pause(bool paused)
{
    if (paused == s_paused) return;
    s_paused = paused;
    if (paused) drop_all();   /* the app gets the memory */
    s_idle_since = esp_timer_get_time();
}

void muse_scroll_tick(void)
{
    if (!s_tv || s_active || s_paused || !muse_board->draw_frame) return;
    int64_t now = esp_timer_get_time();
    /* Half a second on a page: it may change (a tap, the clock), so its picture
     * is redone when the next swipe starts. */
    if (now - s_idle_since > 500000) {
        pic_t *p = pic_of(lv_tileview_get_tile_active(s_tv));
        if (p) p->at = 0;
    }
    if (now - s_idle_since < IDLE_US) return;
    /* Ahead: one neighbour of the page in view, the stalest, a tick. */
    lv_obj_t *cur = lv_tileview_get_tile_active(s_tv);
    int32_t cx = lv_obj_get_x(cur), cy = lv_obj_get_y(cur);
    pic_t *best = NULL;
    for (int i = 0; i < s_n; i++) {
        lv_obj_t *t = s_pic[i].tile;
        int32_t dx = lv_obj_get_x(t) - cx, dy = lv_obj_get_y(t) - cy;
        bool near = (dx == 0 && (dy == s_h || dy == -s_h)) || (dy == 0 && (dx == s_w || dx == -s_w));
        if (!near) continue;
        if (s_pic[i].buf && now - s_pic[i].at < STALE_US) continue;
        if (!best || s_pic[i].at < best->at) best = &s_pic[i];
    }
    if (best) {
        picture(best);
        s_idle_since = now - IDLE_US + 300000;   /* the next one a little later */
    }
}

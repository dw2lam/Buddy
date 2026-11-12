/*
 * Swipes between the main pages (face, Quick Actions, apps, Settings) at the
 * panel's pace, ~60 fps, where LVGL redrawing whole pages manages ~30.
 *
 * Each page is pictured once into PSRAM, in the panel's byte order (by
 * LVGL's own renderer, as a snapshot is). While the tileview scrolls, LVGL's
 * invalidation is off, so it draws nothing; a task of its own instead sends
 * the pictures of the pages in view, offset to where the scroll is, straight
 * to the panel (muse_board->draw_frame) back to back: one copy a pixel. When the scroll ends LVGL takes
 * over again and redraws the page live.
 *
 * The page's neighbours are pictured ahead while it sits idle (one a tick,
 * after a second and a half), so a swipe starts at once; the page in view is
 * kept up to date (keep_view). Opening an app frees them all: apps need the
 * memory.
 */
#include "muse_scroll.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "muse_board.h"
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_175
#include "boards/muse_lcd_bands.h"
#define ROUND_BANDS 1   /* send only the circle: the round panel's corners are never seen */
#else
#define ROUND_BANDS 0
#endif
#include "src/core/lv_refr_private.h"
#include "src/misc/lv_area_private.h"
#include "src/indev/lv_indev_private.h"
#include "src/display/lv_display_private.h"
#include "src/draw/lv_draw_private.h"

#define TILES_MAX 4
#define STALE_US (20LL * 1000000)    /* a neighbour's picture is redone after this, idle */
#define IDLE_US 400000            /* neighbours pictured this soon after a swipe: one straight back is ready */

static const char *TAG = "muse_scroll";

/* A picture in parts of s_part_rows rows: a whole one (430 KB) seldom finds
 * room in one piece in PSRAM once it's been in use a while. */
#define PARTS 4
typedef struct {
    lv_obj_t *tile;
    lv_draw_buf_t *part[PARTS];
    int64_t at;
} pic_t;
static int s_part_rows;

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
static lv_timer_t *s_timer;   /* follows the scroll while a swipe lasts */
/* The frames go from a task of their own, back to back, each started against
 * the panel's scan: the UI task only says where the scroll is. Sent from the UI
 * task, a frame waited for its next turn (~10 ms) and missed every other scan. */
static TaskHandle_t s_pump_task;
static SemaphoreHandle_t s_pump_go, s_pump_idle;
static volatile bool s_pump;
static volatile int32_t s_want_x, s_want_y;
/* The scroll as the UI task saw it, the last two times it moved, timed: the
 * frame task shows it as it was a little while ago, between the two, so each
 * frame moves by the time that's passed, not by however many 8 ms steps of
 * LVGL's landed since the last frame (two, sometimes three: a judder). */
#define LAG_US 20000   /* a little over the time between LVGL's scroll steps mid-swipe (~14 ms): always between two */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int32_t s_px[2], s_py[2];
static int64_t s_pt[2];
/* The bands a frame goes in: each only as wide as the circle across it. */
#define BANDS_MAX 12
static int s_band[BANDS_MAX][4], s_nbands;
static int s_band_x0[BANDS_MAX], s_band_y0[BANDS_MAX];
static void *s_band_arg[BANDS_MAX];
static int32_t s_tx[TILES_MAX], s_ty[TILES_MAX];   /* the pages' places, taken as the swipe starts */

static void send_frame(void);
static void finish(void);
static int32_t s_last_x = -1, s_last_y = -1;
static int64_t s_ui_last, s_ui_gap;   /* the UI task's turns while a swipe lasts: the longest wait between */
static int s_ui_calls, s_ui_moves;
static size_t s_piece;   /* bytes a piece, this swipe */
static int64_t s_moved_at;

static void on_frame(lv_timer_t *t)
{
    (void)t;
    /* A swipe that never says it ended (a press lost, a gesture cut short) must
     * never leave LVGL's drawing off: still for 400 ms, or 2 s in all, it's over. */
    int64_t now = esp_timer_get_time();
    if (s_ui_last && now - s_ui_last > s_ui_gap) s_ui_gap = now - s_ui_last;
    s_ui_last = now;
    s_ui_calls++;
    int32_t x = lv_obj_get_scroll_x(s_tv), y = lv_obj_get_scroll_y(s_tv);
    if (x != s_last_x || y != s_last_y) {
        s_last_x = x;
        s_last_y = y;
        s_moved_at = now;
        s_ui_moves++;
        portENTER_CRITICAL(&s_mux);
        s_px[0] = s_px[1];
        s_py[0] = s_py[1];
        s_pt[0] = s_pt[1];
        s_px[1] = x;
        s_py[1] = y;
        s_pt[1] = now;
        portEXIT_CRITICAL(&s_mux);
    }
    if (now - s_moved_at > 400000 || now - s_t0 > 2000000) {
        ESP_LOGW(TAG, "swipe didn't end: drawing back on");
        finish();
        return;
    }
    s_want_x = x;
    s_want_y = y;
}

static pic_t *pic_of(lv_obj_t *tile)
{
    for (int i = 0; i < s_n; i++) {
        if (s_pic[i].tile == tile) return &s_pic[i];
    }
    return NULL;
}

/* The page is the one in view, or one a swipe from it. */
static bool near_view(const pic_t *p)
{
    lv_obj_t *cur = lv_tileview_get_tile_active(s_tv);
    int32_t dx = lv_obj_get_x(p->tile) - lv_obj_get_x(cur), dy = lv_obj_get_y(p->tile) - lv_obj_get_y(cur);
    return (dx == 0 && dy == 0) || (dx == 0 && (dy == s_h || dy == -s_h)) || (dy == 0 && (dx == s_w || dx == -s_w));
}

static bool has_pic(const pic_t *p) { return p->part[0] != NULL; }

static void free_pic(pic_t *p)
{
    for (int i = 0; i < PARTS; i++) {
        if (p->part[i]) lv_draw_buf_destroy(p->part[i]);
        p->part[i] = NULL;
    }
    p->at = 0;
}

static int part_h(int i) { return LV_MIN(s_part_rows, s_h - i * s_part_rows); }

/*
 * The pictures are a cache, and the first thing to give PSRAM back: the board
 * has ~1.15 MB of it to spare, two pictures' worth, and AirPlay, Muse's
 * connection and the apps need it too (split into parts, pictures fit where
 * a whole one didn't, and four of them took all of it). Pictured ahead of a
 * swipe, one must leave RESERVE_AHEAD free; for a swipe that's starting,
 * RESERVE_SWIPE. Below PSRAM_LOW they're let go (muse_scroll_tick), and none
 * are made in the first BOOT_US, while everything else starts.
 */
#define RESERVE_AHEAD (448 * 1024)
#define RESERVE_SWIPE (160 * 1024)
#define PSRAM_LOW (128 * 1024)
#define BOOT_US (15LL * 1000000)
static size_t s_reserve = RESERVE_AHEAD;

static bool alloc_parts(pic_t *p)
{
    size_t need = (size_t)s_w * s_h * 2;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < need + s_reserve) return false;
    for (int i = 0; i < PARTS; i++) {
        p->part[i] = lv_draw_buf_create(s_w, part_h(i), LV_COLOR_FORMAT_RGB565_SWAPPED, LV_STRIDE_AUTO);
        if (!p->part[i]) {
            free_pic(p);
            return false;
        }
    }
    return true;
}

/* Room for a picture, keeping only the page in view's and its neighbours'.
 * After a failure the idle work waits a while before trying again. */
static int64_t s_no_room_until;

static bool new_pic(pic_t *p)
{
    /* Pages two swipes away first: no swipe from here shows them. */
    for (int i = 0; i < s_n; i++) {
        if (&s_pic[i] != p && has_pic(&s_pic[i]) && !near_view(&s_pic[i])) free_pic(&s_pic[i]);
    }
    if (alloc_parts(p)) return true;
    int64_t now = esp_timer_get_time();
    if (now >= s_no_room_until) {
        ESP_LOGD(TAG, "no room for a page's picture: PSRAM %u free, %u in one piece",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }
    s_no_room_until = now + 5000000;
    return false;
}

/* Row y of a picture. */
static inline uint8_t *pic_row(const pic_t *p, int y)
{
    int i = y / s_part_rows;
    return p->part[i]->data + (size_t)(y - i * s_part_rows) * p->part[i]->header.stride;
}

/* A page into its buffer, as lv_snapshot does it: all of it, or only the
 * part of it under clip (screen coordinates, the page at rest). */
static bool picture_part(pic_t *p, const lv_area_t *clip)
{
    if (!has_pic(p)) {
        if (!new_pic(p)) return false;
        clip = NULL;
    }
    lv_area_t area;
    lv_obj_get_coords(p->tile, &area);
    lv_area_t whole = { area.x1, area.y1, area.x1 + s_w - 1, area.y1 + s_h - 1 }, want = whole;
    if (clip && !lv_area_intersect(&want, clip, &whole)) return true;
    lv_display_t *disp = lv_obj_get_display(p->tile), *was = lv_refr_get_disp_refreshing();
    lv_layer_t *head = disp->layer_head;
    lv_refr_set_disp_refreshing(disp);
    for (int i = 0; i < PARTS; i++) {
        /* Each part a layer of its own: its rows of the page. */
        lv_area_t rows = { whole.x1, whole.y1 + i * s_part_rows, whole.x2, whole.y1 + i * s_part_rows + part_h(i) - 1 };
        lv_area_t part;
        if (!lv_area_intersect(&part, &want, &rows)) continue;
        lv_area_t in_buf = part;
        lv_area_move(&in_buf, -rows.x1, -rows.y1);
        lv_draw_buf_clear(p->part[i], &in_buf);   /* black: the screen's own colour under every page */
        lv_layer_t layer;
        lv_layer_init(&layer);
        layer.draw_buf = p->part[i];
        layer.buf_area = rows;
        layer.color_format = LV_COLOR_FORMAT_RGB565_SWAPPED;
        layer._clip_area = part;
        layer.phy_clip_area = part;
        lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_CREATED, &layer);
        disp->layer_head = &layer;
        lv_obj_redraw(&layer, p->tile);
        layer.all_tasks_added = true;
        while (layer.draw_task_head) {
            lv_draw_dispatch_wait_for_request();
            lv_draw_dispatch();
        }
        lv_draw_unit_send_event(NULL, LV_EVENT_SCREEN_LOAD_START, &layer);
        lv_draw_unit_send_event(NULL, LV_EVENT_CHILD_DELETED, &layer);
    }
    disp->layer_head = head;
    lv_refr_set_disp_refreshing(was);
    if (!clip) p->at = esp_timer_get_time();
    return true;
}

static bool picture(pic_t *p) { return picture_part(p, NULL); }

/*
 * The page in view, at rest, is kept up to date rather than pictured whole
 * when a finger comes down (~60 ms on the face: all of Muse drawn again, the
 * page held still for it). The areas LVGL marks for redrawing are noted, and
 * only they are drawn into the picture when a finger comes down: Muse, mostly,
 * which takes a third of the time, while LVGL waits to see whether the finger
 * moves far enough to be a swipe. A refresh that redraws much of the screen
 * (arriving, waking) is copied into it as it goes instead, by the panel's
 * sender (muse_lcd_bands_mirror). Copying every frame cost 3 ms of each of
 * Muse's, for as long as it sat there.
 */
static pic_t *s_kept;          /* the page in view, its picture up to date but for these: */
static lv_area_t s_dirty;      /* redrawn on the screen and not in the picture */
static lv_area_t s_pend;       /* marked for the next refresh */
static bool s_dirty_any, s_pend_any;
static bool s_capturing;       /* the sender is copying this refresh into s_kept's picture */

static void join(lv_area_t *to, bool *any, const lv_area_t *a)
{
    if (*any) lv_area_join(to, to, a);
    else *to = *a;
    *any = true;
}

static void capture_off(void)
{
    if (!s_capturing) return;
#if ROUND_BANDS
    muse_lcd_bands_mirror(NULL, 0, 0, 0);   /* once the bands before have gone */
#endif
    s_capturing = false;
}

static void unkeep(void)
{
    /* Its picture stays, as good as a neighbour's ahead, unless a refresh
     * going into it was cut short. */
    if (s_kept && s_capturing) s_kept->at = 0;
    capture_off();
    s_kept = NULL;
    s_dirty_any = s_pend_any = false;
}

/* The page in view, if wholly in view and still: kept, from a whole redraw. */
static void keep_view(void)
{
#if ROUND_BANDS
    unkeep();
    lv_obj_t *cur = lv_tileview_get_tile_active(s_tv);
    pic_t *p = pic_of(cur);
    if (!p || lv_obj_get_scroll_x(s_tv) != lv_obj_get_x(cur) || lv_obj_get_scroll_y(s_tv) != lv_obj_get_y(cur)) return;
    if (!has_pic(p) && (esp_timer_get_time() < s_no_room_until || !new_pic(p))) return;
    s_kept = p;
    s_dirty = (lv_area_t){ 0, 0, s_w - 1, s_h - 1 };   /* nothing known in it yet */
    s_dirty_any = true;
    p->at = esp_timer_get_time();
    lv_obj_invalidate(lv_screen_active());   /* which on_display copies in */
#endif
}

static bool (*s_live)(lv_obj_t *tile, lv_area_t *out);

void muse_scroll_set_live_area(bool (*area)(lv_obj_t *tile, lv_area_t *out)) { s_live = area; }

/* The kept page's picture brought up to date. */
static void catch_up(void)
{
    if (!s_kept) return;
    lv_area_t a = s_dirty, live;
    bool any = s_dirty_any;
    if (s_pend_any && !s_capturing) join(&a, &any, &s_pend);   /* drawn now as they'll be drawn */
    if (any && s_live && s_live(s_kept->tile, &live)) join(&a, &any, &live);
    if (!any) return;
    int64_t t = esp_timer_get_time();
    s_dirty_any = false;
    if (!s_capturing) s_pend_any = false;
    picture_part(s_kept, &a);
    ESP_LOGD(TAG, "caught up %dx%d in %d ms", (int)lv_area_get_width(&a), (int)lv_area_get_height(&a),
             (int)((esp_timer_get_time() - t) / 1000));
}

/* The display's: an area marked for redrawing, or a refresh done. */
static void on_display(lv_event_t *e)
{
    lv_display_t *disp = lv_event_get_target(e);
    if (lv_event_get_code(e) == LV_EVENT_REFR_READY) {
        if (!s_kept) return;
        if (s_capturing) {
            capture_off();
            if (s_dirty_any && s_pend_any && lv_area_is_in(&s_dirty, &s_pend, 0)) s_dirty_any = false;
        } else if (s_pend_any) {
            join(&s_dirty, &s_dirty_any, &s_pend);
        }
        s_pend_any = false;
        return;
    }
    /* Also sent while drawing, to round a band's height: not a change. */
    if (!s_kept || s_active || disp->rendering_in_progress) return;
    const lv_area_t *a = lv_event_get_param(e);
    if (!a) return;
    join(&s_pend, &s_pend_any, a);
#if ROUND_BANDS
    /* Much of the screen: copied as it's drawn (a few ms, once) rather than
     * drawn again at the next press. */
    if (!s_capturing && lv_area_get_size(&s_pend) >= (uint32_t)(s_w * s_h / 2)) {
        uint8_t *parts[PARTS];
        for (int i = 0; i < PARTS; i++) parts[i] = s_kept->part[i]->data;
        muse_lcd_bands_mirror(parts, PARTS, s_part_rows, s_kept->part[0]->header.stride);
        s_capturing = true;
    }
#endif
}

static void drop_all(void)
{
    unkeep();
    for (int i = 0; i < s_n; i++) free_pic(&s_pic[i]);
}

/* The page under content point (x, y), and that point within it. */
static const uint16_t *page_px(int32_t x, int32_t y, int *ox)
{
    for (int i = 0; i < s_n; i++) {
        int32_t tx = s_tx[i], ty = s_ty[i];   /* not LVGL's: this runs on the panel's task */
        if (x >= tx && x < tx + s_w && y >= ty && y < ty + s_h) {
            if (!has_pic(&s_pic[i])) return NULL;
            *ox = x - tx;
            return (const uint16_t *)pic_row(&s_pic[i], y - ty);
        }
    }
    return NULL;
}

/* A piece of the frame: rows of band b (arg: its index), from the pictures. */
static void fill(uint8_t *dst, int stride, int row, int rows, void *arg)
{
    int b = (int)(intptr_t)arg;
    int x0 = s_band_x0[b], w = s_band[b][2] - s_band[b][0];
    for (int i = 0; i < rows; i++) {
        uint16_t *out = (uint16_t *)(dst + i * stride);
        int32_t cy = s_sy + s_band_y0[b] + row + i;
        for (int x = 0; x < w;) {
            int ox = 0;
            const uint16_t *src = page_px(s_sx + x0 + x, cy, &ox);
            int n = s_w - ox < w - x ? s_w - ox : w - x;   /* to the page's edge or the band's */
            if (src) memcpy(out + x, src + ox, (size_t)n * 2);
            else memset(out + x, 0, (size_t)n * 2);
            x += n;
        }
    }
}

/* Bands for the panel: thin near the top and bottom where the circle narrows
 * fast, one tall one across the middle (a window costs ~90 us to set, so few;
 * worked out for the 466 px panel: ~14.0 ms a frame against 15.6 whole). */
static void make_bands(void)
{
    static const int CUT[] = { 0, 20, 46, 80, 120, 346, 386, 420, 446, 466 };
    int n = (int)(sizeof(CUT) / sizeof(CUT[0])) - 1;
    s_nbands = 0;
    if (!ROUND_BANDS || s_w != 466 || s_h != 466) {
        s_band[0][0] = 0; s_band[0][1] = 0; s_band[0][2] = s_w; s_band[0][3] = s_h;
        s_band_x0[0] = s_band_y0[0] = 0;
        s_band_arg[0] = (void *)(intptr_t)0;
        s_nbands = 1;
        return;
    }
    float c = (s_w - 1) / 2.0f, r = s_w / 2.0f;
    for (int i = 0; i < n && i < BANDS_MAX; i++) {
        int y0 = CUT[i], y1 = CUT[i + 1];
        float dy = (y0 <= c && c < y1) ? 0 : fminf(fabsf(y0 - c), fabsf(y1 - 1 - c));
        float half = sqrtf(fmaxf(0, r * r - dy * dy)) + 1;
        int x0 = (int)floorf(c - half) & ~1, x1 = ((int)ceilf(c + half) + 1) & ~1;
        if (x0 < 0) x0 = 0;
        if (x1 > s_w) x1 = s_w;
        s_band[i][0] = x0; s_band[i][1] = y0; s_band[i][2] = x1; s_band[i][3] = y1;
        s_band_x0[i] = x0;
        s_band_y0[i] = y0;
        s_band_arg[i] = (void *)(intptr_t)i;
        s_nbands++;
    }
}

/* Where the scroll was LAG_US ago, between the last two places it moved to. */
static void scroll_at(int64_t now, int32_t *x, int32_t *y)
{
    portENTER_CRITICAL(&s_mux);
    int32_t x0 = s_px[0], y0 = s_py[0], x1 = s_px[1], y1 = s_py[1];
    int64_t t0 = s_pt[0], t1 = s_pt[1];
    portEXIT_CRITICAL(&s_mux);
    int64_t t = now - LAG_US;
    if (!t0 || t1 <= t0 || t >= t1 || !s_pump) {
        *x = s_want_x;   /* still, or at its last place: exactly there */
        *y = s_want_y;
        return;
    }
    if (t < t0) t = t0;
    float f = (float)(t - t0) / (float)(t1 - t0);
    *x = x0 + (int32_t)lroundf((x1 - x0) * f);
    *y = y0 + (int32_t)lroundf((y1 - y0) * f);
}

static void send_frame(void)
{
    int64_t t = esp_timer_get_time();
    int32_t x, y;
    scroll_at(t, &x, &y);
    s_sx = x;
    s_sy = y;
    if (s_frames) s_gap_us += t - s_last_end;
#if ROUND_BANDS
    if (s_nbands > 1) muse_lcd_bands_frames(s_nbands, (const int (*)[4])s_band, 8, fill, s_band_arg);
    else
#endif
    muse_board->draw_frame(0, 0, s_w, s_h, 8, fill, (void *)(intptr_t)0);
    s_last_end = esp_timer_get_time();
    s_send_us += s_last_end - t;
    s_frames++;
}

static void pump(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_pump_go, portMAX_DELAY);
        int32_t sent_x = INT32_MIN, sent_y = INT32_MIN;
        while (s_pump) {
            int32_t x, y;
            scroll_at(esp_timer_get_time(), &x, &y);
            if (x == sent_x && y == sent_y) {
                vTaskDelay(1);   /* nothing new to show */
                continue;
            }
            sent_x = x;
            sent_y = y;
            send_frame();
        }
        xSemaphoreGive(s_pump_idle);
    }
}

static void on_scroll(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_SCROLL) {
        /* Moved with LVGL drawing it (no swipe from pictures: a jump to a page,
         * or one short of memory): what it draws now isn't the page. */
        if (!s_active && s_kept) unkeep();
        return;
    }
    if (c == LV_EVENT_SCROLL_BEGIN) {
        if (s_paused || s_active || !muse_board->draw_frame) return;
        s_reserve = RESERVE_SWIPE;
        /* The page in view, freshly; its neighbours from ahead, or now. */
        lv_obj_t *cur = lv_tileview_get_tile_active(s_tv);
        int32_t cx = lv_obj_get_x(cur), cy = lv_obj_get_y(cur);
        int64_t t_pic = esp_timer_get_time();
        /* Which way the finger went: only the page it's bringing in is needed
         * (none known, as for a settling animation: any neighbour). */
        lv_indev_t *in = lv_indev_active();
        int32_t fx = in ? in->pointer.scroll_sum.x : 0, fy = in ? in->pointer.scroll_sum.y : 0;
        bool vert = LV_ABS(fy) >= LV_ABS(fx);
        bool ok = true;
        for (int i = 0; i < s_n && ok; i++) {
            lv_obj_t *t = s_pic[i].tile;
            int32_t dx = lv_obj_get_x(t) - cx, dy = lv_obj_get_y(t) - cy;
            bool near = (dx == 0 && (dy == s_h || dy == -s_h)) || (dy == 0 && (dx == s_w || dx == -s_w));
            bool ahead = near && ((!fx && !fy) ||
                                  (vert ? dx == 0 && (fy > 0 ? dy < 0 : dy > 0) : dy == 0 && (fx > 0 ? dx < 0 : dx > 0)));
            /* The page in view only if it's had time to change since it was pictured
             * (the settling after a drag is the same swipe: no picture again). */
            bool stale = !has_pic(&s_pic[i]) || !s_pic[i].at;
            if ((t == cur && stale && &s_pic[i] != s_kept) || (ahead && stale)) ok = picture(&s_pic[i]);
        }
        s_reserve = RESERVE_AHEAD;
        if (!ok) return;   /* short of memory: LVGL draws it, as before */
        ESP_LOGI(TAG, "pictured in %d ms", (int)((esp_timer_get_time() - t_pic) / 1000));
        s_active = true;
        s_frames = 0;
        s_send_us = s_gap_us = 0;
        s_t0 = s_moved_at = esp_timer_get_time();
        s_last_x = s_last_y = -1;
        for (int i = 0; i < s_n; i++) {
            s_tx[i] = lv_obj_get_x(s_pic[i].tile);
            s_ty[i] = lv_obj_get_y(s_pic[i].tile);
        }
        s_want_x = lv_obj_get_scroll_x(s_tv);
        s_want_y = lv_obj_get_scroll_y(s_tv);
        portENTER_CRITICAL(&s_mux);
        s_px[0] = s_px[1] = s_want_x;
        s_py[0] = s_py[1] = s_want_y;
        s_pt[0] = 0;
        s_pt[1] = esp_timer_get_time();
        portEXIT_CRITICAL(&s_mux);
        if (!s_timer) s_timer = lv_timer_create(on_frame, 1, NULL);
        else lv_timer_resume(s_timer);
        lv_display_t *disp = lv_obj_get_display(s_tv);
        lv_display_enable_invalidation(disp, false);
        /* And nothing already waiting: Muse's last animation step would be
         * drawn (~14 ms) and then wait for the panel behind the swipe's frames
         * (~85 ms with the UI held, the swipe's start stalled), at the old
         * place too. */
        disp->inv_p = 0;
#if ROUND_BANDS
        s_piece = muse_lcd_bands_big_pieces(true);
#endif
        s_pump = true;
        xSemaphoreGive(s_pump_go);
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
        /* The last frame out (the one going takes a few ms) before LVGL draws. */
        s_want_x = lv_obj_get_scroll_x(s_tv);
        s_want_y = lv_obj_get_scroll_y(s_tv);
        vTaskDelay(pdMS_TO_TICKS(1));
        s_pump = false;
        xSemaphoreTake(s_pump_idle, portMAX_DELAY);
#if ROUND_BANDS
        muse_lcd_bands_big_pieces(false);   /* LVGL's own pieces back before it draws */
#endif
        int64_t us = esp_timer_get_time() - s_t0;
        ESP_LOGI(TAG, "swipe: %d frames in %d ms (%.0f fps); a frame sent in %d us, %d us between", s_frames,
                 (int)(us / 1000), s_frames * 1e6 / (double)(us ? us : 1), s_frames ? (int)(s_send_us / s_frames) : 0,
                 s_frames > 1 ? (int)(s_gap_us / (s_frames - 1)) : 0);
#if ROUND_BANDS
        {
            int64_t hold, wr, fl;
            int nf;
            muse_lcd_bands_take_stats(&hold, &wr, &fl, &nf);
            if (nf) ESP_LOGD(TAG, "  per frame: held for the scan %d us, written in %d us (filling %d us), pieces of %d KB; UI turns %d, longest %d us apart, moved %d times",
                             (int)(hold / nf), (int)(wr / nf), (int)(fl / nf), (int)(s_piece / 1024), s_ui_calls, (int)s_ui_gap, s_ui_moves);
        }
#endif
        s_ui_last = s_ui_gap = 0;
        s_ui_calls = s_ui_moves = 0;
        lv_display_t *d = lv_obj_get_display(s_tv);
        lv_display_enable_invalidation(d, true);
        keep_view();   /* the page arrived at, if it's at rest: kept from its redraw, next */
        lv_obj_invalidate(lv_screen_active());   /* LVGL's again, live */
        s_idle_since = esp_timer_get_time();
    }
}

/* A finger down on a page: picture it now, while LVGL waits to see whether
 * the finger moves far enough to be a swipe. Done at the swipe's start, the
 * face's picture (~60 ms: Muse is drawn afresh) held the page still for it. */
static void on_press(lv_event_t *e)
{
    (void)e;
    if (s_paused || s_active || !muse_board->draw_frame) return;
    pic_t *p = pic_of(lv_tileview_get_tile_active(s_tv));
    s_reserve = RESERVE_SWIPE;
    if (p && p == s_kept) {
        catch_up();
    } else if (p && (!has_pic(p) || !p->at)) {
        int64_t t = esp_timer_get_time();
        picture(p);
        ESP_LOGD(TAG, "pictured on the press in %d ms", (int)((esp_timer_get_time() - t) / 1000));
    }
    s_reserve = RESERVE_AHEAD;
    s_idle_since = esp_timer_get_time();   /* fresh: the tick mustn't call it stale before the swipe starts */
}

/* Every pointer, the bench's too (made after the pages). */
static void watch_presses(void)
{
    static lv_indev_t *seen[4];
    static int n;
    for (lv_indev_t *in = lv_indev_get_next(NULL); in && n < 4; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER) continue;
        bool known = false;
        for (int i = 0; i < n; i++) known |= seen[i] == in;
        if (known) continue;
        seen[n++] = in;
        lv_indev_add_event_cb(in, on_press, LV_EVENT_PRESSED, NULL);
    }
}

void muse_scroll_attach(lv_obj_t *tv, lv_obj_t *const *tiles, int n)
{
    s_tv = tv;
    s_w = lv_obj_get_width(lv_screen_active());
    s_h = lv_obj_get_height(lv_screen_active());
    make_bands();
    s_part_rows = (s_h + PARTS - 1) / PARTS;
    s_n = 0;
    for (int i = 0; i < n && s_n < TILES_MAX; i++) {
        if (tiles[i]) s_pic[s_n++] = (pic_t){ .tile = tiles[i] };
    }
    if (!s_pump_task) {
        s_pump_go = xSemaphoreCreateBinary();
        s_pump_idle = xSemaphoreCreateBinary();
        if (!s_pump_go || !s_pump_idle ||
            xTaskCreateWithCaps(pump, "scroll_pump", 3072, NULL, 4, &s_pump_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGW(TAG, "no frame task: page swipes drawn by LVGL");
            return;
        }
    }
    watch_presses();
    lv_obj_add_event_cb(tv, on_scroll, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(tv, on_scroll, LV_EVENT_SCROLL_END, NULL);
    lv_obj_add_event_cb(tv, on_scroll, LV_EVENT_SCROLL, NULL);
    lv_display_t *disp = lv_obj_get_display(tv);
    lv_display_add_event_cb(disp, on_display, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(disp, on_display, LV_EVENT_REFR_READY, NULL);
    s_idle_since = esp_timer_get_time();
    ESP_LOGI(TAG, "%d pages", s_n);
}

bool muse_scroll_active(void) { return s_active; }

const uint16_t *muse_scroll_picture_row(int page, int y)
{
    if (page < 0 || page >= s_n || y < 0 || y >= s_h || !has_pic(&s_pic[page])) return NULL;
    return (const uint16_t *)pic_row(&s_pic[page], y);
}

void muse_scroll_pause(bool paused)
{
    if (paused == s_paused) return;
    s_paused = paused;
    if (paused) {
        finish();     /* never free a picture the frame task is reading */
        drop_all();   /* the app gets the memory */
    }
    s_idle_since = esp_timer_get_time();
}

void muse_scroll_tick(void)
{
    if (!s_tv || s_active || s_paused || !muse_board->draw_frame) return;
    int64_t now = esp_timer_get_time();
    /* Something else needs PSRAM: the neighbours' pictures go, then the
     * page's own. */
    bool any_pic = false;
    for (int i = 0; i < s_n; i++) any_pic |= has_pic(&s_pic[i]);
    if (any_pic && heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < PSRAM_LOW) {
        for (int i = 0; i < s_n; i++) {
            if (&s_pic[i] != s_kept && has_pic(&s_pic[i])) free_pic(&s_pic[i]);
        }
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < PSRAM_LOW && s_kept) {
            pic_t *k = s_kept;
            unkeep();
            free_pic(k);
        }
        s_no_room_until = now + 5000000;
        ESP_LOGW(TAG, "PSRAM low: pictures let go (%u free)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
    if (now < BOOT_US) return;   /* everything else first */
    static int64_t looked;
    if (now - looked > 2000000) {
        looked = now;
        watch_presses();
    }
    /* Half a second on a page: it may change (a tap, the clock), so its picture
     * is redone when the next swipe starts. */
    if (now - s_idle_since > 500000) {
        pic_t *p = pic_of(lv_tileview_get_tile_active(s_tv));
        if (p && p != s_kept) p->at = 0;
    }
    if (now - s_idle_since < IDLE_US) return;
    if (!s_kept) keep_view();
    /* Ahead: one neighbour of the page in view, the stalest, a tick. */
    lv_obj_t *cur = lv_tileview_get_tile_active(s_tv);
    int32_t cx = lv_obj_get_x(cur), cy = lv_obj_get_y(cur);
    pic_t *best = NULL;
    for (int i = 0; i < s_n; i++) {
        lv_obj_t *t = s_pic[i].tile;
        int32_t dx = lv_obj_get_x(t) - cx, dy = lv_obj_get_y(t) - cy;
        bool near = (dx == 0 && (dy == s_h || dy == -s_h)) || (dy == 0 && (dx == s_w || dx == -s_w));
        if (!near) continue;
        if (has_pic(&s_pic[i]) && now - s_pic[i].at < STALE_US) continue;
        if (!best || s_pic[i].at < best->at) best = &s_pic[i];
    }
    if (best && now >= s_no_room_until) {
        picture(best);
        s_idle_since = now - IDLE_US + 300000;   /* the next one a little later */
    }
}

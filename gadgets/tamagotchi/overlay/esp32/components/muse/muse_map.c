/*
 * Maps: offline tiles from a pack on the card (docs/MAPS.md, made by
 * scripts/gen_map_pack.py), panned with a finger and flung, in day or night
 * colours by the sun.
 *
 * Every frame is put together from tiles already decoded in PSRAM, so a drag
 * never waits on the card: a loader task reads and decodes the tiles round
 * the view, nearest first, and a tile not in yet shows as plain land until it
 * is. Each tile on screen is an image of its own pointing at its decoded
 * pixels, and a pan only moves them: LVGL copies each pixel once, straight
 * from the tile, with nothing put together per frame.
 *
 *   /sdcard/Maps/<name>-day.tpk, <name>-night.tpk
 *
 * A card can hold several regions (ontario-*, bayarea-*): it opens the one
 * whose box holds where you are, else the nearest, and route packs of the
 * same name go with it (muse_nav.c).
 */
#include "muse_map.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "buddy_gps.h"
#include "buddy_ui.h"
#include "buddy_weather.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "muse_board.h"
#include "muse_clock.h"
#include "muse_locate.h"
#include "muse_nav.h"
#include "muse_scroll.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#define MAP_DIR "/sdcard/Maps"
#define TILE 256
#define SLOTS 12          /* decoded tiles kept, at most: 1.5 MB of PSRAM while Maps is open */
#define MIN_SLOTS 9       /* a view needs up to 9 */
#define SLOT_RESERVE (768 * 1024)   /* PSRAM the slots leave free: a route's arena, the search */
#define WANT_MAX 24
#define BLOB_MAX (33 * 1024)

static const char *TAG = "muse_map";

typedef struct {
    uint8_t z;
    uint32_t x0, y0;
    uint16_t w, h;
    uint32_t first;
} range_t;

typedef struct {
    int z;
    uint32_t x, y;
    uint32_t used;            /* the frame that last drew it */
    volatile uint8_t state;   /* 0 empty, 1 loading, 2 ready */
    volatile bool fresh;      /* loaded since LVGL last saw it: drop its cache entry */
    uint16_t *px;
    lv_image_dsc_t dsc;
} slot_t;

typedef struct {
    int z;
    uint32_t x, y;
} want_t;

static FILE *s_f;
static range_t *s_ranges;
static int s_nranges, s_zmin, s_zmax;
/* The tile index stays on the card (8 bytes a tile: 400 KB for Ontario,
 * which Maps needs for its tiles and a route), read an entry at a time
 * through a handle of its own, by the UI and the loader alike. */
static FILE *s_idx_f;
static uint32_t s_idx_off;
static SemaphoreHandle_t s_idx_lock;
static slot_t s_slot[SLOTS];
static int s_nslots;      /* how many got their pixels: as many as fit, MIN_SLOTS at least */
static want_t s_want[WANT_MAX];
static int s_nwant;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_loader;
static volatile bool s_stop, s_dirty;
static uint32_t s_frame;
static uint16_t s_land;

static lv_obj_t *s_tile[3][3];   /* the tiles on screen, as images of the slots' pixels */
static lv_obj_t *s_img, *s_dot, *s_halo, *s_hint, *s_attr, *s_loc, *s_toast;   /* s_img: the layer the tiles sit in, taking the drags */
static lv_timer_t *s_timer;
static double s_cx, s_cy;     /* the view's centre, in pixels at zoom s_z */
static int s_z = 14, s_w, s_h;
static float s_vx, s_vy;      /* a fling, px a frame */
static bool s_follow = true, s_night;
static uint32_t s_btn_fg;
static int64_t s_toast_until, s_finding_until;   /* the locate button's "Finding you..." */
static int s_loc_shown = -1;                      /* its arrow blue (1) or not (0) */

/*
 * Moving (a drag, a fling, a zoom): frames go straight to the panel
 * (muse_board->draw_frame), each tile row copied once into the transfer
 * buffers, about 60 a second, where LVGL's own frame is ~25. The buttons step
 * aside meanwhile, as a watch's do; LVGL draws the page again once it stops.
 */
static bool s_pressed, s_direct;
static int s_drag_px;                 /* how far this press has moved: a long press only if barely */
static uint16_t s_land_sw;            /* the land colour in the panel's byte order */
#define GRID 5                         /* tiles round the centre, for a zoom out */
static struct {
    double cx, cy;                     /* the centre, at this level */
    double scale;                      /* screen px per level px: 1 when panning */
    int tx0, ty0;                      /* the grid's first tile */
    const uint16_t *t[GRID][GRID];
    int dot_x, dot_y;                  /* on screen; dot_x < 0: none */
} s_d;
static int s_zoom_dz;                  /* a zoom animating: +1 in, -1 out, 0 none */
static float s_pinch;                  /* two fingers: how far apart they've moved (1 = as they started), 0 none */
static int64_t s_zoom_t0;
#define ZOOM_US 180000

static uint16_t rgb565(uint32_t c)
{
    return (uint16_t)(((c >> 19) & 31) << 11 | ((c >> 10) & 63) << 5 | ((c >> 3) & 31));
}

static void geo_to_px(double lat, double lon, int z, double *x, double *y)
{
    double n = (double)(TILE << z);
    *x = (lon + 180.0) / 360.0 * n;
    double r = lat * M_PI / 180.0;
    *y = (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * n;
}

/* Here: by GPS, else from the Wi-Fi around (muse_locate.c), with how sure
 * (metres; 0 for GPS). */
static bool where(double *lat, double *lon, float *acc)
{
    buddy_gps_status_t g;
    buddy_gps_status(&g);
    if (g.fix.valid && g.fix_age_ms < 5000) {
        *lat = g.fix.lat;
        *lon = g.fix.lon;
        *acc = 0;
        return true;
    }
    return muse_locate_get(lat, lon, acc, NULL);
}

/* ---- the pack ---- */

static uint32_t u32(const uint8_t *p);

static bool find(int z, uint32_t x, uint32_t y, uint32_t *off, uint32_t *len)
{
    for (int i = 0; i < s_nranges; i++) {
        const range_t *r = &s_ranges[i];
        if (r->z == z && x - r->x0 < r->w && y - r->y0 < r->h) {
            uint32_t e = r->first + (y - r->y0) * r->w + (x - r->x0);
            uint8_t ent[8];
            bool ok = false;
            if (s_idx_f && xSemaphoreTake(s_idx_lock, portMAX_DELAY) == pdTRUE) {
                ok = !fseek(s_idx_f, (long)(s_idx_off + (size_t)e * 8), SEEK_SET) && fread(ent, 1, 8, s_idx_f) == 8;
                xSemaphoreGive(s_idx_lock);
            }
            if (!ok) return false;
            *off = u32(ent);
            *len = u32(ent + 4);
            return *len != 0;
        }
    }
    return false;
}

static void pack_close(void)
{
    if (s_f) fclose(s_f);
    s_f = NULL;
    heap_caps_free(s_ranges);
    s_ranges = NULL;
    if (s_idx_lock) xSemaphoreTake(s_idx_lock, portMAX_DELAY);
    if (s_idx_f) fclose(s_idx_f);
    s_idx_f = NULL;
    if (s_idx_lock) xSemaphoreGive(s_idx_lock);
    s_nranges = 0;
}

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static double s_box[4];     /* its box: south, west, north, east (0s: none open yet) */

static bool pack_open(const char *path)
{
    pack_close();
    s_f = fopen(path, "rb");
    if (!s_f) return false;
    uint8_t h[64];
    if (fread(h, 1, 64, s_f) != 64 || memcmp(h, "BTPK", 4) || u16(h + 8) != TILE) {
        pack_close();
        return false;
    }
    s_zmin = h[12];
    s_zmax = h[13];
    for (int i = 0; i < 4; i++) s_box[i] = (int32_t)u32(h + 36 + 4 * i) / 1e6;
    s_nranges = u16(h + 14);
    uint32_t rt = u32(h + 16), io = u32(h + 20), n = u32(h + 24);
    s_ranges = heap_caps_malloc(sizeof(range_t) * s_nranges, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_idx_lock) s_idx_lock = xSemaphoreCreateMutex();
    s_idx_f = fopen(path, "rb");
    s_idx_off = io;
    if (!s_ranges || !s_idx_lock || !s_idx_f || fseek(s_f, (long)rt, SEEK_SET)) {
        pack_close();
        return false;
    }
    for (int i = 0; i < s_nranges; i++) {
        uint8_t r[20];
        if (fread(r, 1, 20, s_f) != 20) {
            pack_close();
            return false;
        }
        s_ranges[i] = (range_t){ .z = r[0], .x0 = u32(r + 4), .y0 = u32(r + 8), .w = u16(r + 12), .h = u16(r + 14),
                                 .first = u32(r + 16) };
    }
    ESP_LOGI(TAG, "%s: z%d-%d, %u tiles", path, s_zmin, s_zmax, (unsigned)n);
    return true;
}

static char s_region[48];   /* the pack's name: "ontario", "bayarea" */

const char *muse_map_region(void) { return s_region; }

bool muse_map_box(double box[4])
{
    if (!s_box[0] && !s_box[2]) return false;
    memcpy(box, s_box, sizeof(s_box));
    return true;
}

/* A pack's box, south, west, north, east, from its header. */
static bool pack_box(const char *path, double box[4])
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t h[64];
    bool ok = fread(h, 1, 64, f) == 64 && !memcmp(h, "BTPK", 4);
    fclose(f);
    for (int i = 0; ok && i < 4; i++) box[i] = (int32_t)u32(h + 36 + 4 * i) / 1e6;
    return ok;
}

/* The <name>-day.tpk for where you are: the one whose box holds it, else the
 * nearest; the first on the card when where isn't known. And its night twin. */
static bool pick_pack(bool night, bool have, double lat, double lon)
{
    DIR *d = opendir(MAP_DIR);
    if (!d) return false;
    char best[sizeof(s_region)] = "", path[128];
    double best_d = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n <= 8 || n >= 8 + sizeof(best) || strcasecmp(e->d_name + n - 8, "-day.tpk")) continue;
        double dist = 1e9, box[4];
        snprintf(path, sizeof(path), MAP_DIR "/%s", e->d_name);
        if (have && pack_box(path, box)) {
            bool in = lat >= box[0] && lat <= box[2] && lon >= box[1] && lon <= box[3];
            double dy = lat - (box[0] + box[2]) / 2, dx = (lon - (box[1] + box[3]) / 2) * cos(lat * M_PI / 180);
            dist = in ? 0 : dx * dx + dy * dy;
        }
        if (!best[0] || dist < best_d) {
            snprintf(best, sizeof(best), "%.*s", (int)(n - 8), e->d_name);
            best_d = dist;
        }
    }
    closedir(d);
    if (!best[0]) return false;
    snprintf(s_region, sizeof(s_region), "%s", best);
    if (night) {
        snprintf(path, sizeof(path), MAP_DIR "/%s-night.tpk", best);
        if (pack_open(path)) return true;
    }
    snprintf(path, sizeof(path), MAP_DIR "/%s-day.tpk", best);
    return pack_open(path);
}

/* ---- decoding ---- */

/* A blob into 256x256 RGB565, or the `half` quadrant of it scaled 2x (a
 * missing tile shown from its parent): half = -1 for the whole tile, else
 * qx | qy << 1. */
static bool decode(const uint8_t *b, size_t len, uint16_t *dst, int half)
{
    if (len < 2) return false;
    int codec = b[0], n = b[1];
    if (n < 1 || n > 16 || len < 2 + 2u * n) return false;
    uint16_t pal[16];
    for (int i = 0; i < n; i++) pal[i] = u16(b + 2 + 2 * i);
    for (int i = n; i < 16; i++) pal[i] = pal[0];
    const uint8_t *p = b + 2 + 2 * n, *end = b + len;
    static uint16_t *full;   /* the parent, for a quadrant */
    uint16_t *out = dst;
    if (half >= 0) {
        if (!full) full = heap_caps_malloc(TILE * TILE * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!full) return false;
        out = full;
    }
    if (codec == 2) {
        for (int i = 0; i < TILE * TILE; i++) out[i] = pal[0];
    } else if (codec == 0) {
        if ((size_t)(end - p) < TILE * TILE / 2) return false;
        for (int i = 0; i < TILE * TILE / 2; i++) {
            out[2 * i] = pal[p[i] >> 4];
            out[2 * i + 1] = pal[p[i] & 15];
        }
    } else if (codec == 1) {
        uint16_t *o = out, *oend = out + TILE * TILE;
        while (p < end && o < oend) {
            uint8_t v = *p++;
            int run = (v >> 4) + 1;
            if (run == 16) {
                if (p >= end) break;
                run = 16 + *p++;
            }
            uint16_t c = pal[v & 15];
            if (run > oend - o) run = oend - o;
            while (run--) *o++ = c;
        }
        while (o < oend) *o++ = pal[0];
    } else {
        return false;
    }
    if (half >= 0) {
        int qx = (half & 1) * TILE / 2, qy = (half >> 1) * TILE / 2;
        for (int y = 0; y < TILE; y++) {
            const uint16_t *src = full + (qy + y / 2) * TILE + qx;
            uint16_t *row = dst + y * TILE;
            for (int x = 0; x < TILE; x++) row[x] = src[x / 2];
        }
    }
    return true;
}

static bool load(int z, uint32_t x, uint32_t y, uint16_t *dst, uint8_t *blob)
{
    uint32_t off, len;
    int half = -1;
    if (!find(z, x, y, &off, &len)) {
        if (z <= s_zmin || !find(z - 1, x / 2, y / 2, &off, &len)) return false;
        half = (int)((x & 1) | (y & 1) << 1);   /* z16 outside a city core: its z15 parent */
    }
    if (len > BLOB_MAX || fseek(s_f, (long)off, SEEK_SET) || fread(blob, 1, len, s_f) != len) return false;
    return decode(blob, len, dst, half);
}

/* ---- the loader: what the view wants, nearest first ---- */

static slot_t *lookup(int z, uint32_t x, uint32_t y)
{
    for (int i = 0; i < s_nslots; i++) {
        slot_t *s = &s_slot[i];
        if (s->state && s->z == z && s->x == x && s->y == y) return s;
    }
    return NULL;
}

static void loader_task(void *arg)
{
    (void)arg;
    uint8_t *blob = heap_caps_malloc(BLOB_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "loader up%s", blob ? "" : ": no memory");
    while (!s_stop && blob) {
        want_t w = { -1, 0, 0 };
        slot_t *slot = NULL;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < s_nwant && !slot; i++) {
            if (lookup(s_want[i].z, s_want[i].x, s_want[i].y)) continue;
            /* The least recently drawn slot not drawn this frame. */
            for (int k = 0; k < s_nslots; k++) {
                slot_t *c = &s_slot[k];
                if (c->state == 1 || (c->state == 2 && c->used == s_frame)) continue;   /* on screen now */
                if (!slot || !c->state || (slot->state && c->used < slot->used)) slot = c;
            }
            if (slot) {
                w = s_want[i];
                slot->z = w.z;
                slot->x = w.x;
                slot->y = w.y;
                slot->used = s_frame;
                slot->state = 1;
            }
        }
        xSemaphoreGive(s_lock);
        if (!slot) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }
        bool ok = load(w.z, w.x, w.y, slot->px, blob);
        ESP_LOGD(TAG, "tile %d/%u/%u %s", w.z, (unsigned)w.x, (unsigned)w.y, ok ? "in" : "none");
        if (!ok) {
            for (int i = 0; i < TILE * TILE; i++) slot->px[i] = s_land;   /* nothing there: land, not asked for again */
        }
        slot->fresh = true;
        slot->state = 2;
        s_dirty = true;
    }
    heap_caps_free(blob);
    s_loader = NULL;
    vTaskDeleteWithCaps(NULL);
}

/* ---- the view ---- */

static void compose(void)
{
    static bool said;
    if (!said) {
        said = true;
        ESP_LOGI(TAG, "view z%d at %.0f,%.0f (tile %d,%d)", s_z, s_cx, s_cy, (int)s_cx >> 8, (int)s_cy >> 8);
    }
    int left = (int)floor(s_cx) - s_w / 2, top = (int)floor(s_cy) - s_h / 2;
    int tx0 = left >> 8, ty0 = top >> 8, tx1 = (left + s_w - 1) >> 8, ty1 = (top + s_h - 1) >> 8;
    slot_t *tiles[3][3] = { { 0 } };
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_frame++;   /* under the lock: the loader never takes a slot between this and marking it drawn */
    s_nwant = 0;
    int budget = s_nslots;   /* the ring gets what the view leaves, so they don't evict each other in turn */
    for (int ty = ty0; ty <= ty1 && ty - ty0 < 3; ty++) {
        for (int tx = tx0; tx <= tx1 && tx - tx0 < 3; tx++) {
            slot_t *s = lookup(s_z, (uint32_t)tx, (uint32_t)ty);
            budget--;
            if (s && s->state == 2) {
                s->used = s_frame;
                tiles[ty - ty0][tx - tx0] = s;
            } else if (!s && s_nwant < WANT_MAX) {
                s_want[s_nwant++] = (want_t){ s_z, (uint32_t)tx, (uint32_t)ty };
            }
        }
    }
    /* Then the ring round it, the way it's moving first. */
    int dx = s_vx > 0.5f ? 1 : s_vx < -0.5f ? -1 : 0, dy = s_vy > 0.5f ? 1 : s_vy < -0.5f ? -1 : 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int ty = ty0 - 1; ty <= ty1 + 1; ty++) {
            for (int tx = tx0 - 1; tx <= tx1 + 1; tx++) {
                bool inner = ty >= ty0 && ty <= ty1 && tx >= tx0 && tx <= tx1;
                if (inner || tx < 0 || ty < 0) continue;
                bool ahead = (dx && (tx - tx0) * dx > 0) || (dy && (ty - ty0) * dy > 0);
                if ((pass == 0) != ahead || s_nwant >= WANT_MAX || budget <= 0) continue;
                budget--;
                slot_t *s = lookup(s_z, (uint32_t)tx, (uint32_t)ty);
                if (s) s->used = s_frame;   /* kept while it's in the ring */
                else s_want[s_nwant++] = (want_t){ s_z, (uint32_t)tx, (uint32_t)ty };
            }
        }
    }
    xSemaphoreGive(s_lock);
    if (s_nwant && s_loader) xTaskNotifyGive(s_loader);

    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            lv_obj_t *img = s_tile[i][j];
            slot_t *t = tiles[i][j];
            if (!t || ty0 + i > ty1 || tx0 + j > tx1) {
                lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);   /* the page's land colour shows */
                continue;
            }
            if (t->fresh) {
                t->fresh = false;
                lv_image_cache_drop(&t->dsc);
                if (lv_image_get_src(img) == &t->dsc) lv_image_set_src(img, NULL);
            }
            if (lv_image_get_src(img) != &t->dsc) lv_image_set_src(img, &t->dsc);
            lv_obj_set_pos(img, (tx0 + j) * TILE - left, (ty0 + i) * TILE - top);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
        }
    }
    muse_nav_view(s_z, s_cx, s_cy, s_w, s_h);
}

static inline uint16_t sw16(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }

/* Rows of the direct frame, sampled from the grid (scaled during a zoom). */
static void fill_direct(uint8_t *dst, int stride, int row, int rows, void *arg)
{
    (void)arg;
    double inv = 1.0 / s_d.scale;
    int32_t step = (int32_t)(inv * 65536);
    for (int i = 0; i < rows; i++) {
        uint16_t *out = (uint16_t *)(dst + i * stride);
        int y = row + i, r = s_w / 2, dy = y - s_h / 2, d2 = r * r - dy * dy;
        int half = d2 > 0 ? (int)sqrtf((float)d2) + 2 : 0;
        int c0 = LV_MAX(0, s_w / 2 - half), c1 = LV_MIN(s_w, s_w / 2 + half);
        memset(out, 0, (size_t)c0 * 2);
        memset(out + c1, 0, (size_t)(s_w - c1) * 2);
        double wy = s_d.cy + (y - s_h / 2) * inv;
        int ly = (int)floor(wy), gy = (ly >> 8) - s_d.ty0, ty_in = ly & 255;
        /* x in 16.16 level px from the grid's left edge */
        int64_t fx = (int64_t)((s_d.cx + (c0 - s_w / 2) * inv - s_d.tx0 * TILE) * 65536);
        for (int x = c0; x < c1;) {
            int lx = (int)(fx >> 16), gx = lx >> 8, tx_in = lx & 255;
            const uint16_t *t = gy >= 0 && gy < GRID && gx >= 0 && gx < GRID ? s_d.t[gy][gx] : NULL;
            if (step == 65536) {
                /* Panning: whole runs, straight out of the tile. */
                int n = LV_MIN(TILE - tx_in, c1 - x);
                if (t) {
                    const uint16_t *src = t + ty_in * TILE + tx_in;
                    for (int k = 0; k < n; k++) out[x + k] = sw16(src[k]);
                } else {
                    for (int k = 0; k < n; k++) out[x + k] = s_land_sw;
                }
                x += n;
                fx += (int64_t)n << 16;
            } else {
                out[x++] = t ? sw16(t[ty_in * TILE + tx_in]) : s_land_sw;
                fx += step;
            }
        }
        /* The location dot: white ring, blue inside. */
        if (s_d.dot_x >= 0 && abs(y - s_d.dot_y) <= 11) {
            int ddy = y - s_d.dot_y;
            for (int x = LV_MAX(c0, s_d.dot_x - 11); x <= LV_MIN(c1 - 1, s_d.dot_x + 11); x++) {
                int ddx = x - s_d.dot_x, q = ddx * ddx + ddy * ddy;
                if (q <= 121) out[x] = q <= 49 ? sw16(rgb565(0x0a84ff)) : 0xffff;
            }
        }
    }
}

/* The grid of decoded tiles round (cx, cy) at the current level, kept from
 * eviction while drawn; missing ones are asked for. */
static void plan_direct(double cx, double cy, double scale)
{
    s_d.cx = cx;
    s_d.cy = cy;
    s_d.scale = scale;
    int ctx = (int)floor(cx) >> 8, cty = (int)floor(cy) >> 8;
    s_d.tx0 = ctx - GRID / 2;
    s_d.ty0 = cty - GRID / 2;
    int reach = scale >= 1 ? 1 : 2;   /* a 3x3 is enough unless zooming out */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_frame++;
    s_nwant = 0;
    for (int gy = 0; gy < GRID; gy++) {
        for (int gx = 0; gx < GRID; gx++) {
            s_d.t[gy][gx] = NULL;
            int tx = s_d.tx0 + gx, ty = s_d.ty0 + gy;
            if (abs(gx - GRID / 2) > reach || abs(gy - GRID / 2) > reach || tx < 0 || ty < 0) continue;
            slot_t *sl = lookup(s_z, (uint32_t)tx, (uint32_t)ty);
            if (sl && sl->state == 2) {
                sl->used = s_frame;
                s_d.t[gy][gx] = sl->px;
            } else if (!sl && s_nwant < WANT_MAX && scale >= 1) {
                s_want[s_nwant++] = (want_t){ s_z, (uint32_t)tx, (uint32_t)ty };
            }
        }
    }
    xSemaphoreGive(s_lock);
    if (s_nwant && s_loader) xTaskNotifyGive(s_loader);
    s_d.dot_x = -1;
    double la, lo;
    float acc;
    if (where(&la, &lo, &acc) && acc < 2000) {
        double x, y;
        geo_to_px(la, lo, s_z, &x, &y);
        s_d.dot_x = (int)((x - cx) * scale) + s_w / 2;
        s_d.dot_y = (int)((y - cy) * scale) + s_h / 2;
        if (s_d.dot_x < 0 || s_d.dot_x >= s_w) s_d.dot_x = -1;
    }
}

static void place_dot(void)
{
    double la, lo;
    float acc;
    /* Going somewhere: on the route, where you'd be by now between fixes. */
    bool guided = muse_nav_guide_pos(&la, &lo);
    if (guided) acc = 0;
    if (!guided && (!where(&la, &lo, &acc) || acc >= 2000)) {   /* a town-wide guess isn't a place to mark */
        lv_obj_add_flag(s_dot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_halo, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    double x, y;
    geo_to_px(la, lo, s_z, &x, &y);
    /* Followed when it's sure enough to be worth it, and on this pack's map. */
    uint32_t off, len;
    bool on_map = find(s_z, (uint32_t)x / TILE, (uint32_t)y / TILE, &off, &len) ||
                  find(s_z - 1, (uint32_t)x / TILE / 2, (uint32_t)y / TILE / 2, &off, &len);
    if (s_follow && acc < 500 && on_map && (fabs(x - s_cx) > 2 || fabs(y - s_cy) > 2)) {
        s_cx = x;
        s_cy = y;
        s_dirty = true;
    }
    int dx = (int)(x - s_cx), dy = (int)(y - s_cy);
    lv_obj_remove_flag(s_dot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_dot, LV_ALIGN_CENTER, dx, dy);
    /* Not from GPS: a pale circle as wide as the fix is sure. */
    double m_per_px = 156543.03 * cos(la * M_PI / 180.0) / (double)(1 << s_z);
    int r = acc > 0 ? (int)LV_MAX(16, acc / m_per_px) : 0;
    if (r > 230) r = 0;   /* wider than the screen: says nothing, hides the map */
    if (r) {
        lv_obj_set_size(s_halo, 2 * r, 2 * r);
        lv_obj_align(s_halo, LV_ALIGN_CENTER, dx, dy);
        lv_obj_remove_flag(s_halo, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_halo, LV_OBJ_FLAG_HIDDEN);
    }
}

static void leave_direct(void)
{
    s_direct = false;
    s_dirty = false;
    compose();
    place_dot();
    lv_obj_invalidate(lv_screen_active());   /* LVGL's turn again: the buttons come back */
}

static void on_timer(lv_timer_t *t)
{
    (void)t;
    if (s_direct) {
        double scale = 1;
        if (s_pinch > 0) {
            scale = LV_CLAMP(0.5f, s_pinch, 2.0f);   /* the level in hand, scaled as the fingers go */
        } else if (s_zoom_dz) {
            /* The old level scaled about the centre, until the new one takes over. */
            float k = (float)(esp_timer_get_time() - s_zoom_t0) / ZOOM_US;
            if (k >= 1) {
                double f = s_zoom_dz > 0 ? 2.0 : 0.5;
                s_cx *= f;
                s_cy *= f;
                s_z += s_zoom_dz;
                s_zoom_dz = 0;
            } else {
                k = 1 - (1 - k) * (1 - k);   /* ease out */
                scale = s_zoom_dz > 0 ? 1 + k : 1 - 0.5 * k;
            }
        } else if (!s_pressed) {
            if (fabsf(s_vx) > 0.4f || fabsf(s_vy) > 0.4f) {
                s_cx -= s_vx;
                s_cy -= s_vy;
                s_vx *= 0.92f;
                s_vy *= 0.92f;
            } else {
                s_vx = s_vy = 0;
                plan_direct(s_cx, s_cy, 1);
                bool all = true;   /* a last frame once every tile is in, then LVGL */
                for (int gy = 1; gy <= 3; gy++) for (int gx = 1; gx <= 3; gx++) all &= s_d.t[gy][gx] != NULL;
                if (all) {
                    leave_direct();
                    return;
                }
            }
        }
        plan_direct(s_cx, s_cy, scale);
        muse_board->draw_frame(0, 0, s_w, s_h, 8, fill_direct, NULL);
        static int frames;
        static int64_t since;
        int64_t now = esp_timer_get_time();
        if (!since || now - since > 2000000) since = now, frames = 0;
        if (++frames == 60) {
            ESP_LOGI(TAG, "moving at %.0f fps", 60e6 / (double)(now - since));
            since = 0;
        }
        return;
    }
    if (!s_pressed && (fabsf(s_vx) > 0.4f || fabsf(s_vy) > 0.4f)) {
        s_cx -= s_vx;
        s_cy -= s_vy;
        s_vx *= 0.9f;
        s_vy *= 0.9f;
        s_dirty = true;
    } else if (!s_pressed) {
        s_vx = s_vy = 0;
    }
    if (s_dirty) {
        s_dirty = false;
        compose();
        place_dot();
    }
}

static void on_drag(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    lv_point_t v;
    lv_indev_get_vect(lv_indev_active(), &v);
    if (c == LV_EVENT_PRESSED) {
        s_pressed = true;
        s_drag_px = 0;
        s_vx = s_vy = 0;
    } else if (c == LV_EVENT_LONG_PRESSED) {
        if (s_drag_px < 12 && !s_direct) {
            /* Directions to the spot under the finger. */
            lv_point_t p;
            lv_indev_get_point(lv_indev_active(), &p);
            double n = (double)(TILE << s_z), x = s_cx - s_w / 2 + p.x, y = s_cy - s_h / 2 + p.y;
            double lon = x / n * 360.0 - 180.0, lat = atan(sinh(M_PI * (1 - 2 * y / n))) * 180.0 / M_PI;
            muse_nav_pin(lat, lon);
        }
    } else if (c == LV_EVENT_PRESSING) {
        s_drag_px += abs(v.x) + abs(v.y);
        if (v.x || v.y) {
            s_cx -= v.x;
            s_cy -= v.y;
            s_vx = s_vx * 0.5f + v.x * 0.5f;   /* smoothed, for the fling */
            s_vy = s_vy * 0.5f + v.y * 0.5f;
            s_follow = false;
            s_dirty = true;
            if (muse_board->draw_frame && !s_zoom_dz && s_drag_px > 6) s_direct = true;
        }
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        s_pressed = false;
    }
}

#if LV_USE_GESTURE_RECOGNITION
/* Two fingers: the map scales with them, then lands on the nearest level
 * (in, out, or back where it was). */
static void on_pinch(lv_event_t *e)
{
    if (lv_event_get_gesture_type(e) != LV_INDEV_GESTURE_PINCH || !muse_board->draw_frame) return;
    lv_indev_gesture_state_t st = lv_event_get_gesture_state(e, LV_INDEV_GESTURE_PINCH);
    float scale = lv_event_get_pinch_scale(e);
    if (st == LV_INDEV_GESTURE_STATE_RECOGNIZED || st == LV_INDEV_GESTURE_STATE_ONGOING) {
        if (scale > 0) {
            s_pinch = scale;
            s_vx = s_vy = 0;
            s_direct = true;
        }
    } else if (st == LV_INDEV_GESTURE_STATE_ENDED || st == LV_INDEV_GESTURE_STATE_CANCELED) {
        float sc = s_pinch;
        s_pinch = 0;
        int dz = sc >= 1.41f ? 1 : sc > 0 && sc <= 0.71f ? -1 : 0;
        int z = s_z + dz;
        if (dz && z >= s_zmin && z <= LV_MIN(s_zmax + 1, 17)) {
            double f = dz > 0 ? 2.0 : 0.5;
            s_cx *= f;
            s_cy *= f;
            s_z = z;
        }
        s_follow = false;
    }
}
#endif

static void zoom(int dz)
{
    int z = s_z + dz;
    if (z < s_zmin || z > LV_MIN(s_zmax + 1, 17) || s_zoom_dz) return;
    if (muse_board->draw_frame) {
        s_zoom_dz = dz;   /* on_timer animates it, then lands on the new level */
        s_zoom_t0 = esp_timer_get_time();
        s_vx = s_vy = 0;
        s_direct = true;
        return;
    }
    double f = dz > 0 ? 2.0 : 0.5;
    s_cx *= f;
    s_cy *= f;
    s_z = z;
    s_vx = s_vy = 0;
    s_dirty = true;
}

static void on_zoom(lv_event_t *e) { zoom((int)(intptr_t)lv_event_get_user_data(e)); }

/* Night between sunset and sunrise, from the weather's times (else 7 PM to 7 AM). */
static bool is_night(void)
{
    struct tm tm;
    if (!muse_clock_now(&tm)) return false;
    int m = tm.tm_hour * 60 + tm.tm_min, rise = 7 * 60, set = 19 * 60;
    static buddy_weather_t w;
    if (buddy_weather_get(&w) && w.sunrise_min >= 0 && w.sunset_min >= 0) {
        rise = w.sunrise_min;
        set = w.sunset_min;
    }
    return m < rise || m >= set;
}

static void on_search_btn(lv_event_t *e)
{
    (void)e;
    muse_nav_search();
}

static void toast(const char *text, int ms)
{
    if (!s_toast) return;
    lv_label_set_text(lv_obj_get_child(s_toast, 0), text);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_toast);
    s_toast_until = esp_timer_get_time() + ms * 1000LL;
}

/* The map back on here, following it, as close in as a street. */
static bool go_here(void)
{
    double la, lo;
    float acc;
    if (!where(&la, &lo, &acc) || acc >= 2000) return false;
    int z = s_z < 15 ? LV_CLAMP(s_zmin, 15, s_zmax + 1) : s_z;
    double x, y;
    geo_to_px(la, lo, z, &x, &y);
    uint32_t off, len;
    if (!find(z, (uint32_t)x / TILE, (uint32_t)y / TILE, &off, &len) &&
        !find(z - 1, (uint32_t)x / TILE / 2, (uint32_t)y / TILE / 2, &off, &len)) {
        toast("You're off these maps", 2500);
        return true;
    }
    s_z = z;
    s_cx = x;
    s_cy = y;
    s_follow = true;
    s_vx = s_vy = 0;
    s_dirty = true;
    return true;
}

/* The arrow: back to here (a fresh look round first if the last is stale). */
static void on_locate(lv_event_t *e)
{
    (void)e;
    if (s_direct) return;
    muse_locate_request_within(15);
    s_follow = true;
    if (!go_here()) {
        toast("Finding you...", 8000);
        s_finding_until = esp_timer_get_time() + 20000000;   /* a fix that comes in meanwhile is gone to */
    }
}

/* Directions under way: the map follows here, at z. */
static void follow(int z)
{
    z = LV_CLAMP(s_zmin, z, s_zmax + 1);
    double f = ldexp(1.0, z - s_z);
    s_cx *= f;
    s_cy *= f;
    s_z = z;
    s_follow = true;
    s_vx = s_vy = 0;
    s_dirty = true;
    go_here();
}

/* A place picked (search, Muse): the map goes there, close in. */
static void focus(double lat, double lon)
{
    s_z = LV_CLAMP(s_zmin, 15, s_zmax);
    geo_to_px(lat, lon, s_z, &s_cx, &s_cy);
    s_follow = false;
    s_vx = s_vy = 0;
    s_dirty = true;
}

bool muse_map_is_open(void) { return s_img != NULL; }

/* Where directions start: here if known to 2 km, else the weather's place. */
static bool nav_origin(double *lat, double *lon, bool *precise)
{
    float acc;
    if (where(lat, lon, &acc) && acc < 2000) {
        *precise = acc < 300;
        return true;
    }
    static buddy_weather_t w;
    if (buddy_weather_get(&w) && (w.lat || w.lon)) {
        *lat = w.lat;
        *lon = w.lon;
        *precise = false;
        return true;
    }
    return false;
}

void muse_map_build(lv_obj_t *page)
{
    const bui_theme_t *t = bui_theme();
    s_w = lv_obj_get_width(lv_screen_active());
    s_h = lv_obj_get_height(lv_screen_active());
    s_night = is_night();
    s_land = rgb565(s_night ? 0x1c2028 : 0xf2efe9);
    s_land_sw = sw16(s_land);
    s_direct = s_pressed = false;
    s_zoom_dz = 0;
    s_pinch = 0;
    /* The home pages' pictures (muse_scroll) go first: the tiles and a
     * route need the PSRAM, and they were only let go on the next frame,
     * after the tiles had found too little. Then a route's memory, in one
     * piece, leaving room for the tiles a view needs. */
    ESP_LOGI(TAG, "opening: %u KB PSRAM free (%u KB in one piece)", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    muse_scroll_pause(true);
    /* Where you are picks the region (GPS, else the Wi-Fi fix, else the
     * weather's place). */
    double here_lat = 0, here_lon = 0;
    float here_acc;
    static buddy_weather_t wx;
    bool have = where(&here_lat, &here_lon, &here_acc) && here_acc < 50000;
    if (!have && buddy_weather_get(&wx) && (wx.lat || wx.lon)) {
        here_lat = wx.lat;
        here_lon = wx.lon;
        have = true;
    }
    const bool pack = pick_pack(s_night, have, here_lat, here_lon);
    /* The pack's open: a route's memory now, in one piece, from what's
     * left beyond the tiles a view needs (muse_nav_reserve). */
    if (pack) muse_nav_reserve((size_t)MIN_SLOTS * TILE * TILE * 2);
    /* Tile slots: up to SLOTS while SLOT_RESERVE stays free (a route needs
     * room too), and never fewer than a view needs. */
    s_nslots = 0;
    for (int i = 0; pack && i < SLOTS; i++) {
        slot_t *sl = &s_slot[i];
        bool spare = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > TILE * TILE * 2 + SLOT_RESERVE;
        if (!sl->px && (i < MIN_SLOTS || spare)) sl->px = heap_caps_malloc(TILE * TILE * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!sl->px) break;
        sl->state = 0;
        sl->fresh = false;
        sl->dsc = (lv_image_dsc_t){
            .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = TILE, .h = TILE, .stride = TILE * 2 },
            .data_size = TILE * TILE * 2,
            .data = (const uint8_t *)sl->px,
        };
        s_nslots = i + 1;
    }
    bool ok = pack && s_nslots >= MIN_SLOTS;
    if (pack) {
        ESP_LOGI(TAG, "%d tile slots, %u KB left", s_nslots, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    }
    if (pack && !ok) {
        for (int i = 0; i < SLOTS; i++) {   /* not enough for a view: give back what it got */
            heap_caps_free(s_slot[i].px);
            s_slot[i] = (slot_t){ 0 };
        }
        s_nslots = 0;
    }
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    lv_obj_set_style_bg_color(page, lv_color_hex(s_night ? 0x1c2028 : 0xf2efe9), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    if (!ok) {
        s_hint = bui_text(page, BUI_SUBHEADLINE, t->secondary_label, pack ? "Not enough memory for the map" : "No maps on the card");
        lv_obj_center(s_hint);
        return;
    }
    lv_obj_add_flag(lv_obj_get_child(page, 0), LV_OBJ_FLAG_HIDDEN);   /* the map says it all */
    /* A screen-sized layer that takes the drags, holding the tile images. */
    s_img = lv_obj_create(page);
    lv_obj_remove_style_all(s_img);
    lv_obj_set_size(s_img, s_w, s_h);
    lv_obj_add_flag(s_img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(s_img, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(s_img, on_drag, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_img, on_drag, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_img, on_drag, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_img, on_drag, LV_EVENT_LONG_PRESSED, NULL);
#if LV_USE_GESTURE_RECOGNITION
    lv_obj_add_event_cb(s_img, on_pinch, LV_EVENT_GESTURE, NULL);
#endif
    lv_obj_add_event_cb(s_img, on_drag, LV_EVENT_PRESS_LOST, NULL);
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            lv_obj_t *im = s_tile[i][j] = lv_image_create(s_img);
            lv_obj_remove_flag(im, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(im, LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_move_background(s_img);

    s_halo = lv_obj_create(page);
    lv_obj_remove_style_all(s_halo);
    lv_obj_remove_flag(s_halo, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(s_halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_halo, lv_color_hex(0x0a84ff), 0);
    lv_obj_set_style_bg_opa(s_halo, LV_OPA_20, 0);
    lv_obj_set_style_border_color(s_halo, lv_color_hex(0x0a84ff), 0);
    lv_obj_set_style_border_opa(s_halo, LV_OPA_50, 0);
    lv_obj_set_style_border_width(s_halo, 2, 0);
    lv_obj_add_flag(s_halo, LV_OBJ_FLAG_HIDDEN);
    s_dot = lv_obj_create(page);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 22, 22);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(0x0a84ff), 0);
    lv_obj_set_style_border_width(s_dot, 4, 0);
    lv_obj_set_style_border_color(s_dot, lv_color_white(), 0);
    lv_obj_add_flag(s_dot, LV_OBJ_FLAG_HIDDEN);

    uint32_t btn_bg = s_night ? 0x2c2c2e : 0xffffff, btn_fg = s_night ? 0xffffff : 0x1c1c1e;
    lv_obj_align(bui_round_button(page, LV_SYMBOL_PLUS, 54, btn_bg, btn_fg, on_zoom, (void *)1), LV_ALIGN_CENTER, 178, -34);
    lv_obj_align(bui_round_button(page, LV_SYMBOL_MINUS, 54, btn_bg, btn_fg, on_zoom, (void *)-1), LV_ALIGN_CENTER, 178, 34);
    s_attr = bui_text(page, BUI_CAPTION, s_night ? 0x8e8e93 : 0x6c6c70, "\xC2\xA9 OpenStreetMap");
    lv_obj_align(s_attr, LV_ALIGN_BOTTOM_MID, 0, -14);
    muse_nav_build(page, s_night, nav_origin);
    muse_nav_set_focus(focus);
    muse_nav_set_follow(follow);
    lv_obj_move_foreground(s_halo);   /* here over the route line, which went in after it */
    lv_obj_move_foreground(s_dot);
    /* Search: the magnifier, left, opposite the zoom. */
    lv_obj_t *sb = lv_button_create(page);
    lv_obj_remove_style_all(sb);
    lv_obj_set_size(sb, 54, 54);
    lv_obj_set_style_radius(sb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(sb, lv_color_hex(btn_bg), 0);
    lv_obj_set_style_bg_opa(sb, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(sb, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_align(sb, LV_ALIGN_CENTER, -178, -34);
    lv_obj_add_event_cb(sb, on_search_btn, LV_EVENT_CLICKED, NULL);
    lv_obj_t *si = lv_image_create(sb);
    lv_image_set_src(si, &bui_glyph_search);
    lv_obj_set_style_image_recolor_opa(si, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(si, lv_color_hex(btn_fg), 0);
    lv_obj_center(si);
    /* Here: the arrow under it, blue while the map is following here. */
    s_btn_fg = btn_fg;
    s_loc_shown = -1;
    s_loc = bui_round_button(page, LV_SYMBOL_GPS, 54, btn_bg, btn_fg, on_locate, NULL);
    lv_obj_align(s_loc, LV_ALIGN_CENTER, -178, 34);
    s_toast = lv_obj_create(page);
    lv_obj_remove_style_all(s_toast);
    lv_obj_add_flag(s_toast, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(s_toast, 16, 0);
    lv_obj_set_style_pad_ver(s_toast, 8, 0);
    lv_obj_set_style_radius(s_toast, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(btn_bg), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_toast, 14, 0);
    lv_obj_set_style_shadow_opa(s_toast, LV_OPA_30, 0);
    bui_text(s_toast, BUI_SUBHEADLINE, btn_fg, "");
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, 40);

    /* Where to start: here (GPS, else the Wi-Fi fix), else the weather's
     * place, else the pack's middle. */
    s_z = LV_CLAMP(s_zmin, 15, s_zmax);
    muse_locate_request();
    double la, lo;
    float acc;
    bool here = where(&la, &lo, &acc) && acc < 2000;   /* a town-wide guess isn't "here" */
    static buddy_weather_t w;
    if (here) {
        geo_to_px(la, lo, s_z, &s_cx, &s_cy);
    } else if (buddy_weather_get(&w) && (w.lat || w.lon)) {
        geo_to_px(w.lat, w.lon, s_z, &s_cx, &s_cy);
    } else {
        const range_t *r = &s_ranges[s_nranges - 1];
        s_z = r->z;
        s_cx = (r->x0 + r->w / 2.0) * TILE;
        s_cy = (r->y0 + r->h / 2.0) * TILE;
    }
    uint32_t off, len;
    if (!find(s_z, (uint32_t)s_cx / TILE, (uint32_t)s_cy / TILE, &off, &len)) {
        /* Not on this pack's map (none on the card has here): its middle, at
         * its closest zoom, and say so. */
        if (here || (w.lat || w.lon)) toast("No map for where you are", 4000);
        const range_t *r = &s_ranges[s_nranges - 1];
        s_z = r->z;
        s_cx = (r->x0 + r->w / 2.0) * TILE;
        s_cy = (r->y0 + r->h / 2.0) * TILE;
    }
    s_follow = true;   /* until a drag: a fix that comes in moves the view to it */
    s_vx = s_vy = 0;
    s_stop = false;
    if (!s_loader) {
        xTaskCreatePinnedToCoreWithCaps(loader_task, "map_load", 6144, NULL, 3, &s_loader, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    s_dirty = true;
    s_timer = lv_timer_create(on_timer, 16, NULL);
}

void muse_map_tick(void)
{
    if (!s_img) return;
    muse_nav_tick();
    muse_locate_request();   /* every couple of minutes at most */
    if (!s_direct) place_dot();
    int64_t now = esp_timer_get_time();
    if (s_toast_until && now > s_toast_until) {
        s_toast_until = 0;
        lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_finding_until) {
        if (now > s_finding_until) {
            s_finding_until = 0;
            toast("Can't find you here", 2500);
        } else if (go_here()) {
            s_finding_until = 0;
            s_toast_until = now;   /* found: the toast goes */
        }
    }
    /* The arrow is blue while the map is on here. */
    double la, lo;
    float acc;
    bool on = s_follow && where(&la, &lo, &acc) && acc < 2000;
    if (on != s_loc_shown) {
        s_loc_shown = on;
        lv_obj_set_style_text_color(lv_obj_get_child(s_loc, 0), lv_color_hex(on ? 0x0a84ff : s_btn_fg), 0);
    }
}

void muse_map_close(void)
{
    muse_nav_close();
    if (s_img) lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);   /* nothing draws the tiles once they're freed */
    if (s_timer) lv_timer_delete(s_timer);
    s_timer = NULL;
    s_img = s_dot = s_halo = s_hint = s_attr = s_loc = s_toast = NULL;
    s_toast_until = s_finding_until = 0;
    s_stop = true;
    if (s_loader) xTaskNotifyGive(s_loader);
    for (int i = 0; i < 200 && s_loader; i++) vTaskDelay(pdMS_TO_TICKS(10));   /* it's mid-tile at most */
    for (int i = 0; i < SLOTS; i++) {
        if (s_slot[i].px) lv_image_cache_drop(&s_slot[i].dsc);
        heap_caps_free(s_slot[i].px);
        s_slot[i] = (slot_t){ 0 };
    }
    s_nslots = 0;
    pack_close();
    memset(s_tile, 0, sizeof(s_tile));
}

/* Bench: what the map is doing. */
void muse_map_debug(void)
{
    int ready = 0, loading = 0;
    for (int i = 0; i < SLOTS; i++) {
        ready += s_slot[i].state == 2;
        loading += s_slot[i].state == 1;
    }
    int shown = 0;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) shown += s_tile[i][j] && !lv_obj_has_flag(s_tile[i][j], LV_OBJ_FLAG_HIDDEN);
    printf("@map z%d centre %.0f,%.0f direct=%d zoom=%d pressed=%d frame=%u slots ready=%d loading=%d want=%d shown=%d loader=%d\n",
           s_z, s_cx, s_cy, s_direct, s_zoom_dz, s_pressed, (unsigned)s_frame, ready, loading, s_nwant, shown,
           s_loader != NULL);
    fflush(stdout);
}

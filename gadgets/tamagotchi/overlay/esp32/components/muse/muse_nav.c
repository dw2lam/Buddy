/*
 * Directions in Maps, offline: a long press drops a pin, a card offers
 * driving, walking or cycling, and the route (core/buddy_route over the
 * card's ontario-{car,foot,bike}.rpk) is drawn over the map with its time and
 * distance; a tap on the card lists the turns.
 *
 *            ( 24 min · 5.8 km )
 *       (car)  (walk)  (bike)  (x)
 *
 * The route is worked out on a task of its own (a fraction of a second, a
 * few hundred 4 KB reads), in a 740 KB arena that's freed as soon as the
 * route is copied out. It starts here: GPS, else a Wi-Fi fix sure to 2 km,
 * else the weather's place (the card says it's approximate).
 *
 * Go starts turn by turn: the map follows here, a banner at the top shows the
 * next turn (its arrow, how far, onto where) and a bar at the bottom the time
 * and distance left and when you'll be there. Where you are is matched to the
 * route twice a second (GPS; without it a Wi-Fi fix every 20 s or so, which
 * is only good enough for walking): the turns tick off as they're passed, a
 * few fixes in a row well off the route find a new one from where you are,
 * and near the end it says you've arrived.
 */
#include "muse_nav.h"
#include "muse_map.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "buddy_route.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "muse_clock.h"
#include "muse_locate.h"
#include "muse_say.h"
#include "muse_settings.h"
#include "muse_qwerty.h"
#include "muse_settings_ui.h"
#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MAP_DIR "/sdcard/Maps"
#define MAX_PTS 6000
#define MAX_STEPS 160
#define MAX_DRAW 700
#define CACHE_BLOCKS 64
#define MAX_NODES 16000
#define CARD_W 300
#define BTN 52

static const char *TAG = "muse_nav";

static lv_obj_t *s_page, *s_card, *s_info, *s_mode_btn[3], *s_line, *s_pin, *s_steps;
static lv_point_precise_t *s_draw;
static buddy_route_pt_t *s_pts;
static buddy_route_step_t *s_stepv;
static volatile int s_npts, s_nsteps;
static volatile uint32_t s_dist, s_time;
static volatile int s_state;   /* 0 none, 1 working, 2 done, 3 failed */
static volatile int s_route_gen;   /* +1 for each route found */
static int s_cum_gen = -1;         /* the route s_cum was measured on */
static char s_err[48];
static double s_dlat, s_dlon;   /* the pin */
static bool s_has_pin, s_night, s_approx;
static int s_mode = -1, s_shown_state = -1;
static TaskHandle_t s_task;
static muse_nav_origin_fn s_origin;
static int s_z, s_w, s_h;
static double s_cx, s_cy;

/* Turn by turn (Go). */
static muse_nav_follow_fn s_follow;
static lv_obj_t *s_go, *s_banner, *s_b_icon, *s_b_body, *s_b_head, *s_b_dot, *s_b_dist, *s_b_text, *s_bar, *s_bar_main,
    *s_bar_sub;
static lv_point_precise_t s_body_pts[8], s_head_pts[3];
static float *s_cum;            /* metres along the route to each point */
static bool s_going, s_rerouting, s_arrived;
static int s_gi;                /* the route segment last matched */
static int s_off, s_shown_step = -2;
/* Between fixes (Wi-Fi's come every 15-20 s), where you'd be by now: the last
 * fix's place along the route, moved on at the speed the fixes have shown. */
static double s_fix_lat, s_fix_lon;
static float s_fix_along, s_speed, s_pred_along = -1;
static bool s_speed_known;
static int64_t s_fix_at;
static bool s_zoomed;            /* in close for the turn coming */
static int s_zoom_step = -1;
static int s_said_step = -1, s_said_lvl;   /* spoken prompts: the step, and how close it was told */
static lv_obj_t *s_voice_btn;
static int64_t s_guide_at, s_reroute_at;

static const char *const PACK_SUFFIX[3] = { "-car.rpk", "-foot.rpk", "-bike.rpk" };

static void geo_to_px(double lat, double lon, int z, double *x, double *y)
{
    double n = 256.0 * (double)(1 << z);
    *x = (lon + 180.0) / 360.0 * n;
    double r = lat * M_PI / 180.0;
    *y = (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * n;
}

static bool pack_path(int mode, char *out, size_t n)
{
    /* The route pack of the region the map shows, if the card has it. */
    const char *region = muse_map_region();
    if (region[0]) {
        snprintf(out, n, MAP_DIR "/%s%s", region, PACK_SUFFIX[mode]);
        FILE *f = fopen(out, "rb");
        if (f) {
            fclose(f);
            return true;
        }
    }
    DIR *d = opendir(MAP_DIR);
    if (!d) return false;
    struct dirent *e;
    bool ok = false;
    size_t sl = strlen(PACK_SUFFIX[mode]);
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l > sl && !strcasecmp(e->d_name + l - sl, PACK_SUFFIX[mode])) {
            snprintf(out, n, MAP_DIR "/%s", e->d_name);
            ok = true;
            break;
        }
    }
    closedir(d);
    return ok;
}

/* ---- the route, on its own task ---- */

typedef struct {
    int mode;
    double flat, flon, tlat, tlon;
} job_t;

#define ARENA_MARGIN (64 * 1024)   /* left for the rest of the app while it plans */
#define ARENA_CAP (360 * 1024)     /* set aside at most: ~10,000 nodes, Stratford to Kitchener and on */
#define ARENA_KEEP (192 * 1024)    /* left over the tiles, for their pieces */

/* The route's arena, set aside when Maps opens (muse_nav_reserve), before
 * the tiles take PSRAM and leave it in pieces too small for one: a route
 * found later used to fail "not enough memory" with plenty free in all. */
static void *s_arena;
static size_t s_arena_size;

/* Search nodes and cache blocks for an arena of `spare` bytes (see route_task). */
static void arena_shape(size_t spare, uint16_t *blocks_out, uint32_t *nodes_out)
{
    uint32_t nodes = 16000;
    uint16_t blocks = 16;
    while (nodes > 3000 && buddy_route_mem_size(blocks, nodes) > spare) {
        nodes -= 1000;
        if (blocks > 6) blocks -= 2;
    }
    while (blocks < 64 && buddy_route_mem_size(blocks + 4, nodes) <= spare) blocks += 4;
    while (blocks == 64 && nodes < 24000 && buddy_route_mem_size(blocks, nodes + 1000) <= spare) nodes += 1000;
    *blocks_out = blocks;
    *nodes_out = nodes;
}

bool muse_nav_reserve(size_t keep_free)
{
    if (s_arena) return true;
    /* Whatever's left once keep_free (the tiles) and a margin are kept, up
     * to a region-wide one: 14,000 nodes reach Toronto from Waterloo by car,
     * 3,000 still cross a town. */
    size_t free_now = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* Capped, and with room over keep_free: PSRAM is in pieces, and the
     * tiles need theirs whole (128 KB each). */
    size_t spare = free_now > keep_free + ARENA_KEEP ? free_now - keep_free - ARENA_KEEP : 0;
    if (spare > ARENA_CAP) spare = ARENA_CAP;
    if (spare > big) spare = big;
    uint16_t blocks;
    uint32_t nodes;
    arena_shape(spare, &blocks, &nodes);
    size_t size = buddy_route_mem_size(blocks, nodes);
    if (size <= spare) {
        s_arena = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_arena) {
            s_arena_size = size;
            ESP_LOGI(TAG, "route arena set aside: %u KB (%u nodes)", (unsigned)(size / 1024), (unsigned)nodes);
            return true;
        }
    }
    ESP_LOGW(TAG, "no route arena set aside (%u KB free)", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    return false;
}

static void arena_release(void)
{
    heap_caps_free(s_arena);
    s_arena = NULL;
    s_arena_size = 0;
}

static void route_task(void *arg)
{
    job_t j = *(job_t *)arg;
    heap_caps_free(arg);
    char path[96];
    /* The arena, sized to what PSRAM has to spare in one piece: search nodes
     * first (they set how far a route can reach: Toronto to Waterloo by car
     * needs ~12,600), then block cache (it only saves card reads), then more
     * nodes. Maps open leaves ~0.5-0.7 MB; fixed sizes used to fall back to a
     * 12,000-node arena there, and a 114 km drive failed. */
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint32_t nodes;
    uint16_t blocks;
    size_t mem_size;
    void *mem;
    bool own = !s_arena;   /* the one set aside, else one made now */
    if (!own) {
        arena_shape(s_arena_size, &blocks, &nodes);
        mem_size = s_arena_size;
        mem = s_arena;
    } else {
        arena_shape(big > ARENA_MARGIN ? big - ARENA_MARGIN : 0, &blocks, &nodes);
        mem_size = buddy_route_mem_size(blocks, nodes);
        mem = heap_caps_malloc(mem_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    buddy_route_t *r = NULL;
    int err = !pack_path(j.mode, path, sizeof(path)) ? BUDDY_ROUTE_ERR_IO
              : !mem                                  ? BUDDY_ROUTE_ERR_NOMEM
                                                      : buddy_route_open(&r, path, mem, mem_size, blocks);
    ESP_LOGI(TAG, "route arena %u KB (%u blocks, %u nodes; %u KB free in one piece)", (unsigned)(mem_size / 1024),
             (unsigned)blocks, (unsigned)nodes, (unsigned)(big / 1024));
    buddy_route_pos_t from, to;
    buddy_route_result_t res = { .pts = s_pts, .max_pts = MAX_PTS, .steps = s_stepv, .max_steps = MAX_STEPS };
    if (!err) err = buddy_route_snap(r, j.flat, j.flon, 3000, &from);
    if (!err) err = buddy_route_snap(r, j.tlat, j.tlon, 1000, &to);
    if (!err) err = buddy_route_find(r, &from, &to, NULL, &res);
    if (r) buddy_route_close(r);
    if (own) heap_caps_free(mem);
    if (err) {
        snprintf(s_err, sizeof(s_err), "%s", err == BUDDY_ROUTE_ERR_NOT_FOUND ? "No road near there"
                                         : err == BUDDY_ROUTE_ERR_NO_ROUTE    ? "No way there"
                                         : err == BUDDY_ROUTE_ERR_IO          ? "No directions on the card"
                                         : err == BUDDY_ROUTE_ERR_LIMIT && j.mode ? "Too far to plan on foot or by bike"
                                         : err == BUDDY_ROUTE_ERR_LIMIT       ? "Too far to plan with the memory free"
                                                                              : buddy_route_err_str(err));
        ESP_LOGW(TAG, "route: %s", buddy_route_err_str(err));
        s_state = 3;
    } else {
        s_npts = (int)res.npts;
        s_nsteps = res.nsteps;
        s_dist = res.dist_m;
        s_time = res.time_s;
        ESP_LOGI(TAG, "route: %.1f km, %u min, %u steps, %u block reads", res.dist_m / 1000.0,
                 (unsigned)(res.time_s / 60), (unsigned)res.nsteps, (unsigned)res.stats.block_reads);
        s_route_gen++;
        s_state = 2;
    }
    s_task = NULL;
    vTaskDeleteWithCaps(NULL);
}

static void start_route(int mode)
{
    if (s_task || !s_has_pin) return;
    double flat, flon;
    bool precise = false;
    if (!s_origin || !s_origin(&flat, &flon, &precise)) {
        snprintf(s_err, sizeof(s_err), "Where you are isn't known yet");
        s_state = 3;
        return;
    }
    s_approx = !precise;
    job_t *j = heap_caps_malloc(sizeof(*j), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!j) return;
    *j = (job_t){ mode, flat, flon, s_dlat, s_dlon };
    s_mode = mode;
    s_state = 1;
    s_npts = 0;
    if (xTaskCreatePinnedToCoreWithCaps(route_task, "route", 8192, j, 3, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        heap_caps_free(j);
        s_task = NULL;
        s_state = 3;
        snprintf(s_err, sizeof(s_err), "Not enough memory");
    }
}

/* ---- the card ---- */

static uint32_t fg(void) { return s_night ? 0xffffff : 0x1c1c1e; }
static uint32_t card_bg(void) { return s_night ? 0x2c2c2e : 0xffffff; }

static void paint_modes(void)
{
    for (int i = 0; i < 3; i++) {
        bool on = i == s_mode;
        lv_obj_set_style_bg_color(s_mode_btn[i], lv_color_hex(on ? 0x0a84ff : (s_night ? 0x3a3a3c : 0xe5e5ea)), 0);
        lv_obj_set_style_image_recolor(lv_obj_get_child(s_mode_btn[i], 0), lv_color_hex(on ? 0xffffff : fg()), 0);
    }
}

static void on_mode(lv_event_t *e)
{
    start_route((int)(intptr_t)lv_event_get_user_data(e));
    paint_modes();
}

static void clear_route(void)
{
    s_has_pin = false;
    s_state = 0;
    s_npts = 0;
    s_mode = -1;
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_pin, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_line, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_go, LV_OBJ_FLAG_HIDDEN);
}

static void on_clear(lv_event_t *e)
{
    (void)e;
    if (!s_task) clear_route();
}

static void close_steps(lv_event_t *e)
{
    (void)e;
    if (s_steps) lv_obj_delete_async(s_steps);
    s_steps = NULL;
}

static const char *arrow(int turn)
{
    switch (turn) {
    case BUDDY_ROUTE_LEFT:
    case BUDDY_ROUTE_SHARP_LEFT:
    case BUDDY_ROUTE_SLIGHT_LEFT: return LV_SYMBOL_LEFT;
    case BUDDY_ROUTE_RIGHT:
    case BUDDY_ROUTE_SHARP_RIGHT:
    case BUDDY_ROUTE_SLIGHT_RIGHT: return LV_SYMBOL_RIGHT;
    case BUDDY_ROUTE_UTURN: return LV_SYMBOL_REFRESH;
    case BUDDY_ROUTE_ROUNDABOUT: return LV_SYMBOL_LOOP;
    case BUDDY_ROUTE_ARRIVE: return LV_SYMBOL_GPS;
    default: return LV_SYMBOL_UP;
    }
}

/* The turns, as a list over the map. */
static void on_show_steps(lv_event_t *e)
{
    (void)e;
    if (s_state != 2 || s_steps) return;
    s_steps = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_steps);
    lv_obj_set_size(s_steps, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_steps, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_steps, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_steps, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s_steps, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_steps, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(s_steps, 56, 0);
    lv_obj_set_style_pad_bottom(s_steps, 110, 0);
    lv_obj_set_style_pad_row(s_steps, 6, 0);
    lv_obj_set_scroll_dir(s_steps, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_steps, LV_SCROLLBAR_MODE_OFF);
    char b[96];
    snprintf(b, sizeof(b), "%u min - %.1f km", (unsigned)((s_time + 59) / 60), s_dist / 1000.0);
    bui_text(s_steps, BUI_HEADLINE, 0xffffff, b);
    for (int i = 0; i < s_nsteps; i++) {
        const buddy_route_step_t *st = &s_stepv[i];
        lv_obj_t *row = lv_obj_create(s_steps);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 330, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1c1c1e), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 16, 0);
        lv_obj_set_style_pad_all(row, 12, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *a = lv_label_create(row);
        lv_label_set_text(a, arrow(st->turn));
        lv_obj_set_style_text_color(a, lv_color_hex(0x0a84ff), 0);
        lv_obj_set_style_text_font(a, &lv_font_montserrat_28, 0);
        lv_obj_align(a, LV_ALIGN_LEFT_MID, 0, 0);
        buddy_route_step_text(st, b, sizeof(b));
        lv_obj_t *t = bui_text(row, BUI_BODY, 0xffffff, b);
        lv_obj_set_width(t, 230);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 44, 0);
        if (st->turn != BUDDY_ROUTE_ARRIVE) {
            if (st->dist_m >= 1000) snprintf(b, sizeof(b), "%.1f km", st->dist_m / 1000.0);
            else snprintf(b, sizeof(b), "%u m", (unsigned)((st->dist_m + 5) / 10 * 10));
            lv_obj_t *dl = bui_text(row, BUI_FOOTNOTE, 0x8e8e93, b);
            lv_obj_align_to(dl, t, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 4);
        }
    }
    lv_obj_t *done = lv_button_create(s_steps);
    lv_obj_remove_style_all(done);
    lv_obj_set_size(done, 136, 44);   /* the list's last row: never over a turn */
    lv_obj_set_style_radius(done, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(done, lv_color_hex(0x0a84ff), 0);
    lv_obj_set_style_bg_opa(done, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(done, close_steps, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(done, BUI_HEADLINE, 0xffffff, "Done"));
}

static lv_obj_t *round_btn(lv_obj_t *parent, const lv_image_dsc_t *g, int x, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, BTN, BTN);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(s_night ? 0x3a3a3c : 0xe5e5ea), 0);
    lv_obj_set_style_opa(b, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 4);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, x, -12);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    lv_obj_t *i = lv_image_create(b);
    lv_image_set_src(i, g);
    lv_obj_set_style_image_recolor_opa(i, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(i, lv_color_hex(fg()), 0);
    lv_obj_center(i);
    return b;
}

/* ---- finding a place by name: OpenStreetMap's Nominatim, within the maps' box ---- */

#define FOUND_MAX 5
typedef struct {
    char name[48];
    char where[64];
    double lat, lon;
} found_t;

static found_t s_found[FOUND_MAX];
static volatile int s_nfound;
static volatile bool s_found_new, s_searching;
static char s_query[96];
static lv_obj_t *s_sheet, *s_sheet_ta, *s_list;
static muse_nav_focus_fn s_focus;

/* The request from Muse, waiting for the UI (muse_nav_poll). */
static portMUX_TYPE s_req_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    bool pending, searching, routing;
    char dest[96];
    int mode;
    muse_nav_done_fn done;
    void *ctx;
} s_req;

static void url_encode(const char *in, char *out, size_t n)
{
    size_t k = 0;
    for (const unsigned char *c = (const unsigned char *)in; *c && k + 4 < n; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '.') {
            out[k++] = (char)*c;
        } else if (*c == ' ') {
            out[k++] = '+';
        } else {
            k += (size_t)snprintf(out + k, n - k, "%%%02X", *c);
        }
    }
    out[k] = 0;
}

/* Blocking (a task's own): up to FOUND_MAX places for `q`; -1 on a network failure. */
static int nominatim(const char *q, found_t *out)
{
    char enc[200], url[400], box[96] = "";
    url_encode(q, enc, sizeof(enc));
    /* Only places on the map that's open (its region's box): routes can't
     * leave it. */
    double b[4];
    if (muse_map_box(b)) snprintf(box, sizeof(box), "&viewbox=%.2f,%.2f,%.2f,%.2f&bounded=1", b[1], b[2], b[3], b[0]);
    snprintf(url, sizeof(url),
             "https://nominatim.openstreetmap.org/search?q=%s&format=jsonv2&limit=%d&addressdetails=0%s",
             enc, FOUND_MAX, box);
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 10000,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
        .user_agent = "BuddyGadget/1.0 (ESP32 offline maps)",   /* Nominatim asks every app to name itself */
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    int n = -1;
    char *body = NULL;
    esp_err_t oe = esp_http_client_open(c, 0);
    int status = oe == ESP_OK && esp_http_client_fetch_headers(c) >= 0 ? esp_http_client_get_status_code(c) : -1;
    if (status != 200) {
        ESP_LOGW(TAG, "search: %s, HTTP %d (%u KB free, %u KB in one piece)", esp_err_to_name(oe), status,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    }
    if (status == 200) {
        const int MAX = 24 * 1024;
        body = heap_caps_malloc(MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        int len = 0, r;
        while (body && (r = esp_http_client_read(c, body + len, MAX - 1 - len)) > 0) len += r;
        if (body) body[len] = 0;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    cJSON *j = body ? cJSON_Parse(body) : NULL;
    if (cJSON_IsArray(j)) {
        n = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, j) {
            if (n >= FOUND_MAX) break;
            const cJSON *la = cJSON_GetObjectItem(it, "lat"), *lo = cJSON_GetObjectItem(it, "lon");
            const cJSON *nm = cJSON_GetObjectItem(it, "name"), *dn = cJSON_GetObjectItem(it, "display_name");
            if (!cJSON_IsString(la) || !cJSON_IsString(lo) || !cJSON_IsString(dn)) continue;
            found_t *f = &out[n++];
            f->lat = atof(la->valuestring);
            f->lon = atof(lo->valuestring);
            const char *d = dn->valuestring;
            const char *first = cJSON_IsString(nm) && nm->valuestring[0] ? nm->valuestring : d;
            snprintf(f->name, sizeof(f->name), "%.*s", (int)strcspn(first, ","), first);
            const char *rest = strchr(d, ',');   /* "CN Tower, 290, Bremner Boulevard, ..." -> the rest */
            snprintf(f->where, sizeof(f->where), "%s", rest ? rest + 2 : "");
        }
    }
    cJSON_Delete(j);
    free(body);
    return n;
}

static void search_task(void *arg)
{
    (void)arg;
    s_nfound = nominatim(s_query, s_found);
    s_searching = false;
    s_found_new = true;
    vTaskDeleteWithCaps(NULL);
}

static bool start_search(const char *q)
{
    if (s_searching) return false;
    snprintf(s_query, sizeof(s_query), "%s", q);
    s_searching = true;
    s_found_new = false;
    if (xTaskCreatePinnedToCoreWithCaps(search_task, "nav_find", 8192, NULL, 3, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_searching = false;
        return false;
    }
    return true;
}

static void close_sheet(void)
{
    if (!s_sheet) return;
    lv_obj_t *sh = s_sheet;
    s_sheet = s_sheet_ta = s_list = NULL;
    lv_obj_delete_async(sh);
}

static void on_sheet_x(lv_event_t *e)
{
    (void)e;
    close_sheet();
}

static void go_to(double lat, double lon)
{
    if (s_focus) s_focus(lat, lon);
    muse_nav_pin(lat, lon);
}

static void on_pick(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    if (k < 0 || k >= s_nfound) return;
    close_sheet();
    go_to(s_found[k].lat, s_found[k].lon);
}

static void show_results(void)
{
    if (!s_list) return;
    lv_obj_clean(s_list);
    if (s_searching) {
        bui_text(s_list, BUI_BODY, 0x8e8e93, "Searching...");
        return;
    }
    if (s_nfound <= 0) {
        bui_text(s_list, BUI_BODY, 0x8e8e93, s_nfound < 0 ? "Couldn't search (Wi-Fi?)" : "Nothing found on these maps");
        return;
    }
    for (int k = 0; k < s_nfound; k++) {
        lv_obj_t *r = lv_button_create(s_list);
        lv_obj_remove_style_all(r);
        lv_obj_set_size(r, 330, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(r, lv_color_hex(0x1c1c1e), 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(0x2c2c2e), LV_STATE_PRESSED);
        lv_obj_set_style_radius(r, 16, 0);
        lv_obj_set_style_pad_all(r, 12, 0);
        lv_obj_add_event_cb(r, on_pick, LV_EVENT_CLICKED, (void *)(intptr_t)k);
        lv_obj_t *n = bui_text(r, BUI_HEADLINE, 0xffffff, s_found[k].name);
        lv_obj_set_width(n, 306);
        lv_label_set_long_mode(n, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_t *w = bui_text(r, BUI_FOOTNOTE, 0x8e8e93, s_found[k].where);
        lv_obj_set_width(w, 306);
        lv_label_set_long_mode(w, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(w, LV_ALIGN_TOP_LEFT, 0, 28);
    }
}

static void on_find(lv_event_t *e)
{
    (void)e;
    const char *q = s_sheet_ta ? lv_textarea_get_text(s_sheet_ta) : "";
    while (*q == ' ') q++;
    if (!*q || !start_search(q)) {
        close_sheet();
        return;
    }
    /* The keyboard gives way to what's found. */
    lv_obj_clean(s_sheet);
    s_sheet_ta = NULL;
    lv_obj_set_flex_flow(s_sheet, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_sheet, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(s_sheet, 60, 0);
    lv_obj_set_style_pad_bottom(s_sheet, 100, 0);
    lv_obj_set_style_pad_row(s_sheet, 8, 0);
    lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_sheet, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_sheet, LV_SCROLLBAR_MODE_OFF);
    bui_text(s_sheet, BUI_HEADLINE, 0xffffff, s_query);
    s_list = lv_obj_create(s_sheet);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list, 8, 0);
    lv_obj_t *x = lv_button_create(s_sheet);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 136, 44);   /* the list's last row: never over a result */
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(x, lv_color_hex(0x2c2c2e), 0);
    lv_obj_set_style_bg_opa(x, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(x, on_sheet_x, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(x, BUI_HEADLINE, 0xffffff, "Cancel"));
    show_results();
}

void muse_nav_search(void)
{
    if (s_sheet) return;
    muse_settings_ui_drop_text();   /* the keyboard is one at a time */
    s_sheet = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_sheet);
    lv_obj_set_size(s_sheet, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_sheet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_COVER, 0);
    lv_obj_t *x = lv_button_create(s_sheet);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 44, 44);
    lv_obj_set_ext_click_area(x, 8);
    lv_obj_align(x, LV_ALIGN_TOP_MID, 0, 22);
    lv_obj_add_event_cb(x, on_sheet_x, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = lv_label_create(x);
    lv_label_set_text(xl, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(xl, lv_color_hex(0x8e8e93), 0);
    lv_obj_center(xl);
    s_sheet_ta = lv_textarea_create(s_sheet);
    lv_textarea_set_one_line(s_sheet_ta, true);
    lv_textarea_set_max_length(s_sheet_ta, 80);
    lv_textarea_set_placeholder_text(s_sheet_ta, "Search Maps");
    lv_obj_set_size(s_sheet_ta, 340, 48);
    lv_obj_align(s_sheet_ta, LV_ALIGN_TOP_MID, 0, 56);
    lv_obj_set_style_text_font(s_sheet_ta, bui_font(BUI_BODY), 0);
    lv_obj_set_style_text_color(s_sheet_ta, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sheet_ta, lv_color_hex(0x8e8e93), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(s_sheet_ta, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_sheet_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sheet_ta, 0, 0);
    lv_obj_set_style_radius(s_sheet_ta, 24, 0);
    lv_obj_set_style_pad_hor(s_sheet_ta, 18, 0);
    /* Padding to the font's own line, so the line has exactly its room: a
     * taller line scrolled up and down as the cursor moved (the field jumped). */
    lv_obj_set_style_pad_ver(s_sheet_ta, (48 - lv_font_get_line_height(bui_font(BUI_BODY))) / 2, 0);
    lv_obj_set_style_text_font(s_sheet_ta, bui_font(BUI_BODY), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_scroll_dir(s_sheet_ta, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_sheet_ta, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_state(s_sheet_ta, LV_STATE_FOCUSED);
    lv_obj_t *kb = muse_qwerty_create(s_sheet, s_sheet_ta);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 108);   /* suggestions, then the keys, clear of Send */
    lv_obj_add_event_cb(kb, on_find, LV_EVENT_READY, NULL);
    muse_qwerty_reset(kb, false);
    muse_qwerty_set_done_text("Search");
}

/* ---- turn by turn ---- */

/* Metres per 1e-5 degree, east and north, at this latitude. */
static float kx_at(int32_t lat) { return 1.11320f * cosf((float)lat * 1e-5f * (float)M_PI / 180.0f); }
#define KY 1.10574f

static void build_cum(void)
{
    if (!s_cum || s_npts < 1) return;
    float kx = kx_at(s_pts[0].lat);
    s_cum[0] = 0;
    for (int i = 1; i < s_npts; i++) {
        float dx = (float)(s_pts[i].lon - s_pts[i - 1].lon) * kx, dy = (float)(s_pts[i].lat - s_pts[i - 1].lat) * KY;
        s_cum[i] = s_cum[i - 1] + sqrtf(dx * dx + dy * dy);
    }
}

/* Here on the route: how far off it (m), and how far along (*along, m). It
 * looks just behind and well ahead of the last match, so a road that comes
 * back past itself isn't taken for the earlier stretch; all of it when that
 * finds nothing near. */
static float match(int32_t la, int32_t lo, float *along)
{
    if (s_npts < 2) return 1e9f;
    float kx = kx_at(la), best2 = 1e18f, bt = 0;
    int bi = s_gi;
    for (int pass = 0; pass < 2 && best2 > 150.0f * 150.0f; pass++) {
        int a = pass ? 0 : LV_MAX(0, s_gi - 3), b = pass ? s_npts - 1 : LV_MIN(s_npts - 1, s_gi + 600);
        for (int i = a; i < b; i++) {
            float ax = (float)(s_pts[i].lon - lo) * kx, ay = (float)(s_pts[i].lat - la) * KY;
            float dx = (float)(s_pts[i + 1].lon - s_pts[i].lon) * kx, dy = (float)(s_pts[i + 1].lat - s_pts[i].lat) * KY;
            float l2 = dx * dx + dy * dy, t = l2 > 0 ? -(ax * dx + ay * dy) / l2 : 0;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            float px = ax + t * dx, py = ay + t * dy, d2 = px * px + py * py;
            if (d2 < best2) {
                best2 = d2;
                bi = i;
                bt = t;
            }
        }
    }
    s_gi = bi;
    *along = s_cum[bi] + bt * (s_cum[bi + 1] - s_cum[bi]);
    return sqrtf(best2);
}

static void line_style(lv_obj_t *l)
{
    lv_obj_set_style_line_width(l, 7, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_line_color(l, lv_color_white(), 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
}

/* The turn's arrow, drawn: a stem, bent the way the road goes, and a head. */
static void set_icon(const buddy_route_step_t *st)
{
    bool arrive = st->turn == BUDDY_ROUTE_ARRIVE;
    lv_obj_set_flag(s_b_body, LV_OBJ_FLAG_HIDDEN, arrive);
    lv_obj_set_flag(s_b_head, LV_OBJ_FLAG_HIDDEN, arrive);
    lv_obj_set_flag(s_b_dot, LV_OBJ_FLAG_HIDDEN, !arrive);
    if (arrive) return;
    float a = 0;
    switch (st->turn) {
    case BUDDY_ROUTE_SLIGHT_LEFT: a = -45; break;
    case BUDDY_ROUTE_LEFT: a = -90; break;
    case BUDDY_ROUTE_SHARP_LEFT: a = -135; break;
    case BUDDY_ROUTE_SLIGHT_RIGHT: a = 45; break;
    case BUDDY_ROUTE_RIGHT: a = 90; break;
    case BUDDY_ROUTE_SHARP_RIGHT: a = 135; break;
    case BUDDY_ROUTE_ROUNDABOUT: a = LV_CLAMP(-135, st->angle, 135); break;
    default: break;
    }
    int n;
    float tx, ty, dx, dy;   /* the tip, and the way it points */
    if (st->turn == BUDDY_ROUTE_UTURN) {
        static const lv_point_precise_t U[] = { { 38, 54 }, { 38, 24 }, { 36, 15 }, { 28, 10 }, { 20, 15 }, { 18, 24 }, { 18, 42 } };
        n = 7;
        memcpy(s_body_pts, U, sizeof(U));
        tx = 18, ty = 42, dx = 0, dy = 1;
    } else if (a == 0) {
        n = 2;
        s_body_pts[0] = (lv_point_precise_t){ 28, 54 };
        s_body_pts[1] = (lv_point_precise_t){ 28, 8 };
        tx = 28, ty = 8, dx = 0, dy = -1;
    } else {
        float r = a * (float)M_PI / 180.0f, ey = fabsf(a) > 90 ? 22 : 30;
        dx = sinf(r);
        dy = -cosf(r);
        tx = 28 + 22 * dx;
        ty = ey + 22 * dy;
        n = 3;
        s_body_pts[0] = (lv_point_precise_t){ 28, 54 };
        s_body_pts[1] = (lv_point_precise_t){ 28, ey };
        s_body_pts[2] = (lv_point_precise_t){ tx, ty };
    }
    for (int k = 0; k < 2; k++) {
        float c = cosf(0.7f), sn = k ? -sinf(0.7f) : sinf(0.7f);
        float hx = dx * c - dy * sn, hy = dx * sn + dy * c;
        s_head_pts[k * 2] = (lv_point_precise_t){ tx - 14 * hx, ty - 14 * hy };
    }
    s_head_pts[1] = (lv_point_precise_t){ tx, ty };
    lv_line_set_points(s_b_body, s_body_pts, (uint32_t)n);
    lv_line_set_points(s_b_head, s_head_pts, 3);
}

static void fmt_dist(char *b, size_t n, float m)
{
    if (m >= 1000) snprintf(b, n, "%.1f km", m / 1000.0f);
    else if (m >= 100) snprintf(b, n, "%d m", (int)(m + 25) / 50 * 50);
    else snprintf(b, n, "%d m", (int)(m + 5) / 10 * 10);
}

static void fmt_time(char *b, size_t n, uint32_t s)
{
    if (s >= 3600) snprintf(b, n, "%u h %u min", (unsigned)(s / 3600), (unsigned)(s % 3600 / 60));
    else snprintf(b, n, "%u min", (unsigned)LV_MAX(1, (s + 59) / 60));
}

static void banner_text(const char *big, const char *small)
{
    lv_label_set_text(s_b_dist, big);
    lv_label_set_text(s_b_text, small);
}

static void on_end(lv_event_t *e);

static void voice_icon(void)
{
    if (!s_voice_btn) return;
    lv_obj_set_flag(s_voice_btn, LV_OBJ_FLAG_HIDDEN, !muse_say_ready());
    lv_obj_t *l = lv_obj_get_child(s_voice_btn, 0);
    if (l) lv_label_set_text(l, muse_settings_nav_voice() ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE);
}

static void on_voice(lv_event_t *e)
{
    (void)e;
    muse_settings_set_nav_voice(!muse_settings_nav_voice());
    voice_icon();
    if (muse_settings_nav_voice()) s_said_lvl = 0;   /* the next turn, told again */
}

/* The clip for a maneuver ("turn_left", "rbt_2"), NULL for none. */
static const char *turn_clip(const buddy_route_step_t *st, char *b, size_t n)
{
    switch (st->turn) {
    case BUDDY_ROUTE_SLIGHT_LEFT: return "slight_left";
    case BUDDY_ROUTE_LEFT: return "turn_left";
    case BUDDY_ROUTE_SHARP_LEFT: return "sharp_left";
    case BUDDY_ROUTE_SLIGHT_RIGHT: return "slight_right";
    case BUDDY_ROUTE_RIGHT: return "turn_right";
    case BUDDY_ROUTE_SHARP_RIGHT: return "sharp_right";
    case BUDDY_ROUTE_UTURN: return "uturn";
    case BUDDY_ROUTE_ROUNDABOUT:
        snprintf(b, n, "rbt_%d", LV_CLAMP(1, st->exit, 6));
        return b;
    case BUDDY_ROUTE_ARRIVE: return "arrive";
    default: return NULL;   /* straight on: nothing to say */
    }
}

/* Told ahead and again at the turn, by how fast you go there: driving at
 * 1 km, 300 m and 100 m, then "now" at 30 m; walking at 100 m and 50 m, "now"
 * at 12 m; biking at 200 m and 50 m, "now" at 15 m. */
static void speak(int k, const buddy_route_step_t *st, float to)
{
    static const int ahead[3][4] = { { 1000, 300, 100, 30 }, { 0, 100, 50, 12 }, { 0, 200, 50, 15 } };
    const int *a = ahead[LV_CLAMP(0, s_mode, 2)];
    int lvl = to < a[3] ? 4 : to < a[2] ? 3 : to < a[1] ? 2 : a[0] && to < a[0] ? 1 : 0;
    int tier = lvl >= 1 && lvl <= 3 ? a[lvl - 1] : 0;
    if (k != s_said_step) {
        s_said_step = k;
        s_said_lvl = 0;
    }
    if (lvl <= s_said_lvl) return;
    s_said_lvl = lvl;
    char b[16], name[40];
    const char *t = turn_clip(st, b, sizeof(b));
    if (!t) return;
    if (lvl == 4) {
        if (st->turn == BUDDY_ROUTE_ARRIVE) return;   /* arriving says itself */
        snprintf(name, sizeof(name), "%s_now", t);
        muse_say(muse_say_has(name) ? name : t);      /* a card from before "now" has the bare one */
        return;
    }
    /* The distance, to the nearest one recorded, and no further than the tier
     * it was told at ("in 100 metres" at 100 m, not "150"). */
    static const int d[] = { 50, 100, 150, 200, 250, 300, 400, 500, 600, 700, 800, 900, 1000, 1500, 2000 };
    int best = d[0];
    for (size_t i = 0; i < sizeof(d) / sizeof(d[0]); i++) {
        if (tier && d[i] > tier) break;
        if (fabsf(to - d[i]) < fabsf(to - best)) best = d[i];
    }
    /* Already as close as the next tier tells it ("in 50 m" told at 70 m,
     * then again at 50): leave it to that one. */
    if (lvl < 3 && a[lvl] && best <= a[lvl]) return;
    snprintf(name, sizeof(name), "%d_%s", best, t);
    muse_say(name);
}

static void build_guide(void)
{
    s_banner = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_banner);
    lv_obj_add_flag(s_banner, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_banner, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_banner, LV_OBJ_FLAG_CLICKABLE);   /* not a drag of the map under it */
    lv_obj_set_size(s_banner, 296, 112);
    lv_obj_align(s_banner, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_set_style_radius(s_banner, 32, 0);
    lv_obj_set_style_bg_color(s_banner, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_banner, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_banner, 18, 0);
    lv_obj_set_style_shadow_opa(s_banner, LV_OPA_40, 0);
    s_b_icon = lv_obj_create(s_banner);
    lv_obj_remove_style_all(s_b_icon);
    lv_obj_remove_flag(s_b_icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_b_icon, 56, 62);
    lv_obj_align(s_b_icon, LV_ALIGN_LEFT_MID, 26, 0);
    s_b_body = lv_line_create(s_b_icon);
    line_style(s_b_body);
    s_b_head = lv_line_create(s_b_icon);
    line_style(s_b_head);
    s_b_dot = lv_obj_create(s_b_icon);
    lv_obj_remove_style_all(s_b_dot);
    lv_obj_set_size(s_b_dot, 30, 30);
    lv_obj_center(s_b_dot);
    lv_obj_set_style_radius(s_b_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_b_dot, lv_color_hex(0xff3b30), 0);
    lv_obj_set_style_bg_opa(s_b_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_b_dot, lv_color_white(), 0);
    lv_obj_set_style_border_width(s_b_dot, 4, 0);
    lv_obj_add_flag(s_b_dot, LV_OBJ_FLAG_HIDDEN);
    s_b_dist = bui_text(s_banner, BUI_TITLE, 0xffffff, "");
    lv_obj_set_pos(s_b_dist, 96, 14);
    s_b_text = bui_text(s_banner, BUI_SUBHEADLINE, 0xc7c7cc, "");
    lv_obj_set_pos(s_b_text, 96, 56);
    lv_obj_set_size(s_b_text, 178, 44);
    lv_label_set_long_mode(s_b_text, LV_LABEL_LONG_MODE_DOTS);

    s_bar = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_bar);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_bar, 290, 76);
    lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_set_style_radius(s_bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(card_bg()), 0);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_bar, 16, 0);
    lv_obj_set_style_shadow_opa(s_bar, LV_OPA_30, 0);
    s_bar_main = bui_text(s_bar, BUI_HEADLINE, fg(), "");
    lv_obj_set_pos(s_bar_main, 32, 12);
    s_bar_sub = bui_text(s_bar, BUI_FOOTNOTE, 0x8e8e93, "");
    lv_obj_set_pos(s_bar_sub, 32, 40);
    lv_obj_t *end = lv_button_create(s_bar);
    lv_obj_remove_style_all(end);
    lv_obj_set_size(end, 72, 44);
    lv_obj_align(end, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_obj_set_style_radius(end, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(end, lv_color_hex(0xff3b30), 0);
    lv_obj_set_style_bg_opa(end, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(end, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(end, 6);
    lv_obj_add_event_cb(end, on_end, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(end, BUI_HEADLINE, 0xffffff, "End"));
    /* Spoken directions on or off (only with the clips on the card). */
    s_voice_btn = bui_round_button(s_bar, LV_SYMBOL_VOLUME_MAX, 44, 0x3a3a3c, 0xffffff, on_voice, NULL);
    lv_obj_align(s_voice_btn, LV_ALIGN_RIGHT_MID, -96, 0);
    lv_obj_set_ext_click_area(s_voice_btn, 6);
    voice_icon();
}

static void show_go(void)
{
    if (!s_go) return;
    bool on = s_state == 2 && s_has_pin && !s_going && !lv_obj_has_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_flag(s_go, LV_OBJ_FLAG_HIDDEN, !on);
    if (on) lv_obj_move_foreground(s_go);
}

static void on_go(lv_event_t *e)
{
    (void)e;
    if (s_state != 2 || s_npts < 2) return;
    s_going = true;
    s_arrived = s_rerouting = false;
    s_gi = 0;
    s_off = 0;
    s_shown_step = -2;
    s_said_step = -1;
    s_guide_at = 0;
    s_fix_at = 0;
    s_speed_known = false;
    s_pred_along = -1;
    s_zoomed = false;
    s_zoom_step = -1;
    voice_icon();
    muse_say("start");
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_go, LV_OBJ_FLAG_HIDDEN);
    if (s_steps) close_steps(NULL);
    banner_text("", "Finding you...");
    set_icon(&s_stepv[LV_MIN(1, s_nsteps - 1)]);
    lv_obj_remove_flag(s_banner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_banner);
    lv_obj_move_foreground(s_bar);
    if (s_follow) s_follow(s_mode == 0 ? 15 : 16);
    ESP_LOGI(TAG, "go: %d steps, %.1f km", s_nsteps, s_cum ? s_cum[s_npts - 1] / 1000.0 : 0.0);
}

static void end_go(void)
{
    s_going = s_rerouting = s_arrived = false;
    s_pred_along = -1;
    if (s_zoomed && s_follow) s_follow(s_mode == 0 ? 15 : 16);
    s_zoomed = false;
    if (!s_banner) return;
    lv_obj_add_flag(s_banner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    if (s_has_pin) {
        lv_obj_remove_flag(s_card, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_card);
    }
    s_shown_state = -1;   /* the card's text again */
    show_go();
}

static void on_end(lv_event_t *e)
{
    (void)e;
    end_go();
}

/* Twice a second while going: where you are, against the route. */
static void guide(void)
{
    int64_t now = esp_timer_get_time();
    if (now - s_guide_at < 500000) return;
    s_guide_at = now;
    muse_locate_request_within(20);   /* without GPS, the Wi-Fi fix kept fresh */
    if (s_rerouting) {
        if (s_state == 3 && now - s_reroute_at > 10000000) {   /* couldn't: again in a while */
            s_reroute_at = now;
            start_route(s_mode);
        }
        return;
    }
    if (s_state != 2 || s_npts < 2 || !s_cum) return;
    double lat, lon;
    bool precise = false;
    if (!s_origin || !s_origin(&lat, &lon, &precise) || !precise) {
        if (s_shown_step == -2) banner_text("", "Finding you...");
        return;
    }
    char big[32], small[96];
    float along = 0, off = match((int32_t)lround(lat * 1e5), (int32_t)lround(lon * 1e5), &along);
    float total = s_cum[s_npts - 1], left = LV_MAX(0.0f, total - along);
    if (s_arrived) return;
    /* A new fix: how fast you've come since the last, smoothed and no more
     * than the mode goes. Between fixes, on from it at that speed. */
    static const float VMAX[3] = { 36, 2.5f, 10 }, VWALK[3] = { 0, 1.3f, 4.5f }, HORIZON[3] = { 8, 20, 20 };
    int mi = LV_CLAMP(0, s_mode, 2);
    if (lat != s_fix_lat || lon != s_fix_lon || !s_fix_at) {
        if (s_fix_at && s_pred_along >= 0) {
            float dt = (float)(now - s_fix_at) / 1e6f;
            if (dt > 0.5f) {
                float v = LV_CLAMP(0.0f, (along - s_fix_along) / dt, VMAX[mi]);
                s_speed = s_speed_known ? 0.5f * s_speed + 0.5f * v : v;
                s_speed_known = true;
            }
        }
        s_fix_lat = lat;
        s_fix_lon = lon;
        s_fix_along = along;
        s_fix_at = now;
    }
    float since = LV_MIN((float)(now - s_fix_at) / 1e6f, HORIZON[mi]);
    float pred = s_fix_along + (s_speed_known ? s_speed : VWALK[mi]) * since;
    if (left < 30 && off < 60) {
        s_arrived = true;
        set_icon(&s_stepv[s_nsteps - 1]);
        banner_text("Arrived", "You're there");
        muse_say("arrived");
        lv_label_set_text(s_bar_main, "Arrived");
        lv_label_set_text(s_bar_sub, "");
        ESP_LOGI(TAG, "arrived");
        return;
    }
    /* Well off the route a few fixes running: a new one, from here. */
    if (off > (s_mode == 0 ? 60 : 35)) {
        if (++s_off >= 3 && !s_task) {
            ESP_LOGI(TAG, "off the route by %.0f m: rerouting", (double)off);
            s_rerouting = true;
            s_reroute_at = now;
            banner_text("", "Rerouting...");
            muse_say("rerouting");
            start_route(s_mode);
            return;
        }
    } else {
        s_off = 0;
    }
    /* The next turn: the first step ahead of the last fix. The prediction
     * comes up to it but never past it: only a fix takes you round a corner
     * (stopped at lights, you'd be told it's "now" a block early). */
    int k = 1;
    while (k < s_nsteps - 1 && s_cum[LV_MIN(s_stepv[k].pt, (uint32_t)s_npts - 1)] <= along + 5) k++;
    const buddy_route_step_t *st = &s_stepv[LV_MIN(k, s_nsteps - 1)];
    float turn_at = s_cum[LV_MIN(st->pt, (uint32_t)s_npts - 1)];
    if (pred > turn_at - 1) pred = LV_MAX(along, turn_at - 1);
    s_pred_along = pred;
    float to = turn_at - pred;
    /* Close in on the map for the turn, out again once it's behind. */
    static const float NEAR[3] = { 300, 60, 100 };
    int zbase = s_mode == 0 ? 15 : 16;
    if (s_follow && !s_zoomed && to < NEAR[mi] && st->turn != BUDDY_ROUTE_ARRIVE) {
        s_zoomed = true;
        s_zoom_step = k;
        s_follow(zbase + 1);
    } else if (s_follow && s_zoomed && k != s_zoom_step && to > NEAR[mi]) {
        s_zoomed = false;
        s_follow(zbase);
    }
    if (k != s_shown_step) {
        s_shown_step = k;
        set_icon(st);
        ESP_LOGI(TAG, "next: step %d of %d", k, s_nsteps - 1);
    }
    if (to < 15) snprintf(big, sizeof(big), "Now");
    else fmt_dist(big, sizeof(big), to);
    buddy_route_step_text(st, small, sizeof(small));
    banner_text(big, small);
    speak(k, st, to);
    /* Left: the route's time, in proportion. */
    left = LV_MAX(0.0f, total - pred);
    uint32_t secs = total > 0 ? (uint32_t)((double)s_time * left / total) : 0;
    char t[24], d[24], b[64];
    fmt_time(t, sizeof(t), secs);
    fmt_dist(d, sizeof(d), left);
    snprintf(b, sizeof(b), "%s - %s", t, d);
    /* When you'll be there, big; what's left under it. */
    struct tm tm;
    if (muse_clock_now(&tm)) {
        lv_label_set_text(s_bar_sub, b);
        int m = (tm.tm_hour * 60 + tm.tm_min + (int)((secs + 59) / 60)) % (24 * 60);
        muse_clock_hm_ampm(b, sizeof(b), m / 60, m % 60);
        lv_label_set_text(s_bar_main, b);
    } else {
        lv_label_set_text(s_bar_main, b);
        lv_label_set_text(s_bar_sub, "");
    }
}

void muse_nav_set_follow(muse_nav_follow_fn fn) { s_follow = fn; }

/* Where you'd be on the route now (between fixes), for the map's dot. */
bool muse_nav_guide_pos(double *lat, double *lon)
{
    if (!s_going || s_arrived || s_rerouting || s_pred_along < 0 || !s_cum || s_npts < 2 || s_state != 2) return false;
    float d = s_pred_along;
    int i = 1;
    while (i < s_npts - 1 && s_cum[i] < d) i++;
    float seg = s_cum[i] - s_cum[i - 1], t = seg > 0 ? (d - s_cum[i - 1]) / seg : 0;
    t = LV_CLAMP(0.0f, t, 1.0f);
    *lat = (s_pts[i - 1].lat + (s_pts[i].lat - s_pts[i - 1].lat) * t) / 1e5;
    *lon = (s_pts[i - 1].lon + (s_pts[i].lon - s_pts[i - 1].lon) * t) / 1e5;
    return true;
}

bool muse_nav_going(void) { return s_going; }

/* ---- directions asked for from elsewhere (Muse) ---- */

bool muse_nav_request(const char *dest, int mode, muse_nav_done_fn done, void *ctx)
{
    portENTER_CRITICAL(&s_req_lock);
    bool busy = s_req.pending || s_req.searching || s_req.routing;
    if (!busy) {
        snprintf(s_req.dest, sizeof(s_req.dest), "%s", dest);
        s_req.mode = mode >= 0 && mode < 3 ? mode : 0;
        s_req.done = done;
        s_req.ctx = ctx;
        s_req.pending = true;
    }
    portEXIT_CRITICAL(&s_req_lock);
    return !busy;
}

static void req_finish(bool ok, const char *text)
{
    muse_nav_done_fn done = s_req.done;
    void *ctx = s_req.ctx;
    s_req.pending = s_req.searching = s_req.routing = false;
    s_req.done = NULL;
    if (done) done(ctx, ok, text);
}

void muse_nav_build(lv_obj_t *page, bool night, muse_nav_origin_fn origin)
{
    s_page = page;
    s_night = night;
    s_origin = origin;
    s_state = 0;
    s_has_pin = false;
    s_mode = -1;
    s_shown_state = -1;
    if (!s_pts) s_pts = heap_caps_malloc(sizeof(*s_pts) * MAX_PTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_stepv) s_stepv = heap_caps_malloc(sizeof(*s_stepv) * MAX_STEPS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_draw) s_draw = heap_caps_malloc(sizeof(*s_draw) * MAX_DRAW, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_cum) s_cum = heap_caps_malloc(sizeof(*s_cum) * MAX_PTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_going = s_rerouting = s_arrived = false;

    s_line = lv_line_create(page);
    lv_obj_add_flag(s_line, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_line, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_line_width(s_line, 7, 0);
    lv_obj_set_style_line_rounded(s_line, true, 0);
    lv_obj_set_style_line_color(s_line, lv_color_hex(0x0a84ff), 0);
    lv_obj_set_pos(s_line, 0, 0);

    s_pin = lv_obj_create(page);
    lv_obj_remove_style_all(s_pin);
    lv_obj_add_flag(s_pin, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_pin, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_pin, 20, 20);
    lv_obj_set_style_radius(s_pin, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_pin, lv_color_hex(0xff3b30), 0);
    lv_obj_set_style_bg_opa(s_pin, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_pin, lv_color_white(), 0);
    lv_obj_set_style_border_width(s_pin, 3, 0);

    s_card = lv_obj_create(page);
    lv_obj_remove_style_all(s_card);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_card, CARD_W, 108);
    lv_obj_align(s_card, LV_ALIGN_BOTTOM_MID, 0, -26);
    lv_obj_set_style_radius(s_card, 30, 0);
    lv_obj_set_style_bg_color(s_card, lv_color_hex(card_bg()), 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_card, 16, 0);
    lv_obj_set_style_shadow_opa(s_card, LV_OPA_30, 0);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_card, on_show_steps, LV_EVENT_CLICKED, NULL);
    s_info = bui_text(s_card, BUI_HEADLINE, fg(), "");
    lv_obj_align(s_info, LV_ALIGN_TOP_MID, 0, 10);
    static const lv_image_dsc_t *const G[3] = { &bui_glyph_car, &bui_glyph_walk, &bui_glyph_bike };
    for (int i = 0; i < 3; i++) {
        s_mode_btn[i] = round_btn(s_card, G[i], (i - 1) * (BTN + 10) - (BTN + 10) / 2, on_mode, (void *)(intptr_t)i);
    }
    lv_obj_t *x = lv_button_create(s_card);
    lv_obj_remove_style_all(x);
    lv_obj_set_size(x, BTN, BTN);
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(x, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(x, lv_color_hex(s_night ? 0x3a3a3c : 0xe5e5ea), 0);
    lv_obj_align(x, LV_ALIGN_BOTTOM_MID, 2 * (BTN + 10) - (BTN + 10) / 2, -12);
    lv_obj_add_event_cb(x, on_clear, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = lv_label_create(x);
    lv_label_set_text(xl, LV_SYMBOL_CLOSE);
    lv_obj_set_style_text_color(xl, lv_color_hex(fg()), 0);
    lv_obj_center(xl);

    /* Go: over the card once there's a route. */
    s_go = lv_button_create(page);
    lv_obj_remove_style_all(s_go);
    lv_obj_add_flag(s_go, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_go, 116, 46);
    lv_obj_align(s_go, LV_ALIGN_BOTTOM_MID, 0, -146);
    lv_obj_set_style_radius(s_go, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_go, lv_color_hex(0x30d158), 0);
    lv_obj_set_style_bg_opa(s_go, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(s_go, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(s_go, 14, 0);
    lv_obj_set_style_shadow_opa(s_go, LV_OPA_30, 0);
    lv_obj_set_ext_click_area(s_go, 6);
    lv_obj_add_event_cb(s_go, on_go, LV_EVENT_CLICKED, NULL);
    lv_obj_center(bui_text(s_go, BUI_HEADLINE, 0xffffff, "Go"));
    build_guide();
}

void muse_nav_pin(double lat, double lon)
{
    if (!s_card || s_task) return;
    if (s_going) end_go();
    s_dlat = lat;
    s_dlon = lon;
    s_has_pin = true;
    s_state = 0;
    s_npts = 0;
    s_shown_state = -1;
    lv_obj_add_flag(s_line, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_card);
    if (s_mode >= 0) start_route(s_mode);   /* the same way as last time */
    paint_modes();
    muse_nav_view(s_z, s_cx, s_cy, s_w, s_h);
}

/* The route and pin for the map's view: z, its centre in pixels, its size. */
void muse_nav_view(int z, double cx, double cy, int w, int h)
{
    s_z = z;
    s_cx = cx;
    s_cy = cy;
    s_w = w;
    s_h = h;
    if (!s_card || !w) return;
    if (s_has_pin) {
        double x, y;
        geo_to_px(s_dlat, s_dlon, z, &x, &y);
        lv_obj_set_pos(s_pin, (int)(x - cx + w / 2) - 10, (int)(y - cy + h / 2) - 10);
        lv_obj_remove_flag(s_pin, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_state != 2 || !s_npts || !s_draw) {
        lv_obj_add_flag(s_line, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    /* Screen points, thinned to one every few pixels (more when the route is long). */
    float min_d = 3;
    int n = 0;
    for (int pass = 0; pass < 4; pass++, min_d *= 2.5f) {
        n = 0;
        float lx = -1e9f, ly = -1e9f;
        for (int i = 0; i < s_npts && n < MAX_DRAW; i++) {
            double x, y;
            geo_to_px(s_pts[i].lat * 1e-5, s_pts[i].lon * 1e-5, z, &x, &y);
            float sx = (float)(x - cx + w / 2), sy = (float)(y - cy + h / 2);
            if (i && i < s_npts - 1 && fabsf(sx - lx) + fabsf(sy - ly) < min_d) continue;
            s_draw[n++] = (lv_point_precise_t){ sx, sy };
            lx = sx;
            ly = sy;
        }
        if (n < MAX_DRAW) break;
    }
    lv_line_set_points(s_line, s_draw, (uint32_t)n);
    lv_obj_remove_flag(s_line, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pin);
    if (s_going) {
        lv_obj_move_foreground(s_banner);
        lv_obj_move_foreground(s_bar);
    } else {
        lv_obj_move_foreground(s_card);
        show_go();
    }
}

void muse_nav_tick(void)
{
    if (!s_card) return;
    if (s_state == 2 && s_route_gen != s_cum_gen) {
        s_cum_gen = s_route_gen;
        build_cum();
    }
    if (s_going) {
        if (s_rerouting && s_state == 2 && s_cum_gen == s_route_gen) {
            /* The new route (however quickly it came): on from its start, which is here. */
            s_rerouting = false;
            s_gi = 0;
            s_off = 0;
            s_shown_step = -2;
            s_said_step = -1;   /* the new route's next turn, told afresh */
            s_guide_at = 0;
            s_shown_state = 2;
            muse_nav_view(s_z, s_cx, s_cy, s_w, s_h);
        }
        if (s_state != s_shown_state) s_shown_state = s_state;
        guide();
        return;
    }
    if (s_state == s_shown_state) return;
    s_shown_state = s_state;
    char b[80];
    switch (s_state) {
    case 0: snprintf(b, sizeof(b), "Directions"); break;
    case 1: snprintf(b, sizeof(b), "Finding the way..."); break;
    case 2:
        if (s_time >= 3600) snprintf(b, sizeof(b), "%u h %u min - %.0f km%s", (unsigned)(s_time / 3600),
                                     (unsigned)(s_time % 3600 / 60), s_dist / 1000.0, s_approx ? " ~" : "");
        else snprintf(b, sizeof(b), "%u min - %.1f km%s", (unsigned)((s_time + 59) / 60), s_dist / 1000.0,
                      s_approx ? " ~" : "");
        break;
    default: snprintf(b, sizeof(b), "%s", s_err); break;
    }
    lv_label_set_text(s_info, b);
    if (s_state == 2) muse_nav_view(s_z, s_cx, s_cy, s_w, s_h);
    show_go();
}

bool muse_nav_busy(void) { return s_task != NULL; }

void muse_nav_set_focus(muse_nav_focus_fn fn) { s_focus = fn; }

/* On the UI task, each frame: a request from Muse moves along (it needs Maps
 * open: open_maps does that), and search results come in. */
void muse_nav_poll(bool (*open_maps)(void))
{
    if (s_list && s_found_new && !s_req.searching) {
        s_found_new = false;
        show_results();
    }
    if (s_req.pending) {
        static int64_t waiting_since;
        int64_t now = esp_timer_get_time();
        if (!waiting_since) waiting_since = now;
        if (!open_maps || !open_maps() || !s_card) {   /* Maps first */
            if (now - waiting_since > 8000000) {   /* it didn't come up (no pack, no memory): say so */
                waiting_since = 0;
                req_finish(false, muse_map_box((double[4]){ 0 }) ? "Maps couldn't open: not enough memory"
                                                                  : "no maps on the card");
            }
            return;
        }
        waiting_since = 0;
        s_req.pending = false;
        if (!start_search(s_req.dest)) {
            req_finish(false, "busy searching");
            return;
        }
        s_req.searching = true;
        return;
    }
    if (s_req.searching && s_found_new) {
        s_found_new = false;
        s_req.searching = false;
        if (s_nfound <= 0) {
            req_finish(false, s_nfound < 0 ? "couldn't search (no internet?)" : "no such place on the offline maps");
            return;
        }
        s_mode = s_req.mode;   /* the pin starts the route this way */
        go_to(s_found[0].lat, s_found[0].lon);
        if (!s_task && s_state != 1) start_route(s_req.mode);
        paint_modes();
        s_req.routing = true;
        return;
    }
    if (s_req.routing && (s_state == 2 || s_state == 3)) {
        char b[160];
        static const char *const HOW[3] = { "driving", "walking", "cycling" };
        if (s_state == 2) {
            snprintf(b, sizeof(b), "%s: %u min %s, %.1f km%s", s_found[0].name, (unsigned)((s_time + 59) / 60), HOW[s_mode],
                     s_dist / 1000.0, s_approx ? " (from an approximate start: no GPS fix)" : "");
        } else {
            snprintf(b, sizeof(b), "%s: %s", s_found[0].name, s_err);
        }
        req_finish(s_state == 2, b);
    }
}

void muse_nav_close(void)
{
    close_sheet();
    if (s_req.routing || s_req.searching) req_finish(false, "Maps was closed");
    for (int i = 0; i < 300 && s_task; i++) vTaskDelay(pdMS_TO_TICKS(10));   /* a route being found finishes first */
    s_page = s_card = s_info = s_line = s_pin = s_steps = s_go = NULL;
    s_banner = s_b_icon = s_b_body = s_b_head = s_b_dot = s_b_dist = s_b_text = s_bar = s_bar_main = s_bar_sub = NULL;
    s_going = s_rerouting = s_arrived = false;
    memset(s_mode_btn, 0, sizeof(s_mode_btn));
    s_has_pin = false;
    s_state = 0;
    heap_caps_free(s_pts);
    heap_caps_free(s_stepv);
    heap_caps_free(s_draw);
    heap_caps_free(s_cum);
    s_cum = NULL;
    s_cum_gen = -1;
    s_pts = NULL;
    s_stepv = NULL;
    s_draw = NULL;
    arena_release();
}

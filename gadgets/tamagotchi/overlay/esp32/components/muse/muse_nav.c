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
 */
#include "muse_nav.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "buddy_route.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "muse_qwerty.h"
#include "muse_settings_ui.h"
#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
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
static char s_err[48];
static double s_dlat, s_dlon;   /* the pin */
static bool s_has_pin, s_night, s_approx;
static int s_mode = -1, s_shown_state = -1;
static TaskHandle_t s_task;
static muse_nav_origin_fn s_origin;
static int s_z, s_w, s_h;
static double s_cx, s_cy;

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

static void route_task(void *arg)
{
    job_t j = *(job_t *)arg;
    heap_caps_free(arg);
    char path[96];
    /* The arena: as much as PSRAM has to spare in one piece, down to a third
     * (a smaller block cache only means more reads; fewer nodes, shorter reach). */
    static const struct { uint16_t blocks; uint32_t nodes; } SIZES[] = { { 64, 16000 }, { 40, 12000 }, { 24, 9000 } };
    void *mem = NULL;
    size_t mem_size = 0;
    uint16_t blocks = 0;
    for (int k = 0; k < 3 && !mem; k++) {
        mem_size = buddy_route_mem_size(SIZES[k].blocks, SIZES[k].nodes);
        mem = heap_caps_malloc(mem_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        blocks = SIZES[k].blocks;
    }
    buddy_route_t *r = NULL;
    int err = !pack_path(j.mode, path, sizeof(path)) ? BUDDY_ROUTE_ERR_IO
              : !mem                                  ? BUDDY_ROUTE_ERR_NOMEM
                                                      : buddy_route_open(&r, path, mem, mem_size, blocks);
    if (mem) ESP_LOGI(TAG, "route arena %u KB", (unsigned)(mem_size / 1024));
    buddy_route_pos_t from, to;
    buddy_route_result_t res = { .pts = s_pts, .max_pts = MAX_PTS, .steps = s_stepv, .max_steps = MAX_STEPS };
    if (!err) err = buddy_route_snap(r, j.flat, j.flon, 3000, &from);
    if (!err) err = buddy_route_snap(r, j.tlat, j.tlon, 1000, &to);
    if (!err) err = buddy_route_find(r, &from, &to, NULL, &res);
    if (r) buddy_route_close(r);
    heap_caps_free(mem);
    if (err) {
        snprintf(s_err, sizeof(s_err), "%s", err == BUDDY_ROUTE_ERR_NOT_FOUND ? "No road near there"
                                         : err == BUDDY_ROUTE_ERR_NO_ROUTE    ? "No way there"
                                         : err == BUDDY_ROUTE_ERR_IO          ? "No directions on the card"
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
    snprintf(b, sizeof(b), "%u min \xC2\xB7 %.1f km", (unsigned)((s_time + 59) / 60), s_dist / 1000.0);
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
    lv_obj_add_flag(done, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(done, 136, 44);
    lv_obj_align(done, LV_ALIGN_BOTTOM_MID, 0, -36);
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
    char enc[200], url[400];
    url_encode(q, enc, sizeof(enc));
    snprintf(url, sizeof(url),
             "https://nominatim.openstreetmap.org/search?q=%s&format=jsonv2&limit=%d&addressdetails=0"
             "&viewbox=-81.40,43.95,-79.10,42.85&bounded=1",
             enc, FOUND_MAX);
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
    if (esp_http_client_open(c, 0) == ESP_OK && esp_http_client_fetch_headers(c) >= 0 &&
        esp_http_client_get_status_code(c) == 200) {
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
    lv_obj_add_flag(x, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(x, 136, 44);
    lv_obj_align(x, LV_ALIGN_BOTTOM_MID, 0, -36);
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
    lv_obj_align(s_sheet_ta, LV_ALIGN_TOP_MID, 0, 72);
    lv_obj_set_style_text_font(s_sheet_ta, bui_font(BUI_BODY), 0);
    lv_obj_set_style_text_color(s_sheet_ta, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sheet_ta, lv_color_hex(0x8e8e93), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(s_sheet_ta, lv_color_hex(0x1c1c1e), 0);
    lv_obj_set_style_bg_opa(s_sheet_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sheet_ta, 0, 0);
    lv_obj_set_style_radius(s_sheet_ta, 24, 0);
    lv_obj_set_style_pad_hor(s_sheet_ta, 18, 0);
    lv_obj_set_style_pad_ver(s_sheet_ta, 12, 0);
    lv_obj_add_state(s_sheet_ta, LV_STATE_FOCUSED);
    lv_obj_t *kb = muse_qwerty_create(s_sheet, s_sheet_ta);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 128);
    lv_obj_add_event_cb(kb, on_find, LV_EVENT_READY, NULL);
    muse_qwerty_reset(kb, false);
    muse_qwerty_set_done_text("Search");
}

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
}

void muse_nav_pin(double lat, double lon)
{
    if (!s_card || s_task) return;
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
    lv_obj_move_foreground(s_card);
}

void muse_nav_tick(void)
{
    if (!s_card || s_state == s_shown_state) return;
    s_shown_state = s_state;
    char b[80];
    switch (s_state) {
    case 0: snprintf(b, sizeof(b), "Directions"); break;
    case 1: snprintf(b, sizeof(b), "Finding the way..."); break;
    case 2:
        if (s_time >= 3600) snprintf(b, sizeof(b), "%u h %u min \xC2\xB7 %.0f km%s", (unsigned)(s_time / 3600),
                                     (unsigned)(s_time % 3600 / 60), s_dist / 1000.0, s_approx ? " ~" : "");
        else snprintf(b, sizeof(b), "%u min \xC2\xB7 %.1f km%s", (unsigned)((s_time + 59) / 60), s_dist / 1000.0,
                      s_approx ? " ~" : "");
        break;
    default: snprintf(b, sizeof(b), "%s", s_err); break;
    }
    lv_label_set_text(s_info, b);
    if (s_state == 2) muse_nav_view(s_z, s_cx, s_cy, s_w, s_h);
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
        if (!open_maps || !open_maps() || !s_card) return;   /* Maps first */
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
    s_page = s_card = s_info = s_line = s_pin = s_steps = NULL;
    memset(s_mode_btn, 0, sizeof(s_mode_btn));
    s_has_pin = false;
    s_state = 0;
    heap_caps_free(s_pts);
    heap_caps_free(s_stepv);
    heap_caps_free(s_draw);
    s_pts = NULL;
    s_stepv = NULL;
    s_draw = NULL;
}

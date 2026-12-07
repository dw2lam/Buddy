/*
 * Spotify: what's playing on your account and a remote for it (Web API).
 *
 * Linking is done once on the Mac (scripts/spotify_auth.py): Authorization
 * Code with PKCE, no client secret; it sends the app's client id and the
 * refresh token over the USB console (spotify.client=, spotify.token=), which
 * keep them in NVS. Here a worker (PSRAM stack, while the app is open) turns
 * the refresh token into an access token when it needs one, asks
 * /v1/me/player every 2 s, fetches the album art (the ~300 px one, decoded by
 * the ROM's TJpgDec into RGB565) and sends play/pause/next/previous/volume.
 * Spotify can hand back a new refresh token: the worker keeps it in RAM and
 * the UI task saves it (NVS wants an internal stack).
 * Controls need Spotify Premium; without it they answer 403 and say so.
 */
#include "muse_spotify.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "muse_settings.h"
#if !MUSE_SIM
#include "esp_crt_bundle.h"
#include "rom/tjpgd.h"
#endif

static const char *TAG = "muse_spotify";

#define POLL_US (2 * 1000000LL)
#define BODY_MAX (24 * 1024)
#define ART_MAX (160 * 1024)
#define ART_PX 300
#define TOKEN_MAX 512

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
/* In PSRAM: internal RAM is short at boot (audio needs its DMA buffers). */
EXT_RAM_BSS_ATTR static muse_spotify_now_t s_now;
EXT_RAM_BSS_ATTR static char s_cid[80];
EXT_RAM_BSS_ATTR static char s_rt[TOKEN_MAX];
EXT_RAM_BSS_ATTR static char s_new_rt[TOKEN_MAX];
static volatile bool s_rt_dirty;
EXT_RAM_BSS_ATTR static char s_access[TOKEN_MAX];
static int64_t s_access_until;
static volatile bool s_open, s_running;
static QueueHandle_t s_cmds;
EXT_RAM_BSS_ATTR static char s_art_url[256];
static uint16_t *s_art_px;
static lv_image_dsc_t s_art;
static volatile uint32_t s_art_ver;

static void set_msg(const char *m)
{
    portENTER_CRITICAL(&s_lock);
    snprintf(s_now.msg, sizeof(s_now.msg), "%s", m ? m : "");
    portEXIT_CRITICAL(&s_lock);
}

/* ---- linking (console, UI task) ---- */

static void load(void)
{
    static bool loaded;
    if (loaded) return;
    loaded = true;
    muse_settings_spotify(s_cid, sizeof(s_cid), s_rt, sizeof(s_rt));
}

bool muse_spotify_linked(void)
{
    load();
    return s_cid[0] && s_rt[0];
}

void muse_spotify_set_client(const char *id)
{
    load();
    snprintf(s_cid, sizeof(s_cid), "%s", id);
    muse_settings_set_spotify(s_cid, NULL);
    s_access_until = 0;
}

void muse_spotify_set_token(const char *refresh)
{
    load();
    snprintf(s_rt, sizeof(s_rt), "%s", refresh);
    muse_settings_set_spotify(NULL, s_rt);
    s_access_until = 0;
}

void muse_spotify_forget(void)
{
    load();
    s_rt[0] = 0;
    s_access[0] = 0;
    s_access_until = 0;
    muse_settings_set_spotify(NULL, "");
}

/* ---- HTTP ---- */

/* method url; body (form or NULL); returns the status, the reply in out. */
static int http(const char *method, const char *url, bool bearer, const char *form, char *out, int cap, int *len)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 10000,
        .buffer_size = 2048,
        .buffer_size_tx = 1024,
#if !MUSE_SIM
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    esp_http_client_method_t m = !strcmp(method, "POST") ? HTTP_METHOD_POST
                                 : !strcmp(method, "PUT") ? HTTP_METHOD_PUT : HTTP_METHOD_GET;
    esp_http_client_set_method(c, m);
    if (bearer) {
        char auth[TOKEN_MAX + 16];
        snprintf(auth, sizeof(auth), "Bearer %s", s_access);
        esp_http_client_set_header(c, "Authorization", auth);
    }
    int blen = form ? (int)strlen(form) : 0;
    if (blen) esp_http_client_set_header(c, "Content-Type", "application/x-www-form-urlencoded");
    int status = -1;
    if (esp_http_client_open(c, blen) == ESP_OK) {
        if (blen) esp_http_client_write(c, form, blen);
        esp_http_client_fetch_headers(c);
        status = esp_http_client_get_status_code(c);
        int n = 0;
        if (out && cap > 1) {
            int r;
            while (n < cap - 1 && (r = esp_http_client_read(c, out + n, cap - 1 - n)) > 0) n += r;
            out[n] = 0;
        }
        if (len) *len = n;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return status;
}

static bool refresh(char *body)
{
    if (!s_cid[0] || !s_rt[0]) return false;
    char form[TOKEN_MAX + 160];
    snprintf(form, sizeof(form), "grant_type=refresh_token&refresh_token=%s&client_id=%s", s_rt, s_cid);
    int st = http("POST", "https://accounts.spotify.com/api/token", false, form, body, BODY_MAX, NULL);
    if (st != 200) {
        ESP_LOGW(TAG, "token refresh: HTTP %d", st);
        set_msg(st == 400 ? "Link Spotify again on the Mac" : "Can't reach Spotify");
        return false;
    }
    cJSON *j = cJSON_Parse(body);
    const char *at = cJSON_GetStringValue(cJSON_GetObjectItem(j, "access_token"));
    const char *rt = cJSON_GetStringValue(cJSON_GetObjectItem(j, "refresh_token"));
    double exp = cJSON_GetNumberValue(cJSON_GetObjectItem(j, "expires_in"));
    bool ok = at && at[0];
    if (ok) {
        snprintf(s_access, sizeof(s_access), "%s", at);
        s_access_until = esp_timer_get_time() + (int64_t)((exp > 120 ? exp - 60 : 600) * 1e6);
        if (rt && rt[0] && strcmp(rt, s_rt)) {
            /* A new one: used from now, saved by the UI task. */
            snprintf(s_rt, sizeof(s_rt), "%s", rt);
            snprintf(s_new_rt, sizeof(s_new_rt), "%s", rt);
            s_rt_dirty = true;
        }
    }
    cJSON_Delete(j);
    return ok;
}

/* ---- album art ---- */

#if !MUSE_SIM
typedef struct {
    const uint8_t *src;
    size_t len, at;
    uint16_t *dst;
    int w;
} jpg_t;

static UINT jpg_in(JDEC *jd, BYTE *buf, UINT len)
{
    jpg_t *j = jd->device;
    size_t n = j->len - j->at < len ? j->len - j->at : len;
    if (buf) memcpy(buf, j->src + j->at, n);
    j->at += n;
    return (UINT)n;
}

static UINT jpg_out(JDEC *jd, void *bitmap, JRECT *r)
{
    jpg_t *j = jd->device;
    const uint8_t *rgb = bitmap;
    for (int y = r->top; y <= r->bottom; y++) {
        for (int x = r->left; x <= r->right; x++, rgb += 3) {
            if (x < ART_PX && y < ART_PX) {
                j->dst[y * ART_PX + x] = (uint16_t)(((rgb[0] & 0xF8) << 8) | ((rgb[1] & 0xFC) << 3) | (rgb[2] >> 3));
            }
        }
    }
    return 1;
}
#endif

static void fetch_art(const char *url)
{
    if (!s_art_px) s_art_px = heap_caps_calloc(ART_PX * ART_PX, 2, MALLOC_CAP_SPIRAM);
    uint8_t *jpeg = heap_caps_malloc(ART_MAX, MALLOC_CAP_SPIRAM);
    if (!s_art_px || !jpeg) {
        heap_caps_free(jpeg);
        return;
    }
    int n = 0;
    int st = http("GET", url, false, NULL, (char *)jpeg, ART_MAX, &n);
#if !MUSE_SIM
    if (st == 200 && n > 0) {
        void *pool = heap_caps_malloc(3100, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!pool) pool = heap_caps_malloc(3100, MALLOC_CAP_SPIRAM);
        jpg_t j = { jpeg, (size_t)n, 0, s_art_px, ART_PX };
        JDEC jd;
        if (pool && jd_prepare(&jd, jpg_in, pool, 3100, &j) == JDR_OK) {
            uint8_t scale = 0;
            while (scale < 3 && (int)(jd.width >> scale) > ART_PX) scale++;
            int w = (int)(jd.width >> scale), h = (int)(jd.height >> scale);
            memset(s_art_px, 0, ART_PX * ART_PX * 2);
            if (jd_decomp(&jd, jpg_out, scale) == JDR_OK) {
                s_art.header.magic = LV_IMAGE_HEADER_MAGIC;
                s_art.header.cf = LV_COLOR_FORMAT_RGB565;
                s_art.header.w = (uint32_t)(w < ART_PX ? w : ART_PX);
                s_art.header.h = (uint32_t)(h < ART_PX ? h : ART_PX);
                s_art.header.stride = ART_PX * 2;
                s_art.data = (const uint8_t *)s_art_px;
                s_art.data_size = ART_PX * ART_PX * 2;
                s_art_ver++;
            }
        }
        heap_caps_free(pool);
    }
#else
    (void)st;
#endif
    heap_caps_free(jpeg);
}

/* ---- the player ---- */

static void poll_player(char *body)
{
    if (esp_timer_get_time() > s_access_until && !refresh(body)) return;
    int st = http("GET", "https://api.spotify.com/v1/me/player?additional_types=episode", true, NULL, body, BODY_MAX, NULL);
    if (st == 401) {
        s_access_until = 0;
        return;
    }
    muse_spotify_now_t n = { 0 };
    n.linked = true;
    if (st == 204) {
        n.nothing = true;
    } else if (st == 200) {
        cJSON *j = cJSON_Parse(body);
        cJSON *item = cJSON_GetObjectItem(j, "item");
        n.playing = cJSON_IsTrue(cJSON_GetObjectItem(j, "is_playing"));
        n.progress_ms = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "progress_ms"));
        cJSON *dev = cJSON_GetObjectItem(j, "device");
        snprintf(n.device, sizeof(n.device), "%s", cJSON_GetStringValue(cJSON_GetObjectItem(dev, "name")) ?: "");
        n.volume = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(dev, "volume_percent"));
        if (item) {
            snprintf(n.title, sizeof(n.title), "%s", cJSON_GetStringValue(cJSON_GetObjectItem(item, "name")) ?: "");
            n.duration_ms = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(item, "duration_ms"));
            /* Artists for a track, the show for an episode. */
            cJSON *artists = cJSON_GetObjectItem(item, "artists");
            int len = 0;
            cJSON *a;
            cJSON_ArrayForEach(a, artists)
            {
                const char *nm = cJSON_GetStringValue(cJSON_GetObjectItem(a, "name"));
                if (nm) len += snprintf(n.artist + len, sizeof(n.artist) - (size_t)len, "%s%s", len ? ", " : "", nm);
                if (len >= (int)sizeof(n.artist) - 1) break;
            }
            cJSON *show = cJSON_GetObjectItem(item, "show");
            if (!n.artist[0] && show) snprintf(n.artist, sizeof(n.artist), "%s", cJSON_GetStringValue(cJSON_GetObjectItem(show, "name")) ?: "");
            /* The art nearest 300 px. */
            cJSON *album = cJSON_GetObjectItem(item, "album");
            cJSON *imgs = cJSON_GetObjectItem(album ? album : item, "images");
            const char *best = NULL;
            int best_d = 1 << 30;
            cJSON *im;
            cJSON_ArrayForEach(im, imgs)
            {
                int w = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(im, "width"));
                int d = w > ART_PX ? (w - ART_PX) * 2 : ART_PX - w;   /* rather a bit small than too big */
                const char *u = cJSON_GetStringValue(cJSON_GetObjectItem(im, "url"));
                if (u && d < best_d) best = u, best_d = d;
            }
            if (best && strcmp(best, s_art_url)) {
                snprintf(s_art_url, sizeof(s_art_url), "%s", best);
                cJSON_Delete(j);
                j = NULL;
                fetch_art(s_art_url);
            }
        } else {
            n.nothing = true;
        }
        cJSON_Delete(j);
    } else {
        set_msg("Can't reach Spotify");
        return;
    }
    n.at_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    n.art_ver = s_art_ver;
    s_now = n;
    portEXIT_CRITICAL(&s_lock);
}

static void run_command(int cmd, char *body)
{
    if (esp_timer_get_time() > s_access_until && !refresh(body)) return;
    muse_spotify_now_t cur;
    muse_spotify_now(&cur);
    const char *method = "POST", *url = NULL;
    char vol[96];
    switch (cmd) {
    case MUSE_SPOTIFY_PLAY_PAUSE:
        method = "PUT";
        url = cur.playing ? "https://api.spotify.com/v1/me/player/pause" : "https://api.spotify.com/v1/me/player/play";
        break;
    case MUSE_SPOTIFY_NEXT: url = "https://api.spotify.com/v1/me/player/next"; break;
    case MUSE_SPOTIFY_PREV: url = "https://api.spotify.com/v1/me/player/previous"; break;
    case MUSE_SPOTIFY_VOL_UP:
    case MUSE_SPOTIFY_VOL_DOWN: {
        int v = cur.volume + (cmd == MUSE_SPOTIFY_VOL_UP ? 10 : -10);
        v = v < 0 ? 0 : v > 100 ? 100 : v;
        snprintf(vol, sizeof(vol), "https://api.spotify.com/v1/me/player/volume?volume_percent=%d", v);
        method = "PUT";
        url = vol;
        break;
    }
    default: return;
    }
    int st = http(method, url, true, "", body, BODY_MAX, NULL);
    if (st == 403) set_msg("Controls need Spotify Premium");
    else if (st == 404) set_msg("Start Spotify on a device first");
    else if (st >= 200 && st < 300) set_msg("");
    ESP_LOGI(TAG, "%s: HTTP %d", url, st);
}

static void worker(void *arg)
{
    (void)arg;
    char *body = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM);
    int64_t next = 0;
    while (s_open && body) {
        int cmd;
        TickType_t wait = pdMS_TO_TICKS(100);
        if (xQueueReceive(s_cmds, &cmd, wait) == pdTRUE) {
            run_command(cmd, body);
            next = esp_timer_get_time() + 400000;   /* see what it did soon */
        }
        if (esp_timer_get_time() >= next) {
            poll_player(body);
            next = esp_timer_get_time() + POLL_US;
        }
    }
    heap_caps_free(body);
    s_running = false;
    vTaskDelete(NULL);
}

void muse_spotify_open(void)
{
    load();
    if (!s_cmds) s_cmds = xQueueCreate(4, sizeof(int));
    s_open = true;
    if (!muse_spotify_linked()) {
        muse_spotify_now_t n = { 0 };
        snprintf(n.msg, sizeof(n.msg), "Link Spotify on the Mac:\nscripts/spotify_auth.py");
        portENTER_CRITICAL(&s_lock);
        s_now = n;
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    if (s_running) return;
    s_running = true;
    if (xTaskCreatePinnedToCoreWithCaps(worker, "spotify", 12 * 1024, NULL, 3, NULL, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_running = false;
        set_msg("Not enough memory");
    }
}

void muse_spotify_close(void)
{
    s_open = false;   /* the worker sees it and goes */
}

void muse_spotify_send(muse_spotify_cmd_t cmd)
{
    int c = cmd;
    if (s_cmds && s_running) xQueueSend(s_cmds, &c, 0);
}

bool muse_spotify_now(muse_spotify_now_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_now;
    portEXIT_CRITICAL(&s_lock);
    return out->linked;
}

const lv_image_dsc_t *muse_spotify_art(uint32_t *ver)
{
    *ver = s_art_ver;
    return s_art_ver ? &s_art : NULL;
}

void muse_spotify_tick(void)
{
    if (s_rt_dirty) {
        s_rt_dirty = false;
        muse_settings_set_spotify(NULL, s_new_rt);
    }
}

/* ---- the app ---- */

#include "buddy_ui.h"

static lv_obj_t *s_page, *s_art_box, *s_art_img, *s_title, *s_artist, *s_msg, *s_play, *s_ring;
static uint32_t s_art_shown;
static bool s_play_shown;

static void on_btn(lv_event_t *e)
{
    muse_spotify_cmd_t c = (muse_spotify_cmd_t)(intptr_t)lv_event_get_user_data(e);
    if (c == MUSE_SPOTIFY_PLAY_PAUSE && s_play) {
        /* Shown at once; the next poll puts it right if it didn't take. */
        s_play_shown = !s_play_shown;
        lv_label_set_text(lv_obj_get_child(s_play, 0), s_play_shown ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
    muse_spotify_send(c);
}

void muse_spotify_build(lv_obj_t *page)
{
    const bui_theme_t *t = bui_theme();
    s_page = page;
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    /* How far through the track, round the rim. */
    s_ring = lv_arc_create(page);
    lv_obj_remove_style_all(s_ring);
    lv_obj_set_size(s_ring, 458, 458);
    lv_obj_center(s_ring);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_arc_set_rotation(s_ring, 270);
    lv_arc_set_range(s_ring, 0, 1000);
    lv_obj_set_style_arc_width(s_ring, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(0x2c2c2e), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(s_ring, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(0x1ed760), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ring, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring, true, LV_PART_INDICATOR);
    lv_obj_move_background(s_ring);   /* under the back arrow, which sits on the rim */

    s_art_box = lv_obj_create(page);
    lv_obj_remove_style_all(s_art_box);
    lv_obj_set_size(s_art_box, 196, 196);
    lv_obj_align(s_art_box, LV_ALIGN_CENTER, 0, -74);
    lv_obj_set_style_radius(s_art_box, 26, 0);
    lv_obj_set_style_clip_corner(s_art_box, true, 0);
    lv_obj_set_style_bg_color(s_art_box, lv_color_hex(0x2c2c2e), 0);
    lv_obj_set_style_bg_opa(s_art_box, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_art_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_art_img = lv_image_create(s_art_box);
    lv_obj_center(s_art_img);
    lv_image_set_scale(s_art_img, 196 * 256 / 300);
    lv_obj_add_flag(s_art_img, LV_OBJ_FLAG_HIDDEN);

    s_title = bui_text(page, BUI_HEADLINE, t->label, "");
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_width(s_title, 300);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, 46);
    s_artist = bui_text(page, BUI_FOOTNOTE, t->secondary_label, "");
    lv_label_set_long_mode(s_artist, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_artist, 280);
    lv_obj_set_style_text_align(s_artist, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_artist, LV_ALIGN_CENTER, 0, 74);
    s_msg = bui_text(page, BUI_FOOTNOTE, 0xff9f0a, "");
    lv_obj_set_width(s_msg, 300);
    lv_obj_set_style_text_align(s_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_msg, LV_ALIGN_CENTER, 0, -74);
    lv_obj_add_flag(s_msg, LV_OBJ_FLAG_HIDDEN);

    s_play = bui_round_button(page, LV_SYMBOL_PLAY, 76, 0x1ed760, 0x000000, on_btn, (void *)(intptr_t)MUSE_SPOTIFY_PLAY_PAUSE);
    lv_obj_align(s_play, LV_ALIGN_CENTER, 0, 142);
    lv_obj_align(bui_round_button(page, LV_SYMBOL_PREV, 56, t->grouped, t->label, on_btn, (void *)(intptr_t)MUSE_SPOTIFY_PREV),
                 LV_ALIGN_CENTER, -88, 138);
    lv_obj_align(bui_round_button(page, LV_SYMBOL_NEXT, 56, t->grouped, t->label, on_btn, (void *)(intptr_t)MUSE_SPOTIFY_NEXT),
                 LV_ALIGN_CENTER, 88, 138);
    lv_obj_align(bui_round_button(page, LV_SYMBOL_MINUS, 44, t->grouped, t->label, on_btn, (void *)(intptr_t)MUSE_SPOTIFY_VOL_DOWN),
                 LV_ALIGN_CENTER, -170, 30);
    lv_obj_align(bui_round_button(page, LV_SYMBOL_PLUS, 44, t->grouped, t->label, on_btn, (void *)(intptr_t)MUSE_SPOTIFY_VOL_UP),
                 LV_ALIGN_CENTER, 170, 30);
    s_art_shown = 0;
    s_play_shown = false;
    muse_spotify_open();
    muse_spotify_app_tick();
}

void muse_spotify_app_tick(void)
{
    if (!s_page) return;
    muse_spotify_tick();
    muse_spotify_now_t n;
    muse_spotify_now(&n);
    const char *title = n.title[0] ? n.title : n.nothing ? "Nothing playing" : "";
    if (strcmp(lv_label_get_text(s_title), title)) lv_label_set_text(s_title, title);
    char sub[160];
    if (n.nothing) snprintf(sub, sizeof(sub), "Start something on your phone");
    else if (n.device[0] && n.artist[0]) snprintf(sub, sizeof(sub), "%s - %s", n.artist, n.device);
    else snprintf(sub, sizeof(sub), "%s", n.artist);
    if (strcmp(lv_label_get_text(s_artist), sub)) lv_label_set_text(s_artist, sub);
    lv_obj_set_flag(s_msg, LV_OBJ_FLAG_HIDDEN, !n.msg[0]);
    if (n.msg[0] && strcmp(lv_label_get_text(s_msg), n.msg)) lv_label_set_text(s_msg, n.msg);
    lv_obj_set_flag(s_art_box, LV_OBJ_FLAG_HIDDEN, n.msg[0] && !n.title[0]);
    if (n.linked && n.playing != s_play_shown) {
        s_play_shown = n.playing;
        lv_label_set_text(lv_obj_get_child(s_play, 0), n.playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
    /* Progress, moved on since the last poll while it plays. */
    int pos = n.progress_ms;
    if (n.playing) pos += (int)((esp_timer_get_time() - n.at_us) / 1000);
    int v = n.duration_ms > 0 ? (int)((int64_t)LV_MIN(pos, n.duration_ms) * 1000 / n.duration_ms) : 0;
    if (lv_arc_get_value(s_ring) != v) lv_arc_set_value(s_ring, v);
    uint32_t ver;
    const lv_image_dsc_t *art = muse_spotify_art(&ver);
    if (art && ver != s_art_shown) {
        s_art_shown = ver;
        lv_image_set_src(s_art_img, art);
        lv_image_set_scale(s_art_img, (uint32_t)(196 * 256 / (art->header.w ? art->header.w : 300)));
        lv_obj_remove_flag(s_art_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(s_art_box);
    }
}

void muse_spotify_app_close(void)
{
    muse_spotify_close();
    s_page = NULL;
}

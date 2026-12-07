/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "muse_redline.h"
#include "muse_spotify.h"
#include "muse_apps.h"
#include "muse_map.h"
#include "muse_gallery.h"
#include "muse_weather.h"
#include "muse_airplay.h"
#include "muse_face_edit.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "buddy_geo.h"
#include "buddy_gps.h"
#include "buddy_sd.h"
#include "buddy_track.h"
#include "esp_heap_caps.h"
#include "src/misc/cache/instance/lv_image_cache.h"   /* lv_image_cache_drop, when the cover changes */
#include "esp_log.h"
#include "muse_audio.h"
#include "muse_input.h"
#include "muse_media.h"
#include "muse_mem.h"
#include "muse_settings.h"
#include "muse_settings_ui.h"
#include "muse_ui.h"

#define REC_DIR "/sdcard/Recordings"
#define NOTE_DIR "/sdcard/Notes"
#define MUSIC_DIR "/sdcard/Music"
#define TRACK_DIR "/sdcard/Tracks"
#define MAP_DIR "/sdcard/Maps"

#define NAMES_MAX 48
#define NAME_LEN 64

/* One listing at a time: the page on screen. */
static char (*s_names)[NAME_LEN];
static int s_names_n;
static lv_obj_t *s_page;

static bool has_ext(const char *name, const char *a, const char *b)
{
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, a) || (b && !strcasecmp(dot, b)));
}

static int name_cmp(const void *a, const void *b) { return strcasecmp(a, b); }

/* Reads a folder into s_names, sorted. */
static int list_dir(const char *dir, const char *ext_a, const char *ext_b)
{
    if (!s_names) {
        s_names = heap_caps_malloc(NAMES_MAX * NAME_LEN, MUSE_BIG_CAPS);
    }
    s_names_n = 0;
    DIR *d = s_names ? opendir(dir) : NULL;
    if (!d) {
        return 0;
    }
    for (struct dirent *e = readdir(d); e && s_names_n < NAMES_MAX; e = readdir(d)) {
        if (e->d_name[0] != '.' && (!ext_a || has_ext(e->d_name, ext_a, ext_b))) {
            strlcpy(s_names[s_names_n++], e->d_name, NAME_LEN);
        }
    }
    closedir(d);
    qsort(s_names, (size_t)s_names_n, NAME_LEN, name_cmp);
    return s_names_n;
}

static void fmt_time(char *out, size_t cap, uint32_t ms)
{
    uint32_t s = ms / 1000;
    snprintf(out, cap, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static bool card_ready(lv_obj_t *list)
{
    if (buddy_sd_state() == BUDDY_SD_READY) {
        return true;
    }
    bui_row(list, LV_SYMBOL_SD_CARD, "Insert a microSD card", NULL, NULL, NULL);
    return false;
}

/* The next free name: dir/prefix-0001.ext */
static void next_path(char *out, size_t cap, const char *dir, const char *prefix, const char *ext)
{
    mkdir(dir, 0775);
    for (int i = 1; i < 10000; i++) {
        snprintf(out, cap, "%s/%s-%04d.%s", dir, prefix, i, ext);
        struct stat st;
        if (stat(out, &st)) {
            return;
        }
    }
}

/* ---------- Files ---------- */

static lv_obj_t *s_files_list, *s_files_head;
static buddy_sd_state_t s_files_state = BUDDY_SD_NONE;

static void files_fill(void)
{
    buddy_sd_info_t sd;
    buddy_sd_info(&sd);
    s_files_state = sd.state;
    lv_obj_clean(s_files_list);
    if (sd.state != BUDDY_SD_READY) {
        lv_label_set_text(s_files_head, sd.state == BUDDY_SD_BAD ? "Card unreadable" : "No card");
        bui_row(s_files_list, NULL, sd.state == BUDDY_SD_BAD ? "Format it as FAT32" : "Insert a microSD card", NULL,
                NULL, NULL);
        return;
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "%.1f GB free", (double)sd.free_bytes / (1024.0 * 1024.0 * 1024.0));
    lv_label_set_text(s_files_head, buf);
    DIR *d = opendir(buddy_sd_root());
    int n = 0;
    for (struct dirent *e = d ? readdir(d) : NULL; e && n < 40; e = readdir(d)) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "System Volume Information")) {
            continue;
        }
        bui_row(s_files_list, e->d_type == DT_DIR ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_FILE, e->d_name, NULL, NULL, NULL);
        n++;
    }
    if (d) {
        closedir(d);
    }
    if (!n) {
        bui_row(s_files_list, NULL, "Nothing here yet", NULL, NULL, NULL);
    }
}

static void files_build(lv_obj_t *page)
{
    s_files_head = bui_text(page, BUI_FOOTNOTE, bui_theme()->secondary_label, "");
    lv_obj_align(s_files_head, LV_ALIGN_TOP_MID, 0, 72);
    s_files_list = bui_list(page);
    files_fill();
}

static void files_tick(void)
{
    if (buddy_sd_state() != s_files_state) {
        files_fill();
    }
}

/* ---------- Recorder ---------- */

static lv_obj_t *s_rec_time, *s_rec_ring, *s_rec_btn, *s_rec_icon;

static void rec_show(void)
{
    muse_media_status_t m;
    muse_media_status(&m);
    bool on = m.state == MUSE_MEDIA_RECORDING;
    char t[16];
    fmt_time(t, sizeof(t), on ? m.pos_ms : 0);
    lv_label_set_text(s_rec_time, t);
    bui_ring_set(s_rec_ring, on ? (int)(m.level * 1000) : 0);
    lv_label_set_text(s_rec_icon, on ? LV_SYMBOL_STOP : "REC");
}

static void on_rec(lv_event_t *e)
{
    (void)e;
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state == MUSE_MEDIA_RECORDING) {
        muse_media_stop();
    } else if (buddy_sd_state() != BUDDY_SD_READY) {
        bui_alert("No card", "Insert a microSD card to record.", "OK", false, NULL, NULL);
    } else {
        char path[96];
        next_path(path, sizeof(path), REC_DIR, "rec", "wav");
        if (!muse_media_record(path)) {
            bui_alert("Microphone busy", "Finish talking to Muse first.", "OK", false, NULL, NULL);
        }
    }
    rec_show();
}

static void on_play_rec(lv_event_t *e)
{
    char path[160];
    snprintf(path, sizeof(path), REC_DIR "/%s", s_names[(int)(intptr_t)lv_event_get_user_data(e)]);
    muse_media_play(path);
}

static void on_rec_list(lv_event_t *e)
{
    (void)e;
    lv_obj_t *p = bui_nav_push(lv_obj_get_parent(s_page), "Recordings", NULL, NULL);
    lv_obj_t *list = bui_list(p);
    int n = list_dir(REC_DIR, ".wav", NULL);
    for (int i = n - 1; i >= 0; i--) {
        char path[160], len[16];
        snprintf(path, sizeof(path), REC_DIR "/%s", s_names[i]);
        struct stat st;
        fmt_time(len, sizeof(len), stat(path, &st) ? 0 : (uint32_t)(st.st_size / 32));
        bui_row(list, LV_SYMBOL_PLAY, s_names[i], len, on_play_rec, (void *)(intptr_t)i);
    }
    if (!n) {
        bui_row(list, NULL, "No recordings yet", NULL, NULL, NULL);
    }
}

static void rec_build(lv_obj_t *page)
{
    s_page = page;
    const bui_theme_t *t = bui_theme();
    s_rec_time = bui_text(page, BUI_LARGE_TITLE, t->label, "0:00");
    lv_obj_align(s_rec_time, LV_ALIGN_TOP_MID, 0, 86);
    s_rec_ring = bui_ring(page, 190, 10, t->red);
    lv_obj_align(s_rec_ring, LV_ALIGN_CENTER, 0, 20);
    s_rec_btn = bui_round_button(page, "REC", 130, t->red, 0xffffff, on_rec, NULL);
    lv_obj_align(s_rec_btn, LV_ALIGN_CENTER, 0, 20);
    s_rec_icon = lv_obj_get_child(s_rec_btn, 0);
    lv_obj_t *b = bui_button(page, "Recordings", BUI_BUTTON_PLAIN, on_rec_list, NULL);
    lv_obj_set_size(b, 200, 50);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, -34);
    rec_show();
}

/* ---------- Notes ---------- */

static lv_obj_t *s_notes_list;
static char s_note_path[160];

static void notes_fill(void);

static void on_note_delete_yes(void *arg)
{
    (void)arg;
    remove(s_note_path);
    bui_nav_pop();
    notes_fill();
}

static void on_note_delete(lv_event_t *e)
{
    (void)e;
    bui_alert("Delete this note?", NULL, "Delete", true, on_note_delete_yes, NULL);
}

static void on_note_send(lv_event_t *e)
{
    (void)e;
    FILE *f = fopen(s_note_path, "r");
    if (!f) {
        return;
    }
    char *buf = heap_caps_malloc(2048, MUSE_BIG_CAPS);
    if (buf) {
        int n = snprintf(buf, 2048, "Please keep this note of mine: ");
        n += (int)fread(buf + n, 1, (size_t)(2047 - n), f);
        buf[n] = 0;
        muse_input_send_chat(buf);
        free(buf);
    }
    fclose(f);
    muse_ui_show_face();
}

static void on_note_open(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    snprintf(s_note_path, sizeof(s_note_path), NOTE_DIR "/%s", s_names[i]);
    if (has_ext(s_names[i], ".wav", NULL)) {
        muse_media_play(s_note_path);
        return;
    }
    lv_obj_t *p = bui_nav_push(lv_obj_get_parent(s_page), "Note", NULL, NULL);
    lv_obj_t *list = bui_list(p);
    char text[600] = "";
    FILE *f = fopen(s_note_path, "r");
    if (f) {
        text[fread(text, 1, sizeof(text) - 1, f)] = 0;
        fclose(f);
    }
    lv_obj_t *body = bui_text(list, BUI_BODY, bui_theme()->label, text);
    lv_obj_set_width(body, lv_pct(100));
    bui_button(list, "Send to Muse", BUI_BUTTON_BORDERED, on_note_send, NULL);
    bui_button(list, "Delete", BUI_BUTTON_DESTRUCTIVE, on_note_delete, NULL);
}

static void on_note_text(const char *text)
{
    muse_ui_show_apps();
    if (text[0]) {
        char path[96];
        next_path(path, sizeof(path), NOTE_DIR, "note", "txt");
        FILE *f = fopen(path, "w");
        if (f) {
            fputs(text, f);
            fclose(f);
        }
    }
    /* Back to Notes (saved or cancelled), not the grid: it closed when the
     * keyboard in Settings took the screen. */
    if (!muse_drawer_in_app()) muse_drawer_open_named("Notes");
    else notes_fill();
}

static void on_note_new(lv_event_t *e)
{
    (void)e;
    if (buddy_sd_state() != BUDDY_SD_READY) {
        bui_alert("No card", "Insert a microSD card for notes.", "OK", false, NULL, NULL);
        return;
    }
    muse_ui_open_settings(NULL);
    muse_settings_ui_ask_text("New note", 500, on_note_text);
}

static lv_obj_t *s_note_voice_lbl;
static bool s_note_rec;   /* recording, as the list was last filled */

static void on_note_voice(lv_event_t *e)
{
    (void)e;
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state == MUSE_MEDIA_RECORDING) {
        muse_media_stop();
        notes_fill();
        return;
    }
    if (buddy_sd_state() != BUDDY_SD_READY) {
        bui_alert("No card", "Insert a microSD card for notes.", "OK", false, NULL, NULL);
        return;
    }
    char path[96];
    next_path(path, sizeof(path), NOTE_DIR, "voice", "wav");
    if (muse_media_record(path)) {
        lv_label_set_text(s_note_voice_lbl, "Stop");
        s_note_rec = true;
    }
}

/* A note's first line, for its row. */
static void note_title(const char *name, char *out, size_t cap)
{
    char path[160];
    snprintf(path, sizeof(path), NOTE_DIR "/%s", name);
    strlcpy(out, name, cap);
    if (has_ext(name, ".wav", NULL)) {
        return;
    }
    FILE *f = fopen(path, "r");
    if (f) {
        size_t n = fread(out, 1, cap - 1, f);
        out[n] = 0;
        char *nl = strchr(out, '\n');
        if (nl) *nl = 0;
        fclose(f);
    }
}

static void notes_fill(void)
{
    /* The page may be gone: typing a note returns to the drawer, which can
     * close the app (and its list) before the note is saved. */
    if (!s_notes_list || !lv_obj_is_valid(s_notes_list)) {
        s_notes_list = NULL;
        return;
    }
    muse_media_status_t m;
    muse_media_status(&m);
    s_note_rec = m.state == MUSE_MEDIA_RECORDING;   /* one still going from before, or from button C */
    lv_obj_clean(s_notes_list);
    if (!card_ready(s_notes_list)) {
        return;
    }
    bui_button(s_notes_list, "New note", BUI_BUTTON_PROMINENT, on_note_new, NULL);
    lv_obj_t *v = bui_button(s_notes_list, s_note_rec ? "Stop" : "Voice note", BUI_BUTTON_BORDERED, on_note_voice, NULL);
    s_note_voice_lbl = lv_obj_get_child(v, 0);
    int n = list_dir(NOTE_DIR, ".txt", ".wav");
    for (int i = n - 1; i >= 0; i--) {
        char title[48];
        note_title(s_names[i], title, sizeof(title));
        bui_row(s_notes_list, has_ext(s_names[i], ".wav", NULL) ? LV_SYMBOL_AUDIO : LV_SYMBOL_EDIT, title, NULL,
                on_note_open, (void *)(intptr_t)i);
    }
}

static void notes_build(lv_obj_t *page)
{
    s_page = page;
    s_notes_list = bui_list(page);
    notes_fill();
}

/* A recording stopped elsewhere (button C): the button said Stop, and a tap
 * started another. The list follows, with the new note in it. */
static void notes_tick(void)
{
    muse_media_status_t m;
    muse_media_status(&m);
    if ((m.state == MUSE_MEDIA_RECORDING) != s_note_rec) notes_fill();
}

/* ---------- Music ---------- */

static lv_obj_t *s_mus_title, *s_mus_ring, *s_mus_play, *s_mus_time;
static int s_track = -1;
static bool s_mus_auto;

static void mus_start(int i)
{
    if (s_names_n == 0) {
        return;
    }
    s_track = (i + s_names_n) % s_names_n;
    char path[160];
    snprintf(path, sizeof(path), MUSIC_DIR "/%s", s_names[s_track]);
    s_mus_auto = muse_media_play(path);
    if (s_mus_title) {
        lv_label_set_text(s_mus_title, s_names[s_track]);
    }
}

static void mus_show(void)
{
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state == MUSE_MEDIA_IDLE && s_mus_auto) {
        mus_start(s_track + 1);     /* the track ended: on to the next */
        return;
    }
    if (!s_mus_ring) {
        return;
    }
    bui_ring_set(s_mus_ring, m.len_ms ? (int)((uint64_t)m.pos_ms * 1000 / m.len_ms) : 0);
    lv_label_set_text(lv_obj_get_child(s_mus_play, 0), m.state == MUSE_MEDIA_PLAYING ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    char a[12], b[12], t[32];
    fmt_time(a, sizeof(a), m.pos_ms);
    fmt_time(b, sizeof(b), m.len_ms);
    snprintf(t, sizeof(t), "%s / %s", a, b);
    lv_label_set_text(s_mus_time, t);
}

static void on_mus_play(lv_event_t *e)
{
    (void)e;
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state == MUSE_MEDIA_IDLE) {
        mus_start(s_track < 0 ? 0 : s_track);
    } else {
        muse_media_pause(m.state == MUSE_MEDIA_PLAYING);
    }
    mus_show();
}

static void on_mus_skip(lv_event_t *e) { mus_start(s_track + (int)(intptr_t)lv_event_get_user_data(e)); }

static void on_mus_popped(void *arg)
{
    (void)arg;
    s_mus_ring = NULL;      /* it plays on behind the other screens */
    s_mus_title = NULL;
}

static void mus_player(void)
{
    const bui_theme_t *t = bui_theme();
    lv_obj_t *p = bui_nav_push(lv_obj_get_parent(s_page), "Now Playing", on_mus_popped, NULL);
    s_mus_ring = bui_ring(p, 310, 8, bui_accent());
    lv_obj_align(s_mus_ring, LV_ALIGN_CENTER, 0, 30);
    s_mus_title = bui_text(p, BUI_HEADLINE, t->label, s_track >= 0 ? s_names[s_track] : "");
    lv_label_set_long_mode(s_mus_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_width(s_mus_title, 230);
    lv_obj_set_style_text_align(s_mus_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_mus_title, LV_ALIGN_CENTER, 0, -50);
    s_mus_time = bui_text(p, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_mus_time, LV_ALIGN_CENTER, 0, 110);
    s_mus_play = bui_round_button(p, LV_SYMBOL_PAUSE, 92, bui_accent(), t->background, on_mus_play, NULL);
    lv_obj_align(s_mus_play, LV_ALIGN_CENTER, 0, 34);
    lv_obj_align(bui_round_button(p, LV_SYMBOL_PREV, 62, t->grouped, t->label, on_mus_skip, (void *)-1), LV_ALIGN_CENTER, -96, 34);
    lv_obj_align(bui_round_button(p, LV_SYMBOL_NEXT, 62, t->grouped, t->label, on_mus_skip, (void *)1), LV_ALIGN_CENTER, 96, 34);
    mus_show();
}

static void on_mus_track(lv_event_t *e)
{
    mus_start((int)(intptr_t)lv_event_get_user_data(e));
    mus_player();
}

static void on_mus_stop(lv_event_t *e)
{
    (void)e;
    s_mus_auto = false;
    muse_media_stop();
}

static void on_mus_volume(lv_event_t *e)
{
    muse_settings_set_volume(lv_slider_get_value(lv_event_get_current_target(e)));
}

/* AirPlay: on only while this app is open and it's switched on here (it costs
 * RAM and power). While something plays, its Now Playing page: the cover,
 * the title, the sender's controls, and the music's spectrum round the rim. */
static lv_obj_t *s_ap_lbl, *s_ap_row;
static uint32_t s_ap_seq = UINT32_MAX;
static bool s_ap_opened;   /* its page came up for this connection */

/* The cover, kept while the app's open (its page can close and open again). */
static muse_np_art_t s_ap_art;
static lv_image_dsc_t s_ap_art_dsc;

static lv_obj_t *s_apl, *s_apl_img, *s_apl_none, *s_apl_title, *s_apl_artist, *s_apl_play, *s_apl_viz;
static lv_timer_t *s_apl_timer;
static uint32_t s_apl_seq = UINT32_MAX;
static uint32_t s_apl_color;

/*
 * The spectrum: a bar per band down each side of the rim, mirrored, bass at
 * the bottom and treble up by the top, leaving the top clear for the back
 * chevron and its mirror. A bar is a dot when its band is quiet. Each frame
 * only the groups of bars that changed are redrawn, a few small areas rather
 * than the screen (the cover never is).
 */
#define VIZ_GAP_DEG 56     /* none within this of the top */
#define VIZ_R0 204         /* bars start here, clear of the controls */
#define VIZ_LEN 25         /* a full band's extra length */
#define VIZ_W 6
#define VIZ_GROUP 3        /* bars redrawn together */
#define VIZ_GROUPS (MUSE_NP_BANDS / VIZ_GROUP)
#define VIZ_FRAME_MS 33
static uint8_t s_viz_len[MUSE_NP_BANDS];   /* each band's bar now, px past VIZ_R0 */
static float s_viz_dx[MUSE_NP_BANDS], s_viz_dy[MUSE_NP_BANDS];

static void viz_setup(void)
{
    float span = (180.0f - VIZ_GAP_DEG) * (float)M_PI / 180.0f;
    for (int i = 0; i < MUSE_NP_BANDS; i++) {
        float a = (float)M_PI - (i + 0.5f) * span / MUSE_NP_BANDS;   /* from the top, clockwise */
        s_viz_dx[i] = sinf(a);
        s_viz_dy[i] = -cosf(a);
        s_viz_len[i] = 0;
    }
}

/* A group's bars at full length, both sides, as two areas. */
static void viz_group_area(lv_obj_t *o, int g, lv_area_t *right, lv_area_t *left)
{
    lv_area_t c;
    lv_obj_get_coords(o, &c);
    float cx = (c.x1 + c.x2 + 1) / 2.0f, cy = (c.y1 + c.y2 + 1) / 2.0f;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (int i = g * VIZ_GROUP; i < (g + 1) * VIZ_GROUP; i++) {
        for (int r = VIZ_R0; r <= VIZ_R0 + VIZ_LEN; r += VIZ_LEN) {
            float x = s_viz_dx[i] * r, y = s_viz_dy[i] * r;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    int pad = VIZ_W / 2 + 2;
    right->x1 = (int32_t)(cx + x0) - pad;
    right->x2 = (int32_t)(cx + x1) + pad;
    right->y1 = left->y1 = (int32_t)(cy + y0) - pad;
    right->y2 = left->y2 = (int32_t)(cy + y1) + pad;
    left->x1 = (int32_t)(cx - x1) - pad;
    left->x2 = (int32_t)(cx - x0) + pad;
}

static bool areas_meet(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

static void viz_draw(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(o, &c);
    float cx = (c.x1 + c.x2 + 1) / 2.0f, cy = (c.y1 + c.y2 + 1) / 2.0f;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(s_apl_color);
    d.width = VIZ_W;
    d.round_start = d.round_end = 1;
    const lv_area_t *clip = &layer->_clip_area;
    for (int g = 0; g < VIZ_GROUPS; g++) {
        lv_area_t ar, al;
        viz_group_area(o, g, &ar, &al);
        bool r_in = areas_meet(&ar, clip), l_in = areas_meet(&al, clip);
        if (!r_in && !l_in) continue;
        for (int i = g * VIZ_GROUP; i < (g + 1) * VIZ_GROUP; i++) {
            float r1 = VIZ_R0 + s_viz_len[i] + 0.5f;   /* silent: a dot, not nothing */
            /* Quiet bands dim, loud ones full. */
            d.opa = (lv_opa_t)(110 + 145 * s_viz_len[i] / VIZ_LEN);
            for (int side = 0; side < 2; side++) {
                if (!(side ? l_in : r_in)) continue;
                float sx = side ? -s_viz_dx[i] : s_viz_dx[i];
                d.p1.x = cx + sx * VIZ_R0;
                d.p1.y = cy + s_viz_dy[i] * VIZ_R0;
                d.p2.x = cx + sx * r1;
                d.p2.y = cy + s_viz_dy[i] * r1;
                lv_draw_line(layer, &d);
            }
        }
    }
}

static void viz_step(void)
{
    uint8_t b[MUSE_NP_BANDS];
    muse_airplay_bands(b);
    bool changed[VIZ_GROUPS] = { 0 };
    for (int i = 0; i < MUSE_NP_BANDS; i++) {
        uint8_t len = (uint8_t)((b[i] * VIZ_LEN + 127) / 255);
        if (len != s_viz_len[i]) {
            s_viz_len[i] = len;
            changed[i / VIZ_GROUP] = true;
        }
    }
    for (int g = 0; g < VIZ_GROUPS; g++) {
        if (!changed[g]) continue;
        lv_area_t ar, al;
        viz_group_area(s_apl_viz, g, &ar, &al);
        lv_obj_invalidate_area(s_apl_viz, &ar);
        lv_obj_invalidate_area(s_apl_viz, &al);
    }
}

/* The cover the receiver decoded last, if it's new: kept for the pages. */
static bool ap_take_art(void)
{
    muse_np_art_t a;
    if (!muse_airplay_art(&a)) return false;
    if (s_apl_img) {
        lv_image_set_src(s_apl_img, NULL);
    }
    lv_image_cache_drop(&s_ap_art_dsc);
    heap_caps_free(s_ap_art.px);
    s_ap_art = a;
    muse_np_round(&s_ap_art, 20, bui_theme()->background);
    s_ap_art_dsc = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                    .w = (uint32_t)a.w, .h = (uint32_t)a.h, .stride = (uint32_t)a.w * 2 },
        .data_size = (uint32_t)a.w * a.h * 2,
        .data = (const uint8_t *)a.px,
    };
    return true;
}

static void apl_show_art(void)
{
    bool has = s_ap_art.px != NULL;
    s_apl_color = has && s_ap_art.tint ? s_ap_art.tint : bui_accent();
    if (has) {
        lv_image_set_src(s_apl_img, &s_ap_art_dsc);
        lv_obj_remove_flag(s_apl_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_apl_none, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_apl_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_apl_none, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_bg_color(s_apl_play, lv_color_hex(s_apl_color), 0);
    lv_obj_invalidate(s_apl_viz);
}

static void apl_show(void)
{
    muse_airplay_status_t a;
    muse_airplay_status(&a);
    if (a.seq == s_apl_seq) return;
    s_apl_seq = a.seq;
    lv_label_set_text(s_apl_title, a.title[0] ? a.title : (a.connected ? "AirPlay" : "Not connected"));
    lv_label_set_text(s_apl_artist, a.artist[0] ? a.artist : a.album);
    lv_label_set_text(lv_obj_get_child(s_apl_play, 0), a.playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
}

static void apl_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_apl || muse_ui_dark()) return;
    if (ap_take_art()) apl_show_art();
    apl_show();
    viz_step();
}

static void on_apl_play(lv_event_t *e) { (void)e; muse_airplay_play_pause(); }
static void on_apl_skip(lv_event_t *e)
{
    if ((intptr_t)lv_event_get_user_data(e) < 0) muse_airplay_prev();
    else muse_airplay_next();
}

static void apl_gone(void)
{
    if (s_apl_timer) lv_timer_delete(s_apl_timer);
    s_apl_timer = NULL;
    s_apl = s_apl_img = s_apl_none = s_apl_title = s_apl_artist = s_apl_play = s_apl_viz = NULL;
}

static void on_apl_popped(void *arg) { (void)arg; apl_gone(); }

static void ap_player(void)
{
    if (s_apl) return;
    const bui_theme_t *t = bui_theme();
    lv_obj_t *p = bui_nav_push(lv_obj_get_parent(s_page), "AirPlay", on_apl_popped, NULL);
    if (!p) return;
    s_apl = p;
    viz_setup();

    s_apl_viz = lv_obj_create(p);
    lv_obj_remove_style_all(s_apl_viz);
    lv_obj_set_size(s_apl_viz, lv_pct(100), lv_pct(100));
    lv_obj_remove_flag(s_apl_viz, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_apl_viz, viz_draw, LV_EVENT_DRAW_MAIN, NULL);

    /* The cover, or a plate with a note while there's none. */
    s_apl_none = lv_obj_create(p);
    lv_obj_remove_style_all(s_apl_none);
    lv_obj_set_size(s_apl_none, MUSE_AIRPLAY_ART_PX, MUSE_AIRPLAY_ART_PX);
    lv_obj_set_style_radius(s_apl_none, 20, 0);
    lv_obj_set_style_bg_color(s_apl_none, lv_color_hex(t->grouped), 0);
    lv_obj_set_style_bg_opa(s_apl_none, LV_OPA_COVER, 0);
    lv_obj_align(s_apl_none, LV_ALIGN_TOP_MID, 0, 96);
    lv_obj_t *g = lv_image_create(s_apl_none);
    lv_image_set_src(g, &bui_glyph_music);
    lv_obj_set_style_image_recolor(g, lv_color_hex(t->secondary_label), 0);
    lv_obj_set_style_image_recolor_opa(g, LV_OPA_COVER, 0);
    lv_image_set_scale(g, 384);
    lv_obj_center(g);
    s_apl_img = lv_image_create(p);
    lv_obj_align(s_apl_img, LV_ALIGN_TOP_MID, 0, 96);

    s_apl_title = bui_text(p, BUI_HEADLINE, t->label, "");
    lv_label_set_long_mode(s_apl_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_width(s_apl_title, 260);
    lv_obj_set_style_text_align(s_apl_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_apl_title, LV_ALIGN_TOP_MID, 0, 288);
    s_apl_artist = bui_text(p, BUI_FOOTNOTE, t->secondary_label, "");
    lv_label_set_long_mode(s_apl_artist, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s_apl_artist, 240);
    lv_obj_set_style_text_align(s_apl_artist, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_apl_artist, LV_ALIGN_TOP_MID, 0, 316);

    s_apl_play = bui_round_button(p, LV_SYMBOL_PLAY, 68, bui_accent(), t->background, on_apl_play, NULL);
    lv_obj_align(s_apl_play, LV_ALIGN_TOP_MID, 0, 344);
    lv_obj_align(bui_round_button(p, LV_SYMBOL_PREV, 52, t->grouped, t->label, on_apl_skip, (void *)-1),
                 LV_ALIGN_TOP_MID, -80, 352);
    lv_obj_align(bui_round_button(p, LV_SYMBOL_NEXT, 52, t->grouped, t->label, on_apl_skip, (void *)1),
                 LV_ALIGN_TOP_MID, 80, 352);

    ap_take_art();
    apl_show_art();
    s_apl_seq = UINT32_MAX;
    apl_show();
    s_apl_timer = lv_timer_create(apl_tick, VIZ_FRAME_MS, NULL);
}

static void on_ap_open(lv_event_t *e) { (void)e; ap_player(); }

static void ap_show(void)
{
    if (!s_ap_lbl) return;
    if (!s_apl) ap_take_art();   /* ready for when its page opens */
    muse_airplay_status_t a;
    muse_airplay_status(&a);
    /* Something started playing: its page comes up, once a connection (it
     * stays closed if it's closed), unless the card's player is up. */
    if (!a.connected) s_ap_opened = false;
    if (a.playing && !s_ap_opened && !s_apl && !s_mus_ring) ap_player();
    if (a.playing) s_ap_opened = true;
    uint32_t seq = a.seq ^ (a.running << 30) ^ ((uint32_t)muse_airplay_wanted() << 31);
    if (seq == s_ap_seq) return;
    s_ap_seq = seq;
    char t[160];
    if (!muse_airplay_wanted()) {
        snprintf(t, sizeof(t), "Play from an iPhone or Mac to Buddy's speaker.");
    } else if (!a.running) {
        snprintf(t, sizeof(t), "Starting once Wi-Fi is connected.");
    } else if (a.playing && a.title[0]) {
        snprintf(t, sizeof(t), "%s\n%s", a.title, a.artist);
    } else if (a.connected) {
        snprintf(t, sizeof(t), a.playing ? "Playing from AirPlay" : "Connected");
    } else {
        snprintf(t, sizeof(t), "Choose \"Buddy\" in AirPlay on your iPhone or Mac.");
    }
    lv_label_set_text(s_ap_lbl, t);
    if (a.connected) lv_obj_remove_flag(s_ap_row, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_ap_row, LV_OBJ_FLAG_HIDDEN);
}

static void on_airplay(lv_event_t *e)
{
    muse_airplay_set(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
    s_ap_seq = UINT32_MAX;
    ap_show();
}

static void mus_build(lv_obj_t *page)
{
    s_page = page;
    muse_airplay_app(true);
    lv_obj_t *list = bui_list(page);
    bui_toggle(list, "AirPlay", muse_airplay_wanted(), on_airplay, NULL);
    s_ap_lbl = bui_text(list, BUI_FOOTNOTE, bui_theme()->secondary_label, "");
    lv_obj_set_width(s_ap_lbl, lv_pct(100));
    lv_obj_set_style_text_align(s_ap_lbl, LV_TEXT_ALIGN_CENTER, 0);
    s_ap_row = bui_row(list, LV_SYMBOL_AUDIO, "Now Playing", NULL, on_ap_open, NULL);
    lv_obj_add_flag(s_ap_row, LV_OBJ_FLAG_HIDDEN);
    s_ap_opened = false;
    s_ap_seq = UINT32_MAX;
    ap_show();
    if (!card_ready(list)) {
        return;
    }
    int n = list_dir(MUSIC_DIR, ".mp3", ".wav");
    bui_slider(list, "Volume", 0, 100, muse_settings_volume(), on_mus_volume, NULL);
    for (int i = 0; i < n; i++) {
        bui_row(list, LV_SYMBOL_AUDIO, s_names[i], NULL, on_mus_track, (void *)(intptr_t)i);
    }
    if (n) {
        bui_button(list, "Stop", BUI_BUTTON_DESTRUCTIVE, on_mus_stop, NULL);
    } else {
        lv_obj_t *h = bui_text(list, BUI_SUBHEADLINE, bui_theme()->secondary_label,
                               "Copy MP3 or WAV files to a Music folder on the card.");
        lv_obj_set_width(h, lv_pct(100));
        lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
    }
}

static void mus_close(void)
{
    s_ap_lbl = s_ap_row = NULL;
    apl_gone();
    muse_airplay_app(false);   /* AirPlay only while Music is open */
    lv_image_cache_drop(&s_ap_art_dsc);
    heap_caps_free(s_ap_art.px);   /* the pages that showed it are gone */
    memset(&s_ap_art, 0, sizeof(s_ap_art));
}

static void mus_tick(void)
{
    mus_show();
    ap_show();
}

/* Keeps a playlist going after its page closes. */
static void mus_background(void)
{
    if (s_mus_auto && !s_mus_ring) {
        mus_show();
    }
}

/* ---------- GPS shared ---------- */

#define TRACK_MAX 4096

static buddy_track_t s_track_log;
static bool s_track_on, s_track_back;
static float s_heading;
static bool s_heading_ok;

static bool gps_now(buddy_gps_status_t *g)
{
    buddy_gps_status(g);
    if (g->fix.valid && g->fix_age_ms < 5000 && g->fix.speed_mps > 0.7f) {
        s_heading = g->fix.course_deg;
        s_heading_ok = true;
    }
    return g->fix.valid && g->fix_age_ms < 5000;
}

static const char *gps_problem(const buddy_gps_status_t *g)
{
    static char buf[40];
    if (!g->heard) {
        return "No GPS module found";
    }
    /* fix.sats counts only those used in a fix: 0 until there is one. */
    if (!g->fix.sky_heard) {
        return "No satellites yet";
    }
    snprintf(buf, sizeof(buf), "Searching, %d satellites", g->fix.sky_heard);
    return buf;
}

/* A chevron pointing at deg, turned on screen around (cx, cy). */
static void arrow_points(lv_point_precise_t *p, float deg, float r, float cx, float cy)
{
    float a = deg * (float)M_PI / 180.0f, s = sinf(a), c = cosf(a);
    static const float SHAPE[4][2] = { { -0.62f, 0.72f }, { 0, -1 }, { 0.62f, 0.72f }, { 0, 0.35f } };
    for (int i = 0; i < 5; i++) {
        const float *q = SHAPE[i & 3];
        p[i].x = (lv_value_precise_t)(cx + (q[0] * c - q[1] * s) * r);
        p[i].y = (lv_value_precise_t)(cy + (q[0] * s + q[1] * c) * r);
    }
}

static lv_obj_t *make_arrow(lv_obj_t *page, uint32_t color, lv_point_precise_t *p)
{
    lv_obj_t *l = lv_line_create(page);
    lv_obj_set_style_line_width(l, 10, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(color), 0);
    lv_obj_set_size(l, lv_pct(100), lv_pct(100));
    lv_line_set_points_mutable(l, p, 5);
    return l;
}

/* ---------- Compass ---------- */

static lv_obj_t *s_cmp_head, *s_cmp_sub, *s_cmp_marks[4], *s_cmp_needle;
static lv_point_precise_t s_cmp_pts[5];

static void cmp_tick(void)
{
    buddy_gps_status_t g;
    bool fix = gps_now(&g);
    char buf[48];
    if (s_heading_ok) {
        static const char *const NAMES[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
        snprintf(buf, sizeof(buf), "%.0f° %s", (double)s_heading, NAMES[(int)((s_heading + 22.5f) / 45.0f) & 7]);
        lv_label_set_text(s_cmp_head, buf);
    } else {
        lv_label_set_text(s_cmp_head, "--");
    }
    if (!fix) {
        lv_label_set_text(s_cmp_sub, gps_problem(&g));
    } else if (g.fix.speed_mps <= 0.7f) {
        lv_label_set_text(s_cmp_sub, "Walk to get a heading");
    } else {
        snprintf(buf, sizeof(buf), "%.1f km/h, %d satellites", (double)(g.fix.speed_mps * 3.6f), g.fix.sats);
        lv_label_set_text(s_cmp_sub, buf);
    }
    for (int i = 0; i < 4; i++) {
        float a = ((float)i * 90 - s_heading) * (float)M_PI / 180.0f;
        lv_obj_align(s_cmp_marks[i], LV_ALIGN_CENTER, (int)(150 * sinf(a)), (int)(-150 * cosf(a)) + 30);
    }
}

static void cmp_build(lv_obj_t *page)
{
    const bui_theme_t *t = bui_theme();
    static const char *const MARKS[] = { "N", "E", "S", "W" };
    for (int i = 0; i < 4; i++) {
        s_cmp_marks[i] = bui_text(page, BUI_HEADLINE, i ? t->secondary_label : t->red, MARKS[i]);
    }
    arrow_points(s_cmp_pts, 0, 44, 233, 214);
    s_cmp_needle = make_arrow(page, bui_accent(), s_cmp_pts);
    lv_obj_add_flag(s_cmp_needle, LV_OBJ_FLAG_IGNORE_LAYOUT);
    s_cmp_head = bui_text(page, BUI_TITLE, t->label, "--");
    lv_obj_align(s_cmp_head, LV_ALIGN_CENTER, 0, 62);
    s_cmp_sub = bui_text(page, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_cmp_sub, LV_ALIGN_CENTER, 0, 100);
    cmp_tick();
}

/* ---------- Backtrack ---------- */

static lv_obj_t *s_bt_big, *s_bt_sub, *s_bt_arrow, *s_bt_rec, *s_bt_go;
static lv_point_precise_t s_bt_pts[5];

static void track_save(double lat, double lon)
{
    if (buddy_sd_state() != BUDDY_SD_READY) {
        return;
    }
    mkdir(TRACK_DIR, 0775);
    FILE *f = fopen(TRACK_DIR "/route.csv", "a");
    if (f) {
        fprintf(f, "%.6f,%.6f\n", lat, lon);
        fclose(f);
    }
}

/* Runs all the time, so a route keeps recording with the app closed. */
static void track_timer(lv_timer_t *t)
{
    (void)t;
    mus_background();
    if (!s_track_on) {
        return;
    }
    buddy_gps_status_t g;
    if (gps_now(&g) && buddy_track_add(&s_track_log, g.fix.lat, g.fix.lon)) {
        track_save(g.fix.lat, g.fix.lon);
    }
}

static void bt_labels(void)
{
    lv_label_set_text(lv_obj_get_child(s_bt_rec, 0), s_track_on ? "Stop route" : "Record route");
    lv_label_set_text(lv_obj_get_child(s_bt_go, 0), s_track_back ? "Stop" : "Take me back");
}

static void bt_tick(void)
{
    buddy_gps_status_t g;
    bool fix = gps_now(&g);
    char buf[48];
    lv_obj_set_flag(s_bt_arrow, LV_OBJ_FLAG_HIDDEN, !s_track_back || !fix);
    if (!fix) {
        lv_label_set_text(s_bt_big, "--");
        lv_label_set_text(s_bt_sub, gps_problem(&g));
        return;
    }
    if (s_track_back) {
        buddy_track_step_t st;
        buddy_track_back(&s_track_log, g.fix.lat, g.fix.lon, &st);
        if (st.arrived) {
            lv_label_set_text(s_bt_big, "Arrived");
            lv_label_set_text(s_bt_sub, "You're back at the start");
            lv_obj_add_flag(s_bt_arrow, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        arrow_points(s_bt_pts, (float)st.bearing_deg - s_heading, 56, 233, 178);
        lv_line_set_points_mutable(s_bt_arrow, s_bt_pts, 5);
        snprintf(buf, sizeof(buf), st.remaining_m < 1000 ? "%.0f m" : "%.2f km",
                 st.remaining_m < 1000 ? st.remaining_m : st.remaining_m / 1000);
        lv_label_set_text(s_bt_big, buf);
        snprintf(buf, sizeof(buf), "Next point in %.0f m", st.next_m);
        lv_label_set_text(s_bt_sub, buf);
        return;
    }
    double m = s_track_log.length_m;
    snprintf(buf, sizeof(buf), m < 1000 ? "%.0f m" : "%.2f km", m < 1000 ? m : m / 1000);
    lv_label_set_text(s_bt_big, buf);
    snprintf(buf, sizeof(buf), "%d points%s", s_track_log.count, s_track_on ? ", recording" : "");
    lv_label_set_text(s_bt_sub, buf);
}

static void on_bt_rec(lv_event_t *e)
{
    (void)e;
    if (!s_track_on) {
        buddy_track_clear(&s_track_log);
        s_track_back = false;
    }
    s_track_on = !s_track_on;
    bt_labels();
    bt_tick();
}

static void on_bt_go(lv_event_t *e)
{
    (void)e;
    if (!s_track_log.count) {
        bui_alert("No route yet", "Record a route first.", "OK", false, NULL, NULL);
        return;
    }
    s_track_back = !s_track_back;
    if (s_track_back) {
        s_track_on = false;
        buddy_track_back_start(&s_track_log);
    }
    bt_labels();
    bt_tick();
}

static void bt_build(lv_obj_t *page)
{
    const bui_theme_t *t = bui_theme();
    arrow_points(s_bt_pts, 0, 56, 233, 178);
    s_bt_arrow = make_arrow(page, bui_accent(), s_bt_pts);
    s_bt_big = bui_text(page, BUI_LARGE_TITLE, t->label, "");
    lv_obj_align(s_bt_big, LV_ALIGN_CENTER, 0, 34);
    s_bt_sub = bui_text(page, BUI_FOOTNOTE, t->secondary_label, "");
    lv_obj_align(s_bt_sub, LV_ALIGN_CENTER, 0, 72);
    s_bt_rec = bui_button(page, "", BUI_BUTTON_BORDERED, on_bt_rec, NULL);
    lv_obj_set_size(s_bt_rec, 280, 54);
    lv_obj_align(s_bt_rec, LV_ALIGN_CENTER, 0, 118);
    s_bt_go = bui_button(page, "", BUI_BUTTON_PROMINENT, on_bt_go, NULL);
    lv_obj_set_size(s_bt_go, 220, 54);
    lv_obj_align(s_bt_go, LV_ALIGN_CENTER, 0, 176);
    bt_labels();
    bt_tick();
}


/* ---------- Shortcuts ---------- */

static void open_settings(void) { muse_ui_open_settings(NULL); }
static void open_appearance(void) { muse_face_edit_open(); }

static const muse_app_t APPS[] = {
    { .name = "Recorder", .glyph = &bui_glyph_mic, .icon = LV_SYMBOL_AUDIO, .color = 0xff453a, .build = rec_build, .tick = rec_show },
    { .name = "Notes", .glyph = &bui_glyph_notes, .icon = LV_SYMBOL_EDIT, .color = 0xff9f0a, .build = notes_build, .tick = notes_tick },
    { .name = "Music", .glyph = &bui_glyph_music, .icon = LV_SYMBOL_PLAY, .color = 0xff375f, .build = mus_build, .tick = mus_tick, .close = mus_close },
    { .name = "Maps", .glyph = &bui_glyph_map, .icon = LV_SYMBOL_GPS, .color = 0x30d158, .build = muse_map_build, .tick = muse_map_tick, .close = muse_map_close },
    { .name = "Weather", .glyph = &bui_glyph_weather, .icon = LV_SYMBOL_IMAGE, .color = 0x0a84ff, .build = muse_weather_build, .tick = muse_weather_tick, .close = muse_weather_close },
    { .name = "Compass", .glyph = &bui_glyph_compass, .icon = LV_SYMBOL_UP, .color = 0x0a84ff, .build = cmp_build, .tick = cmp_tick },
    { .name = "Backtrack", .glyph = &bui_glyph_backtrack, .icon = LV_SYMBOL_LOOP, .color = 0x40c8e0, .build = bt_build, .tick = bt_tick },
    { .name = "Files", .glyph = &bui_glyph_folder, .icon = LV_SYMBOL_SD_CARD, .color = 0x636366, .build = files_build, .tick = files_tick },
    { .name = "Style", .glyph = &bui_glyph_palette, .icon = LV_SYMBOL_IMAGE, .color = 0xbf5af2, .open_only = open_appearance },
    { .name = "Settings", .glyph = &bui_glyph_gear, .icon = LV_SYMBOL_SETTINGS, .color = 0x636366, .open_only = open_settings },
    { .name = "Redline", .glyph = &bui_glyph_gauge, .icon = LV_SYMBOL_GPS, .color = 0xff2d55, .build = muse_redline_build, .close = muse_redline_close },
    { .name = "Spotify", .glyph = &bui_glyph_stream, .icon = LV_SYMBOL_AUDIO, .color = 0x1ed760, .build = muse_spotify_build, .tick = muse_spotify_app_tick, .close = muse_spotify_app_close },
    { .name = "Media", .glyph = &bui_glyph_photos, .icon = LV_SYMBOL_IMAGE, .color = 0xffd60a, .build = muse_gallery_build, .tick = muse_gallery_tick, .close = muse_gallery_close },
};

const muse_app_t *muse_apps(int *count)
{
    *count = (int)(sizeof(APPS) / sizeof(APPS[0]));
    return APPS;
}

/* An app has closed: what the apps share goes too, unless music is still
 * playing through its list (the next track comes from it). */
void muse_apps_release(void)
{
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state == MUSE_MEDIA_PLAYING || m.state == MUSE_MEDIA_PAUSED || !s_names) return;
    heap_caps_free(s_names);
    s_names = NULL;
    s_names_n = 0;
    s_track = -1;
}

void muse_apps_start(void)
{
    buddy_point_t *pts = heap_caps_malloc(TRACK_MAX * sizeof(buddy_point_t), MUSE_BIG_CAPS);
    if (pts) {
        buddy_track_init(&s_track_log, pts, TRACK_MAX);
    }
    lv_timer_create(track_timer, 1000, NULL);
}

void muse_apps_toggle_recorder(void)
{
    muse_media_status_t m;
    muse_media_status(&m);
    if (m.state == MUSE_MEDIA_RECORDING) {
        muse_media_stop();
    } else if (buddy_sd_state() == BUDDY_SD_READY) {
        char path[96];
        next_path(path, sizeof(path), REC_DIR, "rec", "wav");
        muse_media_record(path);
    }
}

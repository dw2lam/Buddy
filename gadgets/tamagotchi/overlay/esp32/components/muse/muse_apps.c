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

#include "muse_apps.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "buddy_sd.h"
#include "muse_theme.h"
#include "muse_ui.h"

/* ---------- Files: what's on the card ---------- */

#define FILES_MAX 40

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
        muse_app_row(s_files_list, sd.state == BUDDY_SD_BAD ? "Format it as FAT32" : "Insert a microSD card", NULL,
                     NULL, NULL);
        return;
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.1f GB free", (double)sd.free_bytes / (1024.0 * 1024.0 * 1024.0));
    lv_label_set_text(s_files_head, buf);
    DIR *d = opendir(buddy_sd_root());
    int n = 0;
    for (struct dirent *e = d ? readdir(d) : NULL; e && n < FILES_MAX; e = readdir(d)) {
        if (e->d_name[0] == '.') {
            continue;
        }
        muse_app_row(s_files_list, e->d_name, e->d_type == DT_DIR ? LV_SYMBOL_DIRECTORY : NULL, NULL, NULL);
        n++;
    }
    if (d) {
        closedir(d);
    }
    if (!n) {
        muse_app_row(s_files_list, "Nothing here yet", NULL, NULL, NULL);
    }
}

static void files_build(lv_obj_t *page)
{
    muse_app_title(page, "Files");
    s_files_head = muse_app_label(page, 14, COLOR_DIM, "");
    lv_obj_align(s_files_head, LV_ALIGN_TOP_MID, 0, 72);
    s_files_list = muse_app_list(page);
    files_fill();
}

static void files_tick(void)
{
    if (buddy_sd_state() != s_files_state) {
        files_fill();
    }
}

/* ---------- Shortcuts ---------- */

static void open_settings(void) { muse_ui_open_settings(NULL); }
static void open_appearance(void) { muse_ui_open_settings("appearance"); }
static void open_muse(void) { muse_ui_show_face(); }

static const muse_app_t APPS[] = {
    { .name = "Muse", .icon = LV_SYMBOL_HOME, .color = 0x5e5ce6, .open_only = open_muse },
    { .name = "Files", .icon = LV_SYMBOL_SD_CARD, .color = 0x0a84ff, .build = files_build, .tick = files_tick },
    { .name = "Style", .icon = LV_SYMBOL_IMAGE, .color = 0xff375f, .open_only = open_appearance },
    { .name = "Settings", .icon = LV_SYMBOL_SETTINGS, .color = 0x636366, .open_only = open_settings },
};

const muse_app_t *muse_apps(int *count)
{
    *count = (int)(sizeof(APPS) / sizeof(APPS[0]));
    return APPS;
}

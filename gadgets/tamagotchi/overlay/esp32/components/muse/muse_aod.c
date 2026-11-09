/*
 * Always-on styles (Settings > Display), over the dim face while it dozes:
 *
 *   Face     the face itself, dim, Muse dozing (nothing here)
 *   Clock    a big time and the date, Muse small below it
 *   Weather  the Weather app's sky, dimmed, with the time, now and the next
 *            hours
 *
 * Mostly black, as an OLED likes for hours on end, and redrawn once a minute
 * at most (the time, and the weather when it changes).
 */
#include "muse_aod.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "buddy_ui.h"
#include "buddy_weather.h"
#include "muse_clock.h"
#include "muse_weather.h"

static lv_obj_t *s_layer, *s_time, *s_date, *s_wx, *s_wx_icon, *s_wx_temp, *s_wx_cond, *s_hours, *s_hour[4][3];
static int s_style = -1;
static char s_shown[32];

static uint32_t dimmed(uint32_t c, int pct)
{
    return ((c >> 16 & 255) * pct / 100) << 16 | ((c >> 8 & 255) * pct / 100) << 8 | (c & 255) * pct / 100;
}

void muse_aod_build(lv_obj_t *face)
{
    s_layer = lv_obj_create(face);
    lv_obj_remove_style_all(s_layer);
    lv_obj_set_size(s_layer, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(s_layer, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_grad_dir(s_layer, LV_GRAD_DIR_VER, 0);

    s_date = bui_text(s_layer, BUI_HEADLINE, bui_accent(), "");
    lv_obj_set_style_text_letter_space(s_date, 1, 0);
    s_time = lv_label_create(s_layer);
    lv_obj_set_style_text_color(s_time, lv_color_white(), 0);

    /* Weather: now, then the next hours along the bottom. */
    s_wx = lv_obj_create(s_layer);
    lv_obj_remove_style_all(s_wx);
    lv_obj_set_size(s_wx, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_wx, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_wx, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_wx, 10, 0);
    lv_obj_align(s_wx, LV_ALIGN_CENTER, 0, 22);
    s_wx_icon = lv_image_create(s_wx);
    s_wx_temp = lv_label_create(s_wx);
    lv_obj_set_style_text_font(s_wx_temp, bui_numerals_font_m(), 0);
    lv_obj_set_style_text_color(s_wx_temp, lv_color_white(), 0);
    s_wx_cond = bui_text(s_layer, BUI_BODY, 0xc7c7cc, "");
    lv_obj_align(s_wx_cond, LV_ALIGN_CENTER, 0, 72);
    s_hours = lv_obj_create(s_layer);
    lv_obj_remove_style_all(s_hours);
    lv_obj_set_size(s_hours, 300, 86);
    lv_obj_align(s_hours, LV_ALIGN_BOTTOM_MID, 0, -42);
    for (int i = 0; i < 4; i++) {
        int x = (i - 2) * 75 + 37;
        s_hour[i][0] = bui_text(s_hours, BUI_FOOTNOTE, 0xaeaeb2, "");
        lv_obj_align(s_hour[i][0], LV_ALIGN_TOP_MID, x, 0);
        s_hour[i][1] = lv_image_create(s_hours);
        lv_image_set_scale(s_hour[i][1], 160);
        lv_obj_align(s_hour[i][1], LV_ALIGN_TOP_MID, x, 14);
        s_hour[i][2] = bui_text(s_hours, BUI_HEADLINE, 0xffffff, "");
        lv_obj_align(s_hour[i][2], LV_ALIGN_TOP_MID, x, 56);
    }
}

static void place(int style)
{
    bool wx = style == MUSE_AOD_WEATHER;
    lv_obj_set_style_text_font(s_time, wx ? bui_numerals_font_m() : bui_numerals_font(), 0);
    lv_obj_align(s_date, LV_ALIGN_TOP_MID, 0, wx ? 40 : 70);
    lv_obj_align(s_time, LV_ALIGN_TOP_MID, 0, wx ? 62 : 96);
    lv_obj_set_flag(s_wx, LV_OBJ_FLAG_HIDDEN, !wx);
    lv_obj_set_flag(s_wx_cond, LV_OBJ_FLAG_HIDDEN, !wx);
    lv_obj_set_flag(s_hours, LV_OBJ_FLAG_HIDDEN, !wx);
    /* Clock: black, Muse shows through below. Weather: its sky, dimmed. */
    uint32_t top = 0, bottom = 0;
    if (wx && muse_weather_sky(&top, &bottom)) {
        top = dimmed(top, 45);
        bottom = dimmed(bottom, 45);
    }
    lv_obj_set_style_bg_color(s_layer, lv_color_hex(top), 0);
    lv_obj_set_style_bg_grad_color(s_layer, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_opa(s_layer, wx ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

static void fill_weather(void)
{
    static buddy_weather_t w;
    char b[24];
    if (!buddy_weather_get(&w)) {
        lv_label_set_text(s_wx_temp, "--");
        lv_label_set_text(s_wx_cond, "");
        return;
    }
    const lv_image_dsc_t *ic = muse_weather_now(b, sizeof(b));
    lv_label_set_text(s_wx_temp, b);
    if (ic) lv_image_set_src(s_wx_icon, ic);
    lv_label_set_text(s_wx_cond, buddy_weather_code_name(w.code));
    for (int i = 0; i < 4; i++) {
        int k = 1 + i * 2;   /* every other hour: the next eight */
        bool have = k < w.n_hours;
        for (int j = 0; j < 3; j++) lv_obj_set_flag(s_hour[i][j], LV_OBJ_FLAG_HIDDEN, !have);
        if (!have) continue;
        const buddy_weather_hour_t *h = &w.hours[k];
        int hr = h->hour % 12 ? h->hour % 12 : 12;
        snprintf(b, sizeof(b), "%d%s", hr, h->hour < 12 ? "AM" : "PM");
        lv_label_set_text(s_hour[i][0], b);
        snprintf(b, sizeof(b), "%d\xC2\xB0", (int)lroundf(h->temp));
        lv_label_set_text(s_hour[i][2], b);
        lv_image_set_src(s_hour[i][1], muse_weather_icon(buddy_weather_code_icon(h->code, h->is_day), h->is_day));
    }
}

void muse_aod_show(int style)
{
    if (!s_layer) return;
    if (style == MUSE_AOD_FACE) {
        muse_aod_hide();
        return;
    }
    if (style != s_style) {
        s_style = style;
        s_shown[0] = '\0';
        place(style);
    }
    lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_layer);
    muse_aod_tick();
}

void muse_aod_hide(void)
{
    if (s_layer) lv_obj_add_flag(s_layer, LV_OBJ_FLAG_HIDDEN);
    s_style = -1;
}

void muse_aod_tick(void)
{
    if (!s_layer || s_style < 0) return;
    struct tm tm;
    char t[16], d[24];
    if (muse_clock_now(&tm)) {
        int h = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
        snprintf(t, sizeof(t), "%d:%02d", h, tm.tm_min);
        strftime(d, sizeof(d), "%a %e", &tm);
        for (char *c = d; *c; c++) *c = (char)toupper((unsigned char)*c);
    } else {
        snprintf(t, sizeof(t), "--:--");
        d[0] = '\0';
    }
    if (!strcmp(t, s_shown)) return;   /* once a minute */
    snprintf(s_shown, sizeof(s_shown), "%s", t);
    lv_label_set_text(s_time, t);
    lv_label_set_text(s_date, d);
    if (s_style == MUSE_AOD_WEATHER) {
        uint32_t top, bottom;
        if (muse_weather_sky(&top, &bottom)) {
            lv_obj_set_style_bg_color(s_layer, lv_color_hex(dimmed(top, 45)), 0);
            lv_obj_set_style_bg_grad_color(s_layer, lv_color_hex(dimmed(bottom, 45)), 0);
        }
        fill_weather();
    }
}

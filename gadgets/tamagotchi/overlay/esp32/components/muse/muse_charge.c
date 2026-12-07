/*
 * Charging, on the home screen: the rim glows soft green, as the Glow home's
 * glow does but in greens, round as far as the battery is (drawn by muse_ui
 * from muse_charge_home_rim). Under Muse, a bolt and the level, with how it's
 * going under them ("Charging  -  2.1 W", "Topping up", "Charged") in grey.
 * Asleep (always on) or with Care over the face, no glow and no words.
 * Unplugged, it all goes.
 *
 * The power is an estimate: the AXP2101 can't measure current, so it's the
 * battery voltage times the charge current it's set to, while it charges at
 * that current, and "topping up" once it tapers (buddy_power.h).
 */
#include "muse_charge.h"

#include <stdio.h>
#include <math.h>
#include <string.h>

#include "buddy_ui.h"
#include "src/misc/cache/instance/lv_image_cache.h"   /* lv_image_cache_drop, when the ring is redrawn */
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_face_edit.h"
#include "muse_charge_view.h"
#include "muse_settings.h"
#include "muse_battcal.h"
#define GREEN 0x30d158

#define GLOW_W 34              /* the glow's depth in from the rim */

static lv_obj_t *s_info, *s_bolt, *s_pct, *s_sub, *s_glow;
static int s_glow_pct = -1, s_glow_d;
static bool s_quiet;
static bool s_was, s_dim_shown;
static int s_sim = -1, s_shown_pct = -1, s_shown_mw = -100;
static uint8_t *s_glow_px;      /* an A8 mask, tinted green as it's drawn */
static lv_image_dsc_t s_glow_dsc;

/* The ring to pct, drawn once into the mask: brightest at the rim, fading
 * inwards, its ends tapered. A still image: where Muse's square overlaps it
 * (its corners reach the rim) a redraw is a plain copy, where a stack of
 * arcs, or the live glow, cost every frame. */
static void glow_to(int pct)
{
    if (pct == s_glow_pct || !s_glow_px) return;
    s_glow_pct = pct;
    int d = s_glow_d;
    float c = (d - 1) / 2.0f, R = d / 2.0f - 1;
    float span = 2 * (float)M_PI * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100;
    float taper = 0.07f;   /* radians at each end */
    memset(s_glow_px, 0, (size_t)d * d);
    for (int y = 0; y < d; y++) {
        float dy = y - c;
        for (int x = 0; x < d; x++) {
            float dx = x - c, r2 = dx * dx + dy * dy;
            if (r2 < (R - GLOW_W) * (R - GLOW_W) || r2 > (R + 1) * (R + 1)) continue;
            float in = R - sqrtf(r2);
            if (in < -1) continue;
            /* clockwise from 12 o'clock */
            float ang = atan2f(dx, -dy);
            if (ang < 0) ang += 2 * (float)M_PI;
            if (ang > span) continue;
            float a = in < 0 ? 1 + in : 1;   /* the rim's own edge, anti-aliased */
            a *= 0.92f * expf(-(in > 0 ? in : 0) / 8.5f);
            if (span < 2 * (float)M_PI - 0.01f) {
                float e = fminf(ang, span - ang) / taper;
                if (e < 1) a *= e * e * (3 - 2 * e);
            }
            s_glow_px[y * d + x] = (uint8_t)(a * 255);
        }
    }
    lv_image_cache_drop(&s_glow_dsc);
    lv_obj_invalidate(s_glow);
}

void muse_charge_build(lv_obj_t *face)
{
    /* The ring: a soft green glow hugging the rim, as the Glow home's light. */
    lv_obj_update_layout(face);
    int d = lv_obj_get_width(face) < lv_obj_get_height(face) ? lv_obj_get_width(face) : lv_obj_get_height(face);
    s_glow_d = d;
    s_glow_px = heap_caps_calloc(1, (size_t)d * d, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_glow_dsc = (lv_image_dsc_t){
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = d, .h = d, .stride = d },
        .data_size = (uint32_t)d * d,
        .data = s_glow_px,
    };
    s_glow = lv_image_create(face);
    if (s_glow_px) lv_image_set_src(s_glow, &s_glow_dsc);
    lv_obj_center(s_glow);
    lv_obj_add_flag(s_glow, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_glow, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_image_recolor(s_glow, lv_color_hex(GREEN), 0);
    lv_obj_set_style_image_recolor_opa(s_glow, LV_OPA_COVER, 0);

    /* Under Muse: the bolt and the level, then how it's going. */
    s_info = lv_obj_create(face);
    lv_obj_remove_style_all(s_info);
    lv_obj_remove_flag(s_info, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_info, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_info, 220, 50);
    lv_obj_align(s_info, LV_ALIGN_BOTTOM_MID, 0, -38);
    lv_obj_set_flex_flow(s_info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_info, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_info, 0, 0);
    lv_obj_t *row = lv_obj_create(s_info);
    lv_obj_remove_style_all(row);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 5, 0);
    s_bolt = lv_label_create(row);
    lv_obj_set_style_text_font(s_bolt, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_bolt, lv_color_hex(GREEN), 0);
    lv_label_set_text(s_bolt, LV_SYMBOL_CHARGE);
    s_pct = bui_text(row, BUI_HEADLINE, 0xffffff, "");
    s_sub = bui_text(s_info, BUI_CAPTION, bui_theme()->secondary_label, "");
}

void muse_charge_simulate(int pct) { s_sim = pct; }

lv_obj_t *muse_charge_info(void) { return s_info; }

const lv_image_dsc_t *muse_charge_ring(void) { return s_glow_px ? &s_glow_dsc : NULL; }

/* An app open, the face and its ring are out of sight: the mask's 212 KB go
 * back (Maps and a route want them), and it's drawn again on the way back. */
void muse_charge_release(bool release)
{
    if (!s_glow) return;
    if (release && s_glow_px) {
        lv_image_set_src(s_glow, NULL);
        lv_image_cache_drop(&s_glow_dsc);
        heap_caps_free(s_glow_px);
        s_glow_px = NULL;
        s_glow_dsc.data = NULL;
        s_glow_pct = -1;
    } else if (!release && !s_glow_px && s_glow_d) {
        s_glow_px = heap_caps_calloc(1, (size_t)s_glow_d * s_glow_d, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_glow_dsc.data = s_glow_px;
        s_glow_pct = s_shown_pct = -1;   /* drawn again at the next tick */
        if (s_glow_px) lv_image_set_src(s_glow, &s_glow_dsc);
    }
}

/* The live glow on the rim for the charge: never now (see muse_charge_build). */
int muse_charge_home_rim(int *pct)
{
    (void)pct;
    return 0;   /* the ring is muse_charge's own now (still arcs), not the live glow */
}

bool muse_charge_showing(void) { return s_was; }

/* The full-screen charging view is off: on the charger the home dims and
 * sleeps as it does off it. Up over always-on, the view kept the screen
 * awake and fought the dim face. Only one left up (a bench) is taken down. */
static void charge_view(muse_power_t p, bool charging, int pct)
{
    (void)p;
    (void)charging;
    (void)pct;
    if (muse_charge_view_showing()) muse_charge_view_hide();
}

void muse_charge_quiet(bool quiet)
{
    if (quiet == s_quiet || !s_info) return;
    s_quiet = quiet;
    bool show = !quiet && s_was && !muse_face_edit_active();
    lv_obj_set_flag(s_info, LV_OBJ_FLAG_HIDDEN, !show || muse_ui_dim());
    lv_obj_set_flag(s_glow, LV_OBJ_FLAG_HIDDEN, !show || muse_ui_dim());
}

static void tick(void);

void muse_charge_tick(void)
{
    if (!s_info) return;
    tick();
    if (s_quiet && !lv_obj_has_flag(s_info, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(s_info, LV_OBJ_FLAG_HIDDEN);
    if (s_quiet && !lv_obj_has_flag(s_glow, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(s_glow, LV_OBJ_FLAG_HIDDEN);
}

static void tick(void)
{
    /* The face editor previews the rim (the glow): the charge's words
     * step aside while it's open, and come back after. */
    static bool hid;
    bool edit = muse_face_edit_active();
    if (edit != hid) {
        hid = edit;
        bool show = !edit && s_was && !s_quiet;
        lv_obj_set_flag(s_info, LV_OBJ_FLAG_HIDDEN, !show || muse_ui_dim());
        lv_obj_set_flag(s_glow, LV_OBJ_FLAG_HIDDEN, !show || muse_ui_dim());
    }
    if (edit) return;
    static int64_t next;
    int64_t now = esp_timer_get_time();
    if (now < next) return;
    next = now + 500000;
    muse_power_t p = muse_state_power();
    /* On USB with the battery seen: charging, or full and topped off (shown too). */
    bool charging = s_sim >= 0 || (p.usb && p.battery_pct >= 0);
    int pct = s_sim >= 0 ? s_sim : p.battery_pct;
    int mw = s_sim >= 0 ? (s_sim < 90 ? 2100 : -2) : p.charge_mw;   /* the bench's: as a phone charger */
    bool dim = muse_ui_dim();
    if (charging && !s_was) {
        lv_obj_set_flag(s_info, LV_OBJ_FLAG_HIDDEN, s_quiet || dim);
        lv_obj_set_flag(s_glow, LV_OBJ_FLAG_HIDDEN, s_quiet || dim);
        lv_obj_move_foreground(s_info);
        lv_obj_move_foreground(s_glow);
        s_shown_pct = pct;
        s_shown_mw = -100;
        s_dim_shown = dim;
        glow_to(pct);
    } else if (!charging && s_was) {
        lv_obj_add_flag(s_info, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_glow, LV_OBJ_FLAG_HIDDEN);
    } else if (charging) {
        if (pct != s_shown_pct) {
            s_shown_pct = pct;
            s_shown_mw = -100;
            glow_to(pct);
        }
        if (dim != s_dim_shown) {
            s_dim_shown = dim;
            lv_obj_set_flag(s_info, LV_OBJ_FLAG_HIDDEN, dim || s_quiet);
            lv_obj_set_flag(s_glow, LV_OBJ_FLAG_HIDDEN, dim || s_quiet);
        }
    }
    s_was = charging;
    charge_view(p, charging, pct);
    if (charging && mw != s_shown_mw) {
        s_shown_mw = mw;
        char b[48];
        snprintf(b, sizeof(b), "%d%%", pct);
        lv_label_set_text(s_pct, b);
        bool full = s_sim < 0 && !p.charging;
        if (full) snprintf(b, sizeof(b), "Charged");
        else if (mw > 0) snprintf(b, sizeof(b), "Charging  -  %d.%d W", mw / 1000, mw % 1000 / 100);
        else if (mw == -2) snprintf(b, sizeof(b), "Topping up");
        else snprintf(b, sizeof(b), "Charging");
        lv_label_set_text(s_sub, b);
        lv_obj_set_flag(s_bolt, LV_OBJ_FLAG_HIDDEN, full);
    }
}

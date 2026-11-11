/*
 * Retro homes: Field, a wrist computer's green tube, Pocket, a 90s pocket
 * pet's LCD, and Blocks, a world built of cubes. Muse itself is restyled by muse_pixel_buddy.c (the look this
 * returns); here is what's drawn round it.
 */
#include "muse_retro.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "buddy_ui.h"
#include "esp_heap_caps.h"
#include "muse_clock.h"
#include "muse_drawer.h"
#include "muse_pet.h"
#include "muse_pixel_buddy.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "src/misc/cache/instance/lv_image_cache.h"   /* lv_image_cache_drop, for the ground */

#define PH_GREEN 0x1bff80
#define PH_DIM 0x0f9a4c
#define PH_DARK 0x06331a
#define LCD_FAINT 0xa7b28d   /* an unlit segment: just darker than the paper */
#define LCD_GHOST 0xa2ad87   /* a lit one's shadow */

static int s_w, s_h;
static lv_obj_t *s_ph, *s_lcd, *s_blk;
static int s_look_shown = -1;
static float s_next;

static lv_obj_t *layer(lv_obj_t *face)
{
    lv_obj_t *o = lv_obj_create(face);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, s_w, s_h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    return o;
}

static lv_obj_t *ftext(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *s)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, s);
    return l;
}

/* The Field's words: a plain sans, spaced like a terminal's. */
static lv_obj_t *text(lv_obj_t *parent, uint32_t color, const char *s)
{
    lv_obj_t *l = ftext(parent, &lv_font_montserrat_16, color, s);
    lv_obj_set_style_text_letter_space(l, 1, 0);
    return l;
}

static lv_obj_t *rect(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_size(r, w, h);
    lv_obj_set_style_bg_color(r, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    return r;
}

static void set_text(lv_obj_t *l, const char *s)
{
    if (strcmp(lv_label_get_text(l), s)) lv_label_set_text(l, s);
}

/* ---------------- Field ---------------- */

enum { TAB_STAT, TAB_CARE, TAB_DATA, TAB_MAP, TAB_RADIO, TAB_COUNT };
static const char *const TABS[TAB_COUNT] = { "STAT", "CARE", "DATA", "MAP", "RADIO" };
static lv_obj_t *s_hp, *s_clock, *s_pwr, *s_status;
static lv_obj_t *s_hp_seg[10];

#define PH_TAB_Y 66
#define PH_RULE_Y 88
#define PH_BAR_Y 364
#define PH_BAR_H 26

static void on_tab(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case TAB_CARE: muse_ui_show_care(); break;
    case TAB_DATA: muse_drawer_open_named("Weather"); break;
    case TAB_MAP: muse_drawer_open_named("Maps"); break;
    case TAB_RADIO: muse_drawer_open_named("Music"); break;
    default: break;
    }
}

static void build_field(lv_obj_t *face)
{
    s_ph = layer(face);
    int cx = s_w / 2;
    /* The tabs, the first (this page) boxed, the rule broken under it. */
    const int GAP = 10;
    lv_obj_t *tab[TAB_COUNT];
    int w[TAB_COUNT], total = -GAP;
    for (int i = 0; i < TAB_COUNT; i++) {
        tab[i] = text(s_ph, i == TAB_STAT ? PH_GREEN : PH_DIM, TABS[i]);
        lv_obj_update_layout(tab[i]);
        w[i] = lv_obj_get_width(tab[i]);
        total += w[i] + GAP;
    }
    int x = cx - total / 2, box_l = 0, box_r = 0;
    for (int i = 0; i < TAB_COUNT; i++) {
        lv_obj_set_pos(tab[i], x, PH_TAB_Y);
        if (i != TAB_STAT) {
            lv_obj_add_flag(tab[i], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_ext_click_area(tab[i], 8);
            lv_obj_add_event_cb(tab[i], on_tab, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        } else {
            box_l = x - 6;
            box_r = x + w[i] + 4;
        }
        x += w[i] + GAP;
    }
    int rl = cx - 150, rr = cx + 150;
    rect(s_ph, box_l, PH_TAB_Y - 6, 2, PH_RULE_Y - PH_TAB_Y + 8, PH_GREEN);    /* the box's sides */
    rect(s_ph, box_r, PH_TAB_Y - 6, 2, PH_RULE_Y - PH_TAB_Y + 8, PH_GREEN);
    rect(s_ph, box_l, PH_TAB_Y - 6, box_r - box_l + 2, 2, PH_GREEN);           /* and top */
    rect(s_ph, rl, PH_RULE_Y, box_l - rl, 2, PH_GREEN);                        /* the rule */
    rect(s_ph, box_r, PH_RULE_Y, rr - box_r + 2, 2, PH_GREEN);
    rect(s_ph, rl, PH_RULE_Y, 2, 10, PH_GREEN);                                /* its ends turn down */
    rect(s_ph, rr, PH_RULE_Y, 2, 10, PH_GREEN);

    /* How it is, in a word, over the bar. */
    s_status = ftext(s_ph, &lv_font_montserrat_14, PH_DIM, "");
    lv_obj_set_style_text_letter_space(s_status, 2, 0);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, PH_BAR_Y - 26);

    /* The bar: health as segments, the time, the battery. */
    const int W1 = 120, W2 = 80, W3 = 104, G = 5;
    int x0 = cx - (W1 + W2 + W3 + 2 * G) / 2;
    lv_obj_t *b1 = rect(s_ph, x0, PH_BAR_Y, W1, PH_BAR_H, PH_DARK);
    lv_obj_t *b2 = rect(s_ph, x0 + W1 + G, PH_BAR_Y, W2, PH_BAR_H, PH_DARK);
    lv_obj_t *b3 = rect(s_ph, x0 + W1 + W2 + 2 * G, PH_BAR_Y, W3, PH_BAR_H, PH_DARK);
    s_hp = text(b1, PH_GREEN, "HP");
    lv_obj_align(s_hp, LV_ALIGN_LEFT_MID, 6, 0);
    for (int i = 0; i < 10; i++) {
        s_hp_seg[i] = rect(b1, 32 + i * 8, 8, 6, PH_BAR_H - 16, PH_GREEN);
    }
    s_clock = text(b2, PH_GREEN, "");
    lv_obj_center(s_clock);
    s_pwr = text(b3, PH_GREEN, "");
    lv_obj_center(s_pwr);
}

static const char *mood_word(const muse_pet_needs_t *n)
{
    return n->sick ? "SICK" : n->asleep ? "ASLEEP" : n->poop ? "NEEDS CLEANING" : n->food < 25 ? "HUNGRY"
         : n->water < 25 ? "THIRSTY" : n->fun < 25 ? "BORED" : n->energy < 20 ? "TIRED"
         : n->love > 70 && n->fun > 60 ? "HAPPY" : "OK";
}

static void tick_field(void)
{
    muse_pet_needs_t n;
    muse_pet_needs(&n);
    float hp = (n.food + n.water + n.fun + n.energy + n.clean + n.love) / 6.0f;
    if (n.sick) hp *= 0.6f;
    int segs = (int)((hp + 5) / 10);
    for (int i = 0; i < 10; i++) {
        lv_obj_set_style_bg_color(s_hp_seg[i], lv_color_hex(i < segs ? PH_GREEN : 0x0c4a27), 0);
    }
    char b[32];
    snprintf(b, sizeof(b), "STATUS: %s", mood_word(&n));
    set_text(s_status, b);
    struct tm tm;
    if (muse_clock_now(&tm)) {
        snprintf(b, sizeof(b), "%02d:%02d", tm.tm_hour, tm.tm_min);
    } else {
        snprintf(b, sizeof(b), "--:--");
    }
    set_text(s_clock, b);
    muse_power_t p = muse_state_power();
    if (p.battery_pct >= 0) {
        snprintf(b, sizeof(b), "%s %d%%", p.charging ? "CHG" : "PWR", p.battery_pct);
    } else {
        snprintf(b, sizeof(b), "PWR EXT");
    }
    set_text(s_pwr, b);
}

/* ---------------- Pocket ---------------- */

enum { IC_FEED, IC_LIGHTS, IC_PLAY, IC_MEDICINE, IC_CLEAN, IC_METER, IC_WATER, IC_CALL, IC_COUNT };
static lv_obj_t *s_icon[IC_COUNT], *s_icon_sh[IC_COUNT], *s_lcd_time;
static float s_flash_until[IC_COUNT];
static float s_now;

#define LCD_ROW1_Y 92
#define LCD_ROW2_Y 390
#define LCD_ICON 36

static const lv_image_dsc_t *icon_glyph(int i)
{
    switch (i) {
    case IC_FEED: return &bui_glyph_food;
    case IC_LIGHTS: return &bui_glyph_moon;
    case IC_PLAY: return &bui_glyph_ball;
    case IC_MEDICINE: return &bui_glyph_pill;
    case IC_CLEAN: return &bui_glyph_bubbles;
    case IC_METER: return &bui_glyph_heart;
    case IC_WATER: return &bui_glyph_drop;
    default: return NULL;
    }
}

static void on_icon(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    s_flash_until[i] = s_now + 0.8f;
    s_next = 0;
    switch (i) {
    case IC_FEED: muse_pet_feed(); break;
    case IC_LIGHTS: muse_pet_lights(); break;
    case IC_PLAY: muse_pet_play(); break;
    case IC_MEDICINE: muse_pet_medicine(); break;
    case IC_CLEAN: muse_pet_clean(); break;
    case IC_WATER: muse_pet_water(); break;
    case IC_METER:
    case IC_CALL: muse_ui_show_care(); break;
    default: break;
    }
}

static lv_obj_t *lcd_icon(lv_obj_t *parent, int i, uint32_t color)
{
    const lv_image_dsc_t *g = icon_glyph(i);
    lv_obj_t *o;
    if (g) {
        o = lv_image_create(parent);
        lv_image_set_src(o, g);
        lv_image_set_scale(o, 256 * LCD_ICON / 48);
        lv_obj_set_style_image_recolor_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_image_recolor(o, lv_color_hex(color), 0);
    } else {
        /* The attention mark: a bell. */
        o = lv_label_create(parent);
        lv_obj_set_style_text_font(o, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
        lv_label_set_text(o, LV_SYMBOL_BELL);
    }
    return o;
}

static void place(lv_obj_t *o, int x, int y)
{
    lv_obj_align(o, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_update_layout(o);
    lv_obj_set_pos(o, x - lv_obj_get_width(o) / 2, y - lv_obj_get_height(o) / 2);
}

static void build_pocket(lv_obj_t *face)
{
    s_lcd = layer(face);
    int cx = s_w / 2;
    static const int XS[4] = { -124, -50, 50, 124 }, TOP_XS[4] = { -136, -72, 72, 136 };
    for (int i = 0; i < IC_COUNT; i++) {
        int row = i / 4, col = i % 4;
        int x = cx + XS[col], y = row ? LCD_ROW2_Y : LCD_ROW1_Y;
        if (!row) x = cx + TOP_XS[col];   /* the time between the top four */
        s_icon_sh[i] = lcd_icon(s_lcd, i, LCD_GHOST);
        place(s_icon_sh[i], x + 3, y + 3);
        s_icon[i] = lcd_icon(s_lcd, i, LCD_FAINT);
        place(s_icon[i], x, y);
        lv_obj_add_flag(s_icon[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(s_icon[i], 14);
        lv_obj_add_event_cb(s_icon[i], on_icon, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    s_lcd_time = ftext(s_lcd, &lv_font_unscii_16, MUSE_LCD_INK, "");
    lv_obj_align(s_lcd_time, LV_ALIGN_TOP_MID, 0, LCD_ROW1_Y - 8);
}

static void lcd_lit(int i, bool lit)
{
    uint32_t c = lit ? MUSE_LCD_INK : LCD_FAINT;
    if (icon_glyph(i)) {
        lv_obj_set_style_image_recolor(s_icon[i], lv_color_hex(c), 0);
    } else {
        lv_obj_set_style_text_color(s_icon[i], lv_color_hex(c), 0);
    }
    lv_obj_set_flag(s_icon_sh[i], LV_OBJ_FLAG_HIDDEN, !lit);
}

static void tick_pocket(void)
{
    muse_pet_needs_t n;
    muse_pet_needs(&n);
    bool want[IC_COUNT] = {
        [IC_FEED] = n.food < 35, [IC_WATER] = n.water < 35, [IC_PLAY] = n.fun < 35,
        [IC_MEDICINE] = n.sick, [IC_CLEAN] = n.poop > 0, [IC_LIGHTS] = n.asleep && !n.lights_off,
    };
    bool call = n.sick || n.poop || n.food < 25 || n.water < 25 || n.fun < 25 || n.energy < 20;
    /* The attention mark blinks, as the toys' did. */
    want[IC_CALL] = call && ((int)(s_now * 2) & 1);
    lv_image_set_src(s_icon[IC_LIGHTS], n.lights_off ? &bui_glyph_sun : &bui_glyph_moon);
    lv_image_set_src(s_icon_sh[IC_LIGHTS], n.lights_off ? &bui_glyph_sun : &bui_glyph_moon);
    for (int i = 0; i < IC_COUNT; i++) lcd_lit(i, want[i] || s_now < s_flash_until[i]);
    struct tm tm;
    char b[16];
    if (muse_clock_now(&tm)) {
        int h = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
        snprintf(b, sizeof(b), "%d:%02d", h, tm.tm_min);
    } else {
        b[0] = 0;
    }
    set_text(s_lcd_time, b);
}

/* ---------------- Blocks ---------------- */

#define BLK_SKY_DAY 0x6b9cf2
#define BLK_SKY_NIGHT 0x0e1530
#define BLK_TILE 24            /* a block of the ground */
#define BLK_TEXEL 3            /* its grain */
#define BLK_GROUND_Y 344       /* where Muse stands */
#define BLK_SLOT 40
#define BLK_BAR_Y 386
#define BLK_HUD_Y 352

static lv_image_dsc_t s_ground;
static lv_obj_t *s_ground_img, *s_sun, *s_moon, *s_cloud[2], *s_star[8];
static lv_obj_t *s_heart[5], *s_food[5], *s_xp, *s_slot[6], *s_btime, *s_btime_sh;
static int s_sel = -1;
static bool s_night = false, s_ground_night = true;

static const struct { const lv_image_dsc_t *g; uint32_t color; } SLOTS[6] = {
    { &bui_glyph_food, 0xff9f0a }, { &bui_glyph_drop, 0x3d8bff }, { &bui_glyph_ball, 0x30d158 },
    { &bui_glyph_bubbles, 0x64d2ff }, { &bui_glyph_pill, 0xff453a }, { &bui_glyph_moon, 0xbf5af2 },
};

static uint32_t hash2(int x, int y)
{
    uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    return h ^ (h >> 15);
}

static uint16_t to565(uint32_t rgb, int k)   /* k/256 */
{
    int r = (int)(rgb >> 16 & 255) * k >> 8, g = (int)(rgb >> 8 & 255) * k >> 8, b = (int)(rgb & 255) * k >> 8;
    return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

/* Columns' tops, a block apart: a meadow, with a hillock either side of
 * where Muse stands. */
static int column_top(int col)
{
    static const int8_t UP[20] = { 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 1 };
    return BLK_GROUND_Y - UP[col < 0 ? 0 : col > 19 ? 19 : col] * BLK_TILE;
}

/* Ground at screen (ox, oy) on, in an image of its own: grass on top of each
 * column, dirt under it, then stone, grained a texel at a time. */
static void paint(lv_image_dsc_t *d, int ox, int oy, bool night)
{
    static const uint32_t GRASS[3] = { 0x5c9e32, 0x4f8a2b, 0x6bb33c };
    static const uint32_t DIRT[3] = { 0x8a5f3c, 0x74502f, 0x9b6d46 };
    static const uint32_t STONE[3] = { 0x7d7d7d, 0x6a6a6a, 0x8e8e8e };
    uint16_t *px = (uint16_t *)d->data;
    int w = (int)d->header.w, h = (int)d->header.h, k = night ? 120 : 256;
    for (int y = 0; y < h; y++) {
        int sy = oy + y;
        for (int x = 0; x < w; x++) {
            int sx = ox + x, top = column_top(sx / BLK_TILE), dd = sy - top;
            if (dd < 0) dd = 0;
            int tx = sx / BLK_TEXEL, ty = sy / BLK_TEXEL, depth = dd / BLK_TILE, in = dd % BLK_TILE;
            /* The grass hangs a texel or two into its block's dirt. */
            int fringe = 2 + (int)(hash2(tx, 999) % 3);
            const uint32_t *pal = depth == 0 && in < fringe * BLK_TEXEL ? GRASS : depth < 3 ? DIRT : STONE;
            px[y * w + x] = to565(pal[hash2(tx, ty) % 3], k);
        }
    }
    lv_image_cache_drop(d);
}

/* The ground and its hillocks, drawn once, again at nightfall and at dawn. */
static lv_image_dsc_t s_hill[20];
static lv_obj_t *s_hill_img[20];
static int s_hill_x[20], s_hills;

static void paint_ground(bool night)
{
    if (s_ground.data) paint(&s_ground, 0, BLK_GROUND_Y, night);
    for (int i = 0; i < s_hills; i++) paint(&s_hill[i], s_hill_x[i], (int)(BLK_GROUND_Y - s_hill[i].header.h), night);
    if (s_ground_img) lv_obj_invalidate(s_ground_img);
    for (int i = 0; i < s_hills; i++) if (s_hill_img[i]) lv_obj_invalidate(s_hill_img[i]);
    s_ground_night = night;
}

static bool image_buf(lv_image_dsc_t *d, int w, int h)
{
    if (d->data) {
        /* A rebuilt face (a theme change): the last one's, freed. */
        lv_image_cache_drop(d);
        heap_caps_free((void *)d->data);
        d->data = NULL;
    }
    uint16_t *px = heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM);
    if (!px) return false;
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = (uint32_t)w;
    d->header.h = (uint32_t)h;
    d->header.stride = (uint32_t)w * 2;
    d->data = (const uint8_t *)px;
    d->data_size = (uint32_t)w * h * 2;
    return true;
}

static lv_obj_t *block(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, lv_opa_t opa)
{
    lv_obj_t *r = rect(parent, x, y, w, h, color);
    lv_obj_set_style_bg_opa(r, opa, 0);
    return r;
}

static lv_obj_t *cloud(lv_obj_t *parent, int y)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(c, 96, 24);
    lv_obj_set_y(c, y);
    block(c, 0, 8, 96, 16, 0xffffff, LV_OPA_90);
    block(c, 16, 0, 48, 8, 0xffffff, LV_OPA_90);
    return c;
}

static void on_slot(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    s_sel = i;
    s_next = 0;
    switch (i) {
    case 0: muse_pet_feed(); break;
    case 1: muse_pet_water(); break;
    case 2: muse_pet_play(); break;
    case 3: muse_pet_clean(); break;
    case 4: muse_pet_medicine(); break;
    case 5: muse_pet_lights(); break;
    default: break;
    }
}

static lv_obj_t *glyph(lv_obj_t *parent, const lv_image_dsc_t *g, uint32_t color, int px)
{
    lv_obj_t *o = lv_image_create(parent);
    lv_image_set_src(o, g);
    lv_image_set_scale(o, (uint32_t)(256 * px / 48));
    lv_obj_set_style_image_recolor_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(o, lv_color_hex(color), 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static void build_blocks(lv_obj_t *face)
{
    s_blk = layer(face);
    int cx = s_w / 2;
    /* The ground from where Muse stands down, and the hillocks above it,
     * each an image of its own: nothing of the sky's over Muse. */
    image_buf(&s_ground, s_w, s_h - BLK_GROUND_Y);
    s_hills = 0;
    for (int col = 0; col * BLK_TILE < s_w; col++) {
        int top = column_top(col);
        if (top >= BLK_GROUND_Y) continue;
        int w = BLK_TILE;
        if (col * BLK_TILE + w > s_w) w = s_w - col * BLK_TILE;
        if (!image_buf(&s_hill[s_hills], w, BLK_GROUND_Y - top)) break;
        s_hill_x[s_hills] = col * BLK_TILE;
        s_hills++;
    }
    paint_ground(false);
    if (s_ground.data) {
        s_ground_img = lv_image_create(s_blk);
        lv_image_set_src(s_ground_img, &s_ground);
        lv_obj_set_pos(s_ground_img, 0, BLK_GROUND_Y);
    }
    for (int i = 0; i < s_hills; i++) {
        s_hill_img[i] = lv_image_create(s_blk);
        lv_image_set_src(s_hill_img[i], &s_hill[i]);
        lv_obj_set_pos(s_hill_img[i], s_hill_x[i], (int)(BLK_GROUND_Y - s_hill[i].header.h));
    }
    /* The sky's: a square sun, a square moon, stars, two clouds. */
    s_sun = block(s_blk, cx + 64, 78, 36, 36, 0xffe95a, LV_OPA_COVER);
    block(s_sun, 7, 7, 22, 22, 0xfff7b0, LV_OPA_COVER);
    s_moon = block(s_blk, cx + 64, 78, 30, 30, 0xe8e8f0, LV_OPA_COVER);
    block(s_moon, 5, 6, 8, 8, 0xb8b8c8, LV_OPA_COVER);
    block(s_moon, 17, 16, 6, 6, 0xb8b8c8, LV_OPA_COVER);
    static const int16_t STARS[8][2] = { { -140, 120 }, { -96, 92 }, { -40, 104 }, { 120, 140 },
                                         { 150, 190 }, { -160, 200 }, { 20, 84 }, { 168, 250 } };
    for (int i = 0; i < 8; i++) s_star[i] = block(s_blk, cx + STARS[i][0], STARS[i][1], 3, 3, 0xffffff, i & 1 ? LV_OPA_70 : LV_OPA_COVER);
    s_cloud[0] = cloud(s_blk, 92);
    s_cloud[1] = cloud(s_blk, 118);
    /* The time, white with a hard shadow. */
    s_btime_sh = ftext(s_blk, &lv_font_unscii_16, 0x2a2a2a, "");
    s_btime = ftext(s_blk, &lv_font_unscii_16, 0xffffff, "");
    /* Health and food, then the bond as an experience bar, then the hotbar. */
    for (int i = 0; i < 5; i++) {
        s_heart[i] = glyph(s_blk, &bui_glyph_heart, 0xe8262a, 30);
        place(s_heart[i], cx - 110 + i * 22, BLK_HUD_Y);
        s_food[i] = glyph(s_blk, &bui_glyph_food, 0xd9822b, 30);
        place(s_food[i], cx + 110 - i * 22, BLK_HUD_Y);
    }
    block(s_blk, cx - 120, BLK_BAR_Y - 9, 240, 5, 0x1a1a1a, LV_OPA_COVER);
    s_xp = block(s_blk, cx - 120, BLK_BAR_Y - 9, 0, 5, 0x80ff20, LV_OPA_COVER);
    for (int i = 0; i < 6; i++) {
        lv_obj_t *sl = lv_obj_create(s_blk);
        lv_obj_remove_style_all(sl);
        lv_obj_remove_flag(sl, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(sl, cx - 3 * BLK_SLOT + i * BLK_SLOT, BLK_BAR_Y);
        lv_obj_set_size(sl, BLK_SLOT, BLK_SLOT);
        lv_obj_set_style_bg_color(sl, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(sl, LV_OPA_50, 0);
        lv_obj_set_style_border_color(sl, lv_color_hex(0x8a8a8a), 0);
        lv_obj_set_style_border_width(sl, 2, 0);
        lv_obj_set_style_border_opa(sl, LV_OPA_COVER, 0);
        lv_obj_add_flag(sl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(sl, on_slot, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_center(glyph(sl, SLOTS[i].g, SLOTS[i].color, 26));
        s_slot[i] = sl;
    }
}

static void tick_blocks_motion(float now)
{
    /* Clouds drift right, a pixel at a time, round and round. */
    for (int i = 0; i < 2; i++) {
        int span = s_w + 140;
        int x = (int)fmodf(now * (4.0f + 2 * i) + i * 230, (float)span) - 110;
        if (lv_obj_get_x(s_cloud[i]) != x) lv_obj_set_x(s_cloud[i], x);
    }
}

static void tick_blocks(void)
{
    struct tm tm;
    bool have = muse_clock_now(&tm);
    s_night = have && (tm.tm_hour < 7 || tm.tm_hour >= 19);
    if (s_night != s_ground_night) paint_ground(s_night);
    lv_obj_set_flag(s_sun, LV_OBJ_FLAG_HIDDEN, s_night);
    lv_obj_set_flag(s_moon, LV_OBJ_FLAG_HIDDEN, !s_night);
    for (int i = 0; i < 8; i++) lv_obj_set_flag(s_star[i], LV_OBJ_FLAG_HIDDEN, !s_night);
    for (int i = 0; i < 2; i++) lv_obj_set_flag(s_cloud[i], LV_OBJ_FLAG_HIDDEN, s_night);
    char b[16];
    if (have) {
        int h = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
        snprintf(b, sizeof(b), "%d:%02d", h, tm.tm_min);
    } else {
        b[0] = 0;
    }
    set_text(s_btime, b);
    set_text(s_btime_sh, b);
    lv_obj_align(s_btime, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_align(s_btime_sh, LV_ALIGN_TOP_MID, 2, 48);
    muse_pet_needs_t n;
    muse_pet_needs(&n);
    float hp = (n.food + n.water + n.fun + n.energy + n.clean + n.love) / 6.0f;
    if (n.sick) hp *= 0.6f;
    int hearts = (int)(hp / 20 + 0.5f), food = (int)(n.food / 20 + 0.5f);
    for (int i = 0; i < 5; i++) {
        lv_obj_set_style_image_recolor(s_heart[i], lv_color_hex(i < hearts ? 0xe8262a : 0x3a1414), 0);
        lv_obj_set_style_image_recolor(s_food[i], lv_color_hex(i < food ? 0xd9822b : 0x3a2810), 0);
    }
    lv_obj_set_width(s_xp, (int)(240 * n.love / 100));
    for (int i = 0; i < 6; i++) {
        bool sel = i == s_sel;
        lv_obj_set_style_border_color(s_slot[i], lv_color_hex(sel ? 0xffffff : 0x8a8a8a), 0);
        lv_obj_set_style_border_width(s_slot[i], sel ? 3 : 2, 0);
    }
}

/* ---------------- All ---------------- */

void muse_retro_build(lv_obj_t *face)
{
    lv_obj_update_layout(face);
    s_w = lv_obj_get_width(face);
    s_h = lv_obj_get_height(face);
    build_field(face);
    build_pocket(face);
    build_blocks(face);
    s_look_shown = -1;
    muse_pixel_set_look(MUSE_LOOK_NONE);   /* a new face: the next tick applies the look afresh */
}

int muse_retro_tick(int home, bool dim, bool editing, float now)
{
    if (!s_ph) return MUSE_LOOK_NONE;
    s_now = now;
    int look = dim ? MUSE_LOOK_NONE : home == BUI_HOME_FIELD ? MUSE_LOOK_PHOSPHOR
             : home == BUI_HOME_POCKET ? MUSE_LOOK_LCD : home == BUI_HOME_BLOCKS ? MUSE_LOOK_BLOCKS : MUSE_LOOK_NONE;
    int show = editing ? MUSE_LOOK_NONE : look;
    if (show != s_look_shown) {
        lv_obj_set_flag(s_ph, LV_OBJ_FLAG_HIDDEN, show != MUSE_LOOK_PHOSPHOR);
        lv_obj_set_flag(s_lcd, LV_OBJ_FLAG_HIDDEN, show != MUSE_LOOK_LCD);
        lv_obj_set_flag(s_blk, LV_OBJ_FLAG_HIDDEN, show != MUSE_LOOK_BLOCKS);
        s_look_shown = show;
        s_next = 0;
    }
    if (show != MUSE_LOOK_NONE && now >= s_next) {
        s_next = now + 0.5f;
        if (show == MUSE_LOOK_PHOSPHOR) tick_field();
        else if (show == MUSE_LOOK_LCD) tick_pocket();
        else tick_blocks();
    }
    if (show == MUSE_LOOK_BLOCKS) tick_blocks_motion(now);
    return look;
}

int muse_retro_muse_y(void)
{
    /* Between the top's decoration and the bottom's. */
    return s_look_shown == MUSE_LOOK_PHOSPHOR ? (PH_RULE_Y + 12 + PH_BAR_Y - 30) / 2
         : s_look_shown == MUSE_LOOK_LCD ? (LCD_ROW1_Y + 22 + LCD_ROW2_Y - 22) / 2
         : s_look_shown == MUSE_LOOK_BLOCKS ? BLK_GROUND_Y - 86 : -1;   /* standing on the grass */
}

void muse_retro_raise(lv_obj_t *canvas)
{
    /* Just over Muse, under the face's own words and controls. */
    if (!s_ph || !canvas) return;
    lv_obj_t *l[3] = { s_ph, s_lcd, s_blk };
    for (int i = 0; i < 3; i++) lv_obj_move_to_index(l[i], lv_obj_get_index(canvas) + 1);
}

uint32_t muse_retro_bg(int look)
{
    return look == MUSE_LOOK_LCD ? MUSE_LCD_PAPER
         : look == MUSE_LOOK_BLOCKS ? (s_night ? BLK_SKY_NIGHT : BLK_SKY_DAY) : 0x000000;
}

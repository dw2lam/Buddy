/*
 * Glow: light round a round screen's rim while you talk to it.
 *
 * Looks:
 *   Flow   three currents of colour drift round the edge at their own speeds
 *          and mix where they meet; the light reaches inward as far as the
 *          voice pushes it.
 *   Beam   one bright head with a long fading tail circles the rim, swelling
 *          with the voice.
 *   Comet  a thin, quick comet: a sharp head and a short tail.
 *   Sweep  the palette as a gradient all the way round, turning.
 *   Pulse  a thin ring that brightens and swells with the voice.
 *   Wave   the voice as ripples: the ring reaches in where it's loud.
 * The whole rim is redrawn every frame (it used to be half a frame each, so
 * a beam jumped where the halves met), at 1024 steps round; the thin looks
 * reach in only 12-14 px, so the panel's link has time for them and Muse.
 * Listening it answers your voice, thinking it hurries round, speaking it
 * breathes with the reply.
 *
 * Cost: each frame builds one small table, colour by (angle, depth), about
 * 24 k entries. Pixels are made only when LVGL draws them: a decoder looks
 * each one up through a fixed map of the screen to (angle, depth), straight
 * into LVGL's strip, so there is no frame buffer to fill or copy.
 */
#ifdef BUI_GLOW_HOST
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
typedef enum { BUI_GLOW_OFF, BUI_GLOW_LISTEN, BUI_GLOW_THINK, BUI_GLOW_SPEAK } bui_glow_mode_t;
typedef enum { BUI_GLOW_FLOW, BUI_GLOW_BEAM, BUI_GLOW_COMET, BUI_GLOW_SWEEP, BUI_GLOW_PULSE, BUI_GLOW_WAVE,
               BUI_GLOW_STYLE_COUNT } bui_glow_style_t;
typedef enum { BUI_GLOW_ACCENT, BUI_GLOW_VIVID, BUI_GLOW_MONO, BUI_GLOW_OCEAN, BUI_GLOW_SUNSET, BUI_GLOW_GREEN,
               BUI_GLOW_PALETTE_COUNT } bui_glow_palette_t;
typedef struct bui_glow bui_glow_t;
void bui_glow_set(bui_glow_t *g, bui_glow_mode_t mode, float level, uint32_t accent);
#define GLOW_ALLOC(n) calloc(1, (n))
#define GLOW_FREE free
#else
#include "buddy_ui.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "src/draw/lv_image_decoder_private.h"   /* the decoder's dsc */
#include "src/misc/lv_area_private.h"            /* lv_area_intersect */
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#define GLOW_ALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define GLOW_FREE heap_caps_free
#endif

#include <math.h>
#include <string.h>

#define GLOW_ANG 1024       /* angle steps round the rim, ~1.4 px each on a 466 px screen */
#define GLOW_BAND 34        /* deepest the light reaches, px */
#define DEPTHS 36           /* GLOW_BAND + 2 */
#define OUTSIDE 0xffff      /* map entry for pixels off the band */
#define CURRENTS 3
#define TAU 6.2831853f

struct bui_glow {
    int d;
    uint16_t *map;                      /* d x d: angle * DEPTHS + depth, or OUTSIDE */
    uint16_t *lut;                      /* this frame's colour by angle and depth */
    bui_glow_mode_t mode;
    bui_glow_style_t style;
    bui_glow_palette_t palette;
    uint32_t accent;
    float level, level_s, energy, t, reach_half[2];
    float spread;
    int half;                           /* which half the next step builds: 0 top, 1 bottom, 2 both */
    float rgb[CURRENTS][3];             /* target colours */
    float cur[CURRENTS][3];             /* shown, easing toward them */
    float pos[CURRENTS], speed[CURRENTS], width[CURRENTS], amp[CURRENTS];
    float beam;                         /* the beam's head, in turns */
    float sweep;                        /* Sweep's and Wave's turn of the palette, in turns */
    float arc;                          /* lit this far round (bui_glow_set_arc) */
    float wave_ph[3];                   /* Wave's ripples */
    bool lit;
    /* per frame, per angle */
    uint16_t r_[GLOW_ANG], g_[GLOW_ANG], b_[GLOW_ANG];
    uint16_t inv[GLOW_ANG];             /* 255 * 256 / reach, so depth * inv >> 8 is 0..255 */
    uint8_t fall[256];                  /* brightness by fraction of reach */
};

static void hsv(float h, float s, float v, float out[3])
{
    h = fmodf(h, 1.0f);
    if (h < 0) h += 1;
    float i = floorf(h * 6), f = h * 6 - i, p = v * (1 - s), q = v * (1 - f * s), u = v * (1 - (1 - f) * s);
    float r, g, b;
    switch ((int)i % 6) {
    case 0: r = v; g = u; b = p; break;
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = u; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = u; g = p; b = v; break;
    default: r = v; g = p; b = q; break;
    }
    out[0] = r * 255; out[1] = g * 255; out[2] = b * 255;
}

static void to_hsv(uint32_t c, float *h, float *s, float *v)
{
    float r = (c >> 16 & 255) / 255.0f, g = (c >> 8 & 255) / 255.0f, b = (c & 255) / 255.0f;
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    *v = mx;
    *s = mx > 0 ? d / mx : 0;
    if (d <= 0) { *h = 0; return; }
    if (mx == r) *h = fmodf((g - b) / d, 6) / 6;
    else if (mx == g) *h = ((b - r) / d + 2) / 6;
    else *h = ((r - g) / d + 4) / 6;
    if (*h < 0) *h += 1;
}

static void hex(uint32_t c, float out[3])
{
    out[0] = (float)(c >> 16 & 255);
    out[1] = (float)(c >> 8 & 255);
    out[2] = (float)(c & 255);
}

static void palette_colours(bui_glow_t *g)
{
    static const uint32_t SETS[BUI_GLOW_PALETTE_COUNT][CURRENTS] = {
        [BUI_GLOW_VIVID] = { 0xff3d7f, 0x8f5bff, 0x2ec5ff },
        [BUI_GLOW_MONO] = { 0xffffff, 0xaab0bd, 0x7d8494 },
        [BUI_GLOW_OCEAN] = { 0x12b8ff, 0x1f5dff, 0x2fe0c4 },
        [BUI_GLOW_SUNSET] = { 0xff7a1f, 0xff3b6b, 0xffc93d },
        [BUI_GLOW_GREEN] = { 0x30d158, 0x1fae55, 0x8ef5a8 },
    };
    if (g->palette == BUI_GLOW_ACCENT) {
        float h, s, v;
        to_hsv(g->accent, &h, &s, &v);
        if (s < 0.25f) s = 0.25f;      /* a gray accent still glows with some colour */
        /* The accent and its neighbours either side. */
        hsv(h, s, 1, g->rgb[0]);
        hsv(h + 0.09f, s * 0.9f, 1, g->rgb[1]);
        hsv(h - 0.10f, s * 0.85f, 1, g->rgb[2]);
    } else {
        for (int k = 0; k < CURRENTS; k++) hex(SETS[g->palette][k], g->rgb[k]);
    }
}

bui_glow_t *bui_glow_create(int d)
{
    bui_glow_t *g = GLOW_ALLOC(sizeof(*g));
    if (!g) return NULL;
    g->d = d;
    g->map = GLOW_ALLOC((size_t)d * d * 2);
    g->lut = GLOW_ALLOC((size_t)GLOW_ANG * DEPTHS * 2);
    if (!g->map || !g->lut) {
        GLOW_FREE(g->map);
        GLOW_FREE(g->lut);
        GLOW_FREE(g);
        return NULL;
    }
    float ro = d / 2.0f, ri = ro - GLOW_BAND, c = (d - 1) / 2.0f;
    for (int y = 0; y < d; y++) {
        for (int x = 0; x < d; x++) {
            float dx = x - c, dy = y - c, r2 = dx * dx + dy * dy;
            uint16_t v = OUTSIDE;
            if (r2 <= ro * ro && r2 >= ri * ri) {
                /* 0 at the top, clockwise */
                float a = atan2f(dx, -dy) / TAU;
                if (a < 0) a += 1;
                int ai = (int)(a * GLOW_ANG) & (GLOW_ANG - 1);
                int depth = (int)(ro - sqrtf(r2));
                if (depth > DEPTHS - 1) depth = DEPTHS - 1;
                v = (uint16_t)(ai * DEPTHS + depth);
            }
            g->map[y * d + x] = v;
        }
    }
    /* A bright lip at the edge, then a long soft fade. */
    for (int i = 0; i < 256; i++) {
        float q = i / 255.0f, f = (1 - q) * (1 - q);
        f = 0.75f * f + 0.25f * expf(-q * 9);
        g->fall[i] = (uint8_t)(f * 255);
    }
    static const float SEED[CURRENTS][4] = {
        { 0.00f,  0.21f, 0.16f, 1.00f },
        { 0.37f, -0.15f, 0.12f, 0.85f },
        { 0.69f,  0.11f, 0.20f, 0.90f },
    };
    for (int k = 0; k < CURRENTS; k++) {
        g->pos[k] = SEED[k][0];
        g->speed[k] = SEED[k][1];
        g->width[k] = SEED[k][2];
        g->amp[k] = SEED[k][3];
    }
    g->half = 2;
    g->spread = 1;
    g->arc = 1;
    g->accent = 0x0a84ff;
    palette_colours(g);
    memcpy(g->cur, g->rgb, sizeof(g->rgb));
    return g;
}

void bui_glow_set_look(bui_glow_t *g, bui_glow_style_t style, bui_glow_palette_t palette)
{
    g->style = style < BUI_GLOW_STYLE_COUNT ? style : BUI_GLOW_FLOW;
    g->palette = palette < BUI_GLOW_PALETTE_COUNT ? palette : BUI_GLOW_ACCENT;
    palette_colours(g);
}

void bui_glow_set_arc(bui_glow_t *g, float frac) { g->arc = frac < 0 ? 0 : frac > 1 ? 1 : frac; }

void bui_glow_set(bui_glow_t *g, bui_glow_mode_t mode, float level, uint32_t accent)
{
    g->mode = mode;
    g->level = level < 0 ? 0 : level > 1 ? 1 : level;
    if (accent != g->accent) {
        g->accent = accent;
        palette_colours(g);
    }
}

float bui_glow_reach(const bui_glow_t *g) { return g->lit ? fmaxf(g->reach_half[0], g->reach_half[1]) : 0; }
float bui_glow_reach_half(const bui_glow_t *g, int half) { return g->lit ? g->reach_half[half & 1] : 0; }
void bui_glow_set_half(bui_glow_t *g, int half) { g->half = half; }

/* Distance between angles in turns, -0.5..0.5. */
static inline float wrap(float a)
{
    return a - floorf(a + 0.5f);
}

/* Flow: each current's share at angle a, mixed. Returns the summed weight. */
static float flow_at(const bui_glow_t *g, float a, const float inv_w[], const float amps[], float col[3])
{
    float sum = 0;
    col[0] = col[1] = col[2] = 0;
    for (int k = 0; k < CURRENTS; k++) {
        float x = wrap(a - g->pos[k]) * inv_w[k];
        float e = amps[k] * expf(-x * x);
        /* Thinking, a tail behind the one that chases. */
        if (g->mode == BUI_GLOW_THINK && k == 0) {
            float b = wrap(g->pos[k] - a);
            if (b > 0 && b < 0.45f) e += 0.5f * (1 - b / 0.45f) * (1 - b / 0.45f);
        }
        sum += e;
        for (int c = 0; c < 3; c++) col[c] += g->cur[k][c] * e;
    }
    if (sum > 1e-4f) {
        for (int c = 0; c < 3; c++) col[c] /= sum;
    } else {
        for (int c = 0; c < 3; c++) col[c] = g->cur[0][c];
    }
    return sum;
}

/* Beam: a head at g->beam with its tail behind it, colour running along the
 * palette from head to tail. */
static float beam_at(const bui_glow_t *g, float a, float tail, float col[3])
{
    float b = wrap(g->beam - a);                       /* turns behind the head */
    float head = expf(-(b * 26) * (b * 26));           /* a bright head */
    float e = 1.3f * head;
    float u = 0;
    if (b > 0 && b < tail) {
        u = b / tail;
        e += powf(1 - u, 0.8f) * 1.25f;                   /* a tail that lingers, then goes */
    }
    /* Head is the first colour, whitening a touch; the tail fades through the others. */
    float m = u * 2;
    int i = m < 1 ? 0 : 1;
    float f = m < 1 ? m : m - 1;
    for (int c = 0; c < 3; c++) {
        col[c] = g->cur[i][c] + (g->cur[i + 1][c] - g->cur[i][c]) * f;
        col[c] += (255 - col[c]) * 0.35f * head;
    }
    return e;
}

/* How far in each look may reach, px: the thin ones leave the panel's link
 * time for Muse in the same frame. */
static const float MAX_REACH[BUI_GLOW_STYLE_COUNT] = { 24, 22, 14, 12, 12, 24 };

/* The palette's three colours as a loop, at u turns round it. */
static void loop_colour(const bui_glow_t *g, float u, float col[3])
{
    u -= floorf(u);
    float m = u * CURRENTS;
    int i = (int)m;
    float f = m - (float)i;
    f = f * f * (3 - 2 * f);
    const float *a = g->cur[i % CURRENTS], *b = g->cur[(i + 1) % CURRENTS];
    for (int c = 0; c < 3; c++) col[c] = a[c] + (b[c] - a[c]) * f;
}

/* The newer looks: colour, brightness (about 0..1.3) and reach at angle a.
 * They show fully as soon as the glow is on (presence), the voice adding to
 * that, so a quiet room still gets a clear ring. */
static void look_at(const bui_glow_t *g, float a, float col[3], float *lum, float *reach)
{
    float lv = g->level_s, pres = fminf(g->energy / 0.4f, 1.0f);
    switch (g->style) {
    case BUI_GLOW_COMET: {
        float b = wrap(g->beam - a);                    /* turns behind the head */
        float head = expf(-(b * 48) * (b * 48));
        float tail = 0.24f + 0.2f * lv;
        float e = 1.4f * head;
        float u = 0;
        if (b > 0 && b < tail) {
            u = b / tail;
            e += (1 - u) * (1 - u) * 1.05f;
        }
        loop_colour(g, 0.5f * u, col);
        for (int c = 0; c < 3; c++) col[c] += (255 - col[c]) * 0.45f * head;
        *lum = (0.06f + e * (0.85f + 0.4f * lv)) * pres;
        *reach = 4 + 10 * fminf(e, 1.0f) * pres;
        break;
    }
    case BUI_GLOW_SWEEP:
        loop_colour(g, a + g->sweep, col);
        *lum = (0.85f + 0.12f * sinf(TAU * (a * 2 + g->sweep * 3)) + 0.3f * lv) * pres;
        *reach = (6 + 6 * lv) * pres;
        break;
    case BUI_GLOW_PULSE: {
        /* One colour, the palette's first, drifting a touch toward the next round the ring. */
        loop_colour(g, 0.18f * (0.5f + 0.5f * cosf(TAU * (a - g->sweep))), col);
        float breathe = g->mode == BUI_GLOW_THINK ? 0.5f + 0.5f * sinf(g->t * 5.5f) : lv;
        *lum = (0.55f + 0.7f * breathe) * pres;
        *reach = (4 + 8 * breathe) * pres;
        break;
    }
    case BUI_GLOW_WAVE: {
        loop_colour(g, a + g->sweep, col);
        /* Ripples round the ring, as tall as the voice is loud. */
        float w = 0.5f * sinf(TAU * a * 3 + g->wave_ph[0]) + 0.3f * sinf(TAU * a * 5 - g->wave_ph[1]) +
                  0.2f * sinf(TAU * a * 9 + g->wave_ph[2]);
        float env = 0.5f + 0.5f * w;                    /* 0..1 */
        float amp = g->mode == BUI_GLOW_THINK ? 0.5f : fminf(0.2f + 1.1f * lv, 1.0f);
        *lum = (0.7f + 0.6f * env * amp) * pres;
        *reach = (4 + 20 * env * amp) * pres;
        break;
    }
    default:
        *lum = 0;
        *reach = 0;
        break;
    }
}

/* Colours and reach for angles [i0, i1); returns the deepest reach among them. */
static float build(bui_glow_t *g, int i0, int i1, int unused)
{
    (void)unused;
    float inv_w[CURRENTS], amps[CURRENTS];
    for (int k = 0; k < CURRENTS; k++) {
        inv_w[k] = 1 / (g->width[k] * g->spread * (1 + 0.35f * sinf(g->t * (0.7f + 0.3f * k) + k * 2.1f)));
        amps[k] = g->mode == BUI_GLOW_THINK ? (k == 0 ? 1.15f : 0.35f) : g->amp[k];
    }
    float tail = 0.36f + 0.2f * g->level_s + (g->mode == BUI_GLOW_SPEAK ? 0.08f * sinf(g->t * 5) : 0);

    float reach_max = 0, cap = MAX_REACH[g->style];
    bool older = g->style == BUI_GLOW_FLOW || g->style == BUI_GLOW_BEAM;
    for (int i = i0; i < i1; i++) {
        float a = (float)i / GLOW_ANG, col[3], lum, reach = 0;
        if (older) {
            float sum = g->style == BUI_GLOW_BEAM ? beam_at(g, a, tail, col) : flow_at(g, a, inv_w, amps, col);
            /* A faint ring all the way round, so the edge never goes fully dark mid-sentence. */
            float base = g->style == BUI_GLOW_BEAM ? 0.1f : 0.16f;
            lum = (base + sum) * g->energy * (g->style == BUI_GLOW_BEAM ? 1.25f : 1.0f);
        } else {
            look_at(g, a, col, &lum, &reach);
        }
        /* Past the level (a charge): a faint track, the edge soft over ~1 % of a turn. */
        float kept = 1;
        if (g->arc < 1) {
            float past = (a - g->arc) / 0.012f;
            kept = past <= 0 ? 1 : past >= 1 ? 0 : 1 - past;
            lum = lum * 1.3f * kept + 0.07f * fminf(g->energy / 0.4f, 1.0f) * (1 - kept);   /* the lit part bolder */
        }
        /* Bright where light piles up, whitening a touch at the hottest. */
        float wht = lum > 1 ? fminf((lum - 1) * 0.6f, 0.5f) : 0;
        float bright = fminf(lum, 1.0f);
        for (int c = 0; c < 3; c++) col[c] = (col[c] + (255 - col[c]) * wht) * bright;
        g->r_[i] = (uint16_t)col[0];
        g->g_[i] = (uint16_t)col[1];
        g->b_[i] = (uint16_t)col[2];
        if (older) reach = 6 + (GLOW_BAND - 8) * fminf(0.25f + 0.85f * lum, 1.0f);
        if (g->arc < 1) reach = fmaxf(reach, 16) * kept + 3 * (1 - kept);   /* a charge: a solid band */
        if (reach > (g->arc < 1 ? 18 : cap)) reach = g->arc < 1 ? 18 : cap;
        if (reach < 2) reach = 2;
        if (reach > reach_max) reach_max = reach;
        g->inv[i] = (uint16_t)(255.0f * 256.0f / reach);
    }

    /* Colour by angle and depth: each pixel is then one lookup. */
    for (int i = i0; i < i1; i++) {
        uint16_t *row = &g->lut[i * DEPTHS];
        uint32_t inv = g->inv[i], R = g->r_[i], G = g->g_[i], B = g->b_[i];
        int depth = 0;
        for (; depth < DEPTHS; depth++) {
            uint32_t q = (depth * inv) >> 8;
            if (q >= 255) break;
            uint32_t f = g->fall[q];
            /* A little ordered dither hides the 565 steps in the fade. */
            uint32_t dz = (uint32_t)((i ^ depth) & 3);
            uint32_t r = (R * f + dz * 96) >> 8, gg = (G * f + dz * 48) >> 8, b = (B * f + dz * 96) >> 8;
            if (r > 255) r = 255;
            if (gg > 255) gg = 255;
            if (b > 255) b = 255;
            row[depth] = (uint16_t)((r >> 3) << 11 | (gg >> 2) << 5 | b >> 3);
        }
        for (; depth < DEPTHS; depth++) row[depth] = 0;
    }
    return reach_max;
}

bool bui_glow_step(bui_glow_t *g, float dt)
{
    if (dt > 0.1f) dt = 0.1f;
    g->t += dt;
    float k_up = 1 - expf(-dt * 18), k_dn = 1 - expf(-dt * 5);
    g->level_s += (g->level - g->level_s) * (g->level > g->level_s ? k_up : k_dn);

    float target = 0, spin = 1;
    g->spread = 1;
    switch (g->mode) {
    case BUI_GLOW_LISTEN: target = 0.42f + 0.75f * g->level_s; spin = 1.0f; break;
    case BUI_GLOW_THINK:  target = 0.55f; spin = 2.6f; g->spread = 0.7f; break;
    case BUI_GLOW_SPEAK:  target = 0.38f + 0.7f * g->level_s; spin = 0.6f; g->spread = 1.35f; break;
    default: break;
    }
    g->energy += (target - g->energy) * (1 - expf(-dt * (target > g->energy ? 7 : 4)));
    float kc = 1 - expf(-dt * 3);
    for (int k = 0; k < CURRENTS; k++) {
        for (int c = 0; c < 3; c++) g->cur[k][c] += (g->rgb[k][c] - g->cur[k][c]) * kc;
        g->pos[k] += g->speed[k] * spin * dt;
    }
    /* The beam laps in about two seconds, faster while thinking and with a loud
     * voice; the comet quicker still. */
    float lap = (0.45f + 0.35f * g->level_s) * (g->mode == BUI_GLOW_THINK ? 2.2f : 1.0f);
    if (g->style == BUI_GLOW_COMET) lap *= 1.6f;
    g->beam += dt * lap;
    g->beam -= floorf(g->beam);
    float turn = g->mode == BUI_GLOW_THINK ? 0.55f : g->mode == BUI_GLOW_SPEAK ? 0.22f : 0.14f + 0.2f * g->level_s;
    g->sweep += dt * turn;
    g->sweep -= floorf(g->sweep);
    static const float RIPPLE[3] = { 2.3f, 3.1f, 4.7f };
    for (int k = 0; k < 3; k++) {
        g->wave_ph[k] += dt * RIPPLE[k] * (g->mode == BUI_GLOW_THINK ? 1.6f : 1.0f + 1.5f * g->level_s);
        if (g->wave_ph[k] > TAU) g->wave_ph[k] -= TAU;
    }

    if (g->energy < 0.004f) {
        if (!g->lit) return false;
        g->energy = 0;
        memset(g->lut, 0, (size_t)GLOW_ANG * DEPTHS * 2);
        g->lit = false;
        return true;        /* one last frame, dark */
    }
    g->lit = true;

    /* The whole rim every frame. */
    g->reach_half[0] = g->reach_half[1] = build(g, 0, GLOW_ANG, 0);
    return true;
}

void bui_glow_render(const bui_glow_t *g, uint16_t *dst, int stride, int x1, int x2, int y1, int y2)
{
    const uint16_t *lut = g->lut;
    for (int y = y1; y <= y2; y++, dst += stride) {
        const uint16_t *m = &g->map[y * g->d + x1];
        for (int x = 0; x <= x2 - x1; x++) {
            uint16_t v = m[x];
            dst[x] = v == OUTSIDE ? 0 : lut[v];
        }
    }
}

#ifndef BUI_GLOW_HOST
/* ---- LVGL: an image whose pixels a decoder makes strip by strip ----
 * Drawn only in slabs of the band, so nothing under Muse is touched. */

volatile int bui_glow_slab = 26;   /* rows per slab of the band; bench-tunable */
#define SLAB_ROWS bui_glow_slab
#define STRIP_ROWS 16
#define STRIPS LV_DRAW_SW_DRAW_UNIT_CNT

static bui_glow_t *s_g;
static lv_image_dsc_t s_src;
static lv_draw_buf_t *s_strips[STRIPS];
static bool s_strip_busy[STRIPS];
static bool s_dark = true;
static float s_band_prev[2];

static lv_result_t dec_info(lv_image_decoder_t *dec, lv_image_decoder_dsc_t *dsc, lv_image_header_t *header)
{
    (void)dec;
    if (dsc->src != &s_src) return LV_RESULT_INVALID;
    *header = s_src.header;
    return LV_RESULT_OK;
}

static lv_result_t dec_open(lv_image_decoder_t *dec, lv_image_decoder_dsc_t *dsc)
{
    (void)dec;
    for (int i = 0; i < STRIPS; i++) {
        if (!s_strip_busy[i]) {
            s_strip_busy[i] = true;
            dsc->user_data = s_strips[i];
            return LV_RESULT_OK;
        }
    }
    return LV_RESULT_INVALID;
}

static lv_result_t dec_get_area(lv_image_decoder_t *dec, lv_image_decoder_dsc_t *dsc,
                                const lv_area_t *full, lv_area_t *area)
{
    (void)dec;
    int32_t y1 = area->y1 == LV_COORD_MIN ? full->y1 : area->y2 + 1;
    if (y1 > full->y2) return LV_RESULT_INVALID;
    int32_t y2 = LV_MIN(y1 + STRIP_ROWS - 1, full->y2);
    int32_t w = lv_area_get_width(full);
    lv_draw_buf_t *buf = lv_draw_buf_reshape(dsc->user_data, LV_COLOR_FORMAT_RGB565, w, y2 - y1 + 1, LV_STRIDE_AUTO);
    if (!buf) return LV_RESULT_INVALID;
    bui_glow_render(s_g, (uint16_t *)buf->data, buf->header.stride / 2, full->x1, full->x2, y1, y2);
    area->x1 = full->x1;
    area->x2 = full->x2;
    area->y1 = y1;
    area->y2 = y2;
    dsc->decoded = buf;
    return LV_RESULT_OK;
}

static void dec_close(lv_image_decoder_t *dec, lv_image_decoder_dsc_t *dsc)
{
    (void)dec;
    for (int i = 0; i < STRIPS; i++) {
        if (s_strips[i] == dsc->user_data) s_strip_busy[i] = false;
    }
}

/* A slab's pieces of the band (depth px in from the rim): one across the
 * top or bottom, else a left and a right. */
static int band_pieces(const lv_area_t *c, int32_t y, int32_t y2, int32_t depth, lv_area_t out[2])
{
    int32_t cx = (c->x1 + c->x2) / 2, cy = (c->y1 + c->y2) / 2;
    int32_t ro = lv_area_get_width(c) / 2 + 1, ri = ro - depth - 2;
    int32_t near = y <= cy && cy <= y2 ? 0 : LV_MIN(LV_ABS(y - cy), LV_ABS(y2 - cy));
    int32_t far = LV_MAX(LV_ABS(y - cy), LV_ABS(y2 - cy));
    int32_t ow = near < ro ? (int32_t)ceilf(sqrtf((float)(ro * ro - near * near))) : 0;
    int32_t iw = far < ri ? (int32_t)sqrtf((float)(ri * ri - far * far)) : 0;
    out[0] = (lv_area_t){ cx - ow, y, iw ? cx - iw : cx + ow, y2 };
    out[1] = (lv_area_t){ cx + iw, y, cx + ow, y2 };
    return ow ? (iw ? 2 : 1) : 0;
}

static void on_draw(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_current_target(e);
    lv_event_stop_processing(e);
    if (s_dark) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    const lv_area_t clip = layer->_clip_area;
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    for (int32_t y = LV_MAX(clip.y1, c.y1); y <= LV_MIN(clip.y2, c.y2); y += SLAB_ROWS) {
        int32_t y2 = LV_MIN(y + SLAB_ROWS - 1, clip.y2);
        lv_area_t p[2];
        int n = band_pieces(&c, y, y2, GLOW_BAND, p);
        for (int i = 0; i < n; i++) {
            if (lv_area_intersect(&layer->_clip_area, &clip, &p[i])) {
                lv_draw_image_dsc_t d;
                lv_draw_image_dsc_init(&d);
                d.src = &s_src;
                lv_draw_image(layer, &d, &c);
            }
        }
    }
    layer->_clip_area = clip;
}

/* Only as deep as the light reaches now, or did when that half last went
 * (to clear it). half: 0 the top, 1 the bottom, 2 both. The panel's link,
 * not the drawing, is what a frame runs out of time on (lcd_bands' stats:
 * ~80 us/KB), so each frame sends one half of the rim. */
static void invalidate_band(lv_obj_t *obj, float depth, int half)
{
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    lv_obj_t *parent = lv_obj_get_parent(obj);
    int32_t dpx = (int32_t)ceilf(depth) + 2;
    if (dpx > GLOW_BAND) dpx = GLOW_BAND;
    int32_t mid = c.y1 + (c.y2 - c.y1 + 1) / 2;
    int32_t from = half == 1 ? mid : c.y1, to = half == 0 ? mid - 1 : c.y2;
    for (int32_t y = from; y <= to; y += SLAB_ROWS) {
        lv_area_t p[2];
        int n = band_pieces(&c, y, LV_MIN(y + SLAB_ROWS - 1, to), dpx, p);
        for (int i = 0; i < n; i++) lv_obj_invalidate_area(parent, &p[i]);
    }
}

lv_obj_t *bui_glow_obj(lv_obj_t *parent, bui_glow_t *g)
{
    if (s_g) return NULL;       /* one glow at a time: the decoder is shared */
    s_g = g;
    s_src.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_src.header.cf = LV_COLOR_FORMAT_RGB565;
    s_src.header.w = s_src.header.h = g->d;
    s_src.header.stride = g->d * 2;
    s_src.data = (const uint8_t *)&s_src;   /* LVGL skips sources without data */
    s_src.data_size = 0;
    for (int i = 0; i < STRIPS; i++) {
        s_strips[i] = lv_draw_buf_create(g->d, STRIP_ROWS, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
        if (!s_strips[i]) return NULL;
    }
    lv_image_decoder_t *dec = lv_image_decoder_create();
    if (!dec) return NULL;
    lv_image_decoder_set_info_cb(dec, dec_info);
    lv_image_decoder_set_open_cb(dec, dec_open);
    lv_image_decoder_set_get_area_cb(dec, dec_get_area);
    lv_image_decoder_set_close_cb(dec, dec_close);
    dec->name = "glow";

    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, g->d, g->d);
    lv_obj_center(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_event_cb(obj, on_draw, LV_EVENT_DRAW_MAIN, NULL);
    return obj;
}

volatile int bui_glow_debug;   /* bench: 1 skips the render, 2 the redraw */

/* ---- Direct: past LVGL, straight to the panel ----
 * LVGL draws into PSRAM bands and copies them out; for the rim that is most
 * of a frame. When nothing else shows on the rim, the host can take the
 * band's rectangles itself (bui_glow_set_direct): a task sends each one with
 * pixels made straight into the panel's buffers, from a copy of the colours,
 * while LVGL draws Muse. A rectangle the host says is in use (Muse, a
 * caption) still goes through LVGL. */

#define SEND_MAX 64

static bui_glow_send_fn s_send;
static bui_glow_busy_fn s_busy;
static SemaphoreHandle_t s_go;
static volatile bool s_sending;
/* In PSRAM: internal RAM is short at boot. */
EXT_RAM_BSS_ATTR static lv_area_t s_send_rects[SEND_MAX];
static volatile int s_send_n;
static lv_area_t s_obj_coords;

typedef struct {
    int x1, y1;
} fill_arg_t;
EXT_RAM_BSS_ATTR static fill_arg_t s_fill_args[SEND_MAX];
EXT_RAM_BSS_ATTR static void *s_fill_argp[SEND_MAX];
EXT_RAM_BSS_ATTR static int s_rect_xy[SEND_MAX][4];

/* Rows of a rectangle in the panel's byte order (RGB565, bytes swapped). */
static void fill_rows(uint8_t *dst, int stride, int row, int rows, void *arg)
{
    const fill_arg_t *a = arg;
    const bui_glow_t *g = s_g;
    int w = stride / 2;
    for (int r = 0; r < rows; r++) {
        int y = a->y1 + row + r - s_obj_coords.y1;
        uint16_t *out = (uint16_t *)(dst + (size_t)r * stride);
        const uint16_t *m = &g->map[y * g->d + (a->x1 - s_obj_coords.x1)];
        for (int x = 0; x < w; x++) {
            uint16_t v = m[x];
            uint16_t c = v == OUTSIDE ? 0 : g->lut[v];   /* the tick builds no new one till this is sent */
            out[x] = (uint16_t)(c >> 8 | c << 8);
        }
    }
}

static void send_task(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        int n = s_send_n;
        for (int i = 0; i < n; i++) {
            const lv_area_t *r = &s_send_rects[i];
            s_fill_args[i] = (fill_arg_t){ r->x1, r->y1 };
            s_fill_argp[i] = &s_fill_args[i];
            s_rect_xy[i][0] = r->x1;
            s_rect_xy[i][1] = r->y1;
            s_rect_xy[i][2] = r->x2 + 1;
            s_rect_xy[i][3] = r->y2 + 1;
        }
        /* The whole rim as one job: one wait for the scan, not one a piece. */
        s_send(n, (const int (*)[4])s_rect_xy, fill_rows, s_fill_argp);
        s_sending = false;
    }
}

bool bui_glow_set_direct(bui_glow_send_fn send, bui_glow_busy_fn busy)
{
    if (s_go) return true;
    s_go = xSemaphoreCreateBinary();
    if (!s_go ||
        xTaskCreateWithCaps(send_task, "glow_send", 3072, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return false;
    }
    s_send = send;
    s_busy = busy;
    return true;
}

/* The rim's rectangles (half: 0 top, 1 bottom, 2 all), even-aligned for the
 * panel; those the host is using go to LVGL instead. Returns how many are for
 * the task. */
static int plan_direct(lv_obj_t *obj, float depth, int half)
{
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    s_obj_coords = c;
    lv_obj_t *parent = lv_obj_get_parent(obj);
    int32_t dpx = (int32_t)ceilf(depth) + 2;
    if (dpx > GLOW_BAND) dpx = GLOW_BAND;
    int32_t mid = c.y1 + (c.y2 - c.y1 + 1) / 2;
    int32_t from = half == 1 ? mid : c.y1, to = half == 0 ? mid - 1 : c.y2;
    int n = 0;
    for (int32_t y = from; y <= to;) {
        /* Slabs: short at the top and bottom, where the band runs across and a
         * tall slab would sweep in the hole inside it; tall down the sides. */
        int32_t off = LV_ABS(y - (c.y1 + c.y2) / 2), half_h = (c.y2 - c.y1) / 2;
        int32_t slab = off > half_h - dpx * 3 ? LV_MAX(4, dpx / 2) : SLAB_ROWS * 2;
        int32_t y2 = LV_MIN(y + slab - 1, to);
        lv_area_t p[2];
        int k = band_pieces(&c, y, y2, dpx, p);
        y = y2 + 1;
        for (int i = 0; i < k; i++) {
            lv_area_t a = p[i];
            a.x1 = LV_MAX(a.x1, c.x1) & ~1;
            a.y1 = a.y1 & ~1;
            a.x2 = LV_MIN(a.x2, c.x2) | 1;
            a.y2 = a.y2 | 1;
            if (a.x2 > c.x2) a.x2 = c.x2;
            if (a.y2 > c.y2) a.y2 = c.y2;
            if (s_busy && s_busy(&a)) {
                lv_obj_invalidate_area(parent, &a);
            } else if (n < (int)(sizeof(s_send_rects) / sizeof(s_send_rects[0]))) {
                s_send_rects[n++] = a;
            } else {
                lv_obj_invalidate_area(parent, &a);
            }
        }
    }
    return n;
}

void bui_glow_tick(lv_obj_t *obj, float dt)
{
    bui_glow_tick_ex(obj, dt, false);
}

void bui_glow_tick_ex(lv_obj_t *obj, float dt, bool direct)
{
    static float owed;   /* time from ticks skipped while the last rim was still going out */
    if (!obj || !s_g) return;
    if (bui_glow_debug & 1) {
        s_dark = false;
        if (!(bui_glow_debug & 2)) invalidate_band(obj, GLOW_BAND, 2);
        return;
    }
    direct = direct && s_go;
    if (direct && s_sending) {
        owed += dt;
        return;
    }
    dt += owed;
    owed = 0;
    s_g->half = 2;
    if (bui_glow_step(s_g, dt)) {
        if (bui_glow_debug & 2) return;
        s_dark = !s_g->lit;
        float now = bui_glow_reach(s_g);
        if (!s_g->lit) {
            /* Gone dark: clear it all, through LVGL. */
            invalidate_band(obj, fmaxf(s_band_prev[0], s_band_prev[1]), 2);
            s_band_prev[0] = s_band_prev[1] = 0;
            return;
        }
        /* As deep as it reaches now, or did last frame (to clear what's left). */
        float depth = fmaxf(now, s_band_prev[0]);
        s_band_prev[0] = s_band_prev[1] = now;
        if (direct) {
            s_send_n = plan_direct(obj, depth, 2);
            if (s_send_n) {
                s_sending = true;
                xSemaphoreGive(s_go);
            }
        } else {
            invalidate_band(obj, depth, 2);
        }
    }
}
#endif

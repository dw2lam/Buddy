#include "buddy_avatar.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define scratch_calloc(n, size) heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM)
#define scratch_free(p) heap_caps_free(p)
#else
#define scratch_calloc(n, size) calloc(n, size)
#define scratch_free(p) free(p)
#endif

#define N 240               /* outline vertices */
#define MAX_X 16            /* crossings per row: tufts add them */
#define FUR 64              /* fur texture, a power of two */
#define LUT_PAD 1024        /* room to run off either end, so the pixel loop needn't clamp */
#define LUT_N (256 + 2 * LUT_PAD)
#define MAX_SIZE 512
#define PI 3.14159265f
#define TAU 6.2831853f

typedef enum { SHAPE_ORB, SHAPE_CUSHION, SHAPE_PUFF, SHAPE_BLOOM, SHAPE_SPARK, SHAPE_BEAN,
               SHAPE_WISP, SHAPE_KIT, SHAPE_BOT, SHAPE_HEX, SHAPE_DRIP } shape_t;

typedef struct {
    const char *name;
    shape_t shape;
    uint32_t color;
    float face_y;           /* face centre, in radii, up negative */
    float eye_gap, eye_r;
    bool light_ink;         /* pale eyes for a dark body */
} type_t;

static const type_t TYPES[] = {
    { "Orb",     SHAPE_ORB,     0x4f8dff, -0.06f, 0.36f, 0.135f, false },
    { "Cushion", SHAPE_CUSHION, 0xff8a3c, -0.05f, 0.38f, 0.13f,  false },
    { "Puff",    SHAPE_PUFF,    0xe7ecf5, -0.02f, 0.34f, 0.125f, false },
    { "Bloom",   SHAPE_BLOOM,   0xff5d8f, -0.02f, 0.30f, 0.12f,  false },
    { "Spark",   SHAPE_SPARK,   0xffcf3f, -0.02f, 0.25f, 0.11f,  false },
    { "Bean",    SHAPE_BEAN,    0x37d67a, -0.10f, 0.32f, 0.13f,  false },
    { "Wisp",    SHAPE_WISP,    0xb99cff, -0.18f, 0.34f, 0.14f,  false },
    { "Kit",     SHAPE_KIT,     0xf4a65c, -0.02f, 0.38f, 0.125f, false },
    { "Bot",     SHAPE_BOT,     0x6d7a90, -0.05f, 0.38f, 0.15f,  true  },
    { "Hex",     SHAPE_HEX,     0x22c7c7, -0.03f, 0.34f, 0.13f,  false },
    { "Drip",    SHAPE_DRIP,    0x3fb4ff,  0.14f, 0.32f, 0.125f, false },
};
#define TYPE_COUNT (int)(sizeof(TYPES) / sizeof(TYPES[0]))



struct buddy_avatar {
    int size, type;
    uint32_t color;
    buddy_av_state_t state;
    float level, level_s, t, state_t;
    float out[N][2];                /* unit outline */
    float tuft[N];                  /* fur's reach beyond it at each vertex */
    uint8_t (*fur)[FUR];
    float px[N], py[N];
    buddy_av_motion_t motion;
    buddy_av_skin_t skin;
    float bpm, beat, sway;
    float lean_tx, lean_ty, lean_x, lean_y;   /* gravity across the screen, smoothed */
    float rolled;                             /* rolling round the screen, radians */
    bool calm;                                /* being edited: holds still */
    int expr, mood;                           /* buddy_av_expr_t: a timed face, and the resting one */
    int poop;                                 /* messes beside it */
    float expr_left;                          /* seconds the timed face has left */
    bool eye_happy;                           /* ^^ eyes this frame */
    int nshapes;                              /* this frame's hearts, z's, drops, blush */
    struct { uint8_t kind; float x, y, s; uint16_t color; uint8_t alpha; } shape[10];
    /* rig */
    uint32_t rng;
    float blink, blink_at;
    float look_x, look_y, look_tx, look_ty, look_at;
    float hop_t, hop_len, hop_h, spin, spin_v;
    float squash, squash_v, tilt, tilt_v, turn, turn_v, shake;
    float idle_hop_at;
    float dizzy, grumpy, shake_at[3];  /* shake reactions, in seconds left / when */
    /* this frame */
    float cx, cy, R, sx, sy, roll;
    float eye_l[2], eye_r[2], eye_a, eye_b, mouth_x, mouth_y, mouth_w, mouth_open, mouth_curve, lid;
    float hi_x, hi_y;
    int bx0, by0, bx1, by1;
    uint16_t *lut_base, *lut;       /* lut[-LUT_PAD .. 255 + LUT_PAD] */
    int16_t (*xs)[MAX_X];           /* row crossings, 1/16 px */
    uint8_t (*ws)[MAX_X];           /* their ramp width, 1/8 px */
    uint8_t *nx;
    int y_first, y_last;
};

/* ---------- shapes ---------- */

static float bump(float a, float at, float width)
{
    float d = fabsf(fmodf(a - at + 3 * PI, TAU) - PI);
    float q = d / width;
    return q < 1 ? (1 - q * q) * (1 - q * q) : 0;
}

/* Radius at angle a; 0 is east, -PI/2 is up. All star-shaped about the centre. */
static float shape_r(shape_t s, float a)
{
    float c = cosf(a), n = sinf(a);
    switch (s) {
    case SHAPE_CUSHION: case SHAPE_BOT: {
        float p = s == SHAPE_BOT ? 5.0f : 3.6f;
        return 0.98f / powf(powf(fabsf(c), p) + powf(fabsf(n), p), 1.0f / p);
    }
    case SHAPE_PUFF: {
        float r = 0.8f;
        for (int i = 0; i < 7; i++) r += 0.21f * bump(a, -PI / 2 + i * TAU / 7, 0.62f);
        return r;
    }
    case SHAPE_BLOOM: return 0.86f + 0.14f * cosf(5 * (a + PI / 2));
    case SHAPE_SPARK: { float w = cosf(5 * (a + PI / 2)); return 0.8f + 0.2f * w + 0.04f * w * w; }
    case SHAPE_BEAN: return (1.0f + 0.1f * n) * (1 - 0.06f * cosf(2 * a + 0.5f));
    case SHAPE_WISP: {
        /* The skirt eased in from the sides (smoothstep), so it meets the round
         * head with no step or kink: a plain switch at the horizon left a ledge. */
        if (n <= 0) return 1.0f;
        float e = n * n * (3 - 2 * n);
        return 1.0f + 0.14f * e + 0.07f * e * cosf(7 * a);
    }
    case SHAPE_KIT:
        return 0.88f + 0.42f * bump(a, -PI / 2 - 0.66f, 0.42f) + 0.42f * bump(a, -PI / 2 + 0.66f, 0.42f);
    case SHAPE_HEX: {
        float m = fmodf(a + TAU + PI / 6, PI / 3) - PI / 6;
        float r = 0.866f / cosf(m);
        return 0.72f * r + 0.28f * 0.93f + 0.02f;
    }
    case SHAPE_DRIP: {
        float q = (n + 1) / 2;   /* 0 top, 1 bottom */
        return 0.74f + 0.36f * bump(a, -PI / 2, 0.62f) + 0.24f * q;
    }
    default: return 1.0f;
    }
}

static inline uint16_t rgb565(float r, float g, float b)
{
    int R = r < 0 ? 0 : r > 255 ? 255 : (int)r, G = g < 0 ? 0 : g > 255 ? 255 : (int)g, B = b < 0 ? 0 : b > 255 ? 255 : (int)b;
    return (uint16_t)((R >> 3) << 11 | (G >> 2) << 5 | B >> 3);
}

/* Dark terminator through the body colour to a near-white highlight. */
static void build_lut(buddy_avatar_t *a)
{
    uint32_t c = a->color ? a->color : TYPES[a->type].color;
    float r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    for (int i = 0; i < 256; i++) {
        float t = i / 255.0f, R, G, B;
        if (t < 0.6f) {
            float k = t / 0.6f, s = 0.16f + 0.84f * k * k * (3 - 2 * k);
            /* Shadows deepen the body's own hue, a little richer rather than grayer.
             * Only a near-neutral body (white, slate) takes a cool cast, so warm
             * colours never go olive or purple underneath. */
            float L = 0.299f * r + 0.587f * g + 0.114f * b;
            float sat = (fmaxf(r, fmaxf(g, b)) - fminf(r, fminf(g, b))) / 255.0f;
            float rich = 1 + 0.3f * (1 - k), cool = 18 * (1 - k) * (1 - sat) * (1 - sat);
            R = (L + (r - L) * rich) * s;
            G = (L + (g - L) * rich) * s + cool * 0.3f;
            B = (L + (b - L) * rich) * s + cool;
        } else {
            float k = (t - 0.6f) / 0.4f;
            k *= k;
            R = r + (255 - r) * k;
            G = g + (255 - g) * k;
            B = b + (255 - b) * k;
        }
        a->lut[i] = rgb565(R, G, B);
    }
    for (int i = 1; i <= LUT_PAD; i++) {
        a->lut[-i] = a->lut[0];
        a->lut[255 + i] = a->lut[255];
    }
}

static float rnd(buddy_avatar_t *a);
static void hop(buddy_avatar_t *a, float len, float height);

/* Soft streaks, combed down: the pile a light would catch. */
static void build_fur(buddy_avatar_t *a)
{
    /* Only while the texture is made: in PSRAM, not 8 KB of internal RAM for good. */
    int16_t (*acc)[FUR] = scratch_calloc(FUR * FUR, sizeof(int16_t));
    if (!acc) {
        memset(a->fur, 128, FUR * FUR);
        return;
    }
    for (int i = 0; i < 1400; i++) {
        int x = (int)(rnd(a) * FUR), y = (int)(rnd(a) * FUR), len = 4 + (int)(rnd(a) * 8);
        int lean = rnd(a) < 0.5f ? -1 : 1, v = rnd(a) < 0.5f ? -30 : 30;
        for (int k = 0; k < len; k++) {
            acc[(y + k) & (FUR - 1)][(x + lean * (k / 3)) & (FUR - 1)] += (int16_t)(v * (len - k) / len);
        }
    }
    for (int y = 0; y < FUR; y++) {
        for (int x = 0; x < FUR; x++) {
            int v = 128 + acc[y][x];
            a->fur[y][x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
    scratch_free(acc);
}

void buddy_avatar_set_type(buddy_avatar_t *a, int type)
{
    a->type = type >= 0 && type < TYPE_COUNT ? type : 0;
    uint32_t seed = a->rng;
    a->rng = 0x51ed2701u + (uint32_t)a->type * 2654435761u;
    for (int i = 0; i < N; i++) {
        float t = (float)i / N * TAU, r = shape_r(TYPES[a->type].shape, t);
        a->out[i][0] = r * cosf(t);
        a->out[i][1] = r * sinf(t);
        a->tuft[i] = 0;
    }
    /* Uneven tufts: a few long ones among many short, at irregular spacing. */
    for (int i = 0; i < N;) {
        int w = 2 + (int)(rnd(a) * 2);
        float h = 0.45f + 0.6f * rnd(a);
        if (rnd(a) < 0.08f) h = 1.5f;
        for (int k = 0; k < w && i + k < N; k++) {
            float q = (float)(k + 1) / (float)(w + 1);
            a->tuft[i + k] = h * (q < 0.5f ? q * 2 : (1 - q) * 2);
        }
        i += w;
    }
    a->rng = seed;
    build_lut(a);
}

void buddy_avatar_set_motion(buddy_avatar_t *a, buddy_av_motion_t m) { a->motion = m; }
void buddy_avatar_set_skin(buddy_avatar_t *a, buddy_av_skin_t s) { a->skin = s; }
void buddy_avatar_dance(buddy_avatar_t *a, float bpm) { a->bpm = bpm; }
/* Shaken: it jiggles, its eyes roll round for a moment, and a third shake in
 * a few seconds leaves it frowning. */
void buddy_avatar_shake(buddy_avatar_t *a)
{
    if (a->calm) return;
    float side = rnd(a) < 0.5f ? -1 : 1;
    a->tilt_v += side * 5.5f;
    a->squash_v -= 3.0f;
    hop(a, 0.4f, 0.12f);
    a->dizzy = 1.8f;
    a->shake_at[0] = a->shake_at[1];
    a->shake_at[1] = a->shake_at[2];
    a->shake_at[2] = a->t + 1e-3f;
    if (a->shake_at[0] > 0 && a->t - a->shake_at[0] < 5) a->grumpy = 3.5f;
}

void buddy_avatar_set_rolled(buddy_avatar_t *a, float angle) { a->rolled = angle; }

void buddy_avatar_express(buddy_avatar_t *a, buddy_av_expr_t e, float secs)
{
    if (a->calm) return;
    a->expr = e;
    a->expr_left = secs > 0 ? secs : 0;
    if (e == BUDDY_EXPR_SURPRISED || e == BUDDY_EXPR_SCARED) a->squash_v -= 3.2f;   /* a start */
    if (e == BUDDY_EXPR_LOVE || e == BUDDY_EXPR_HAPPY) a->squash_v += 2.0f;
}

void buddy_avatar_set_mood(buddy_avatar_t *a, buddy_av_expr_t mood) { a->mood = mood; }
void buddy_avatar_set_poop(buddy_avatar_t *a, int n) { a->poop = n < 0 ? 0 : n > 3 ? 3 : n; }

buddy_av_expr_t buddy_avatar_expression(const buddy_avatar_t *a)
{
    if (a->calm) return BUDDY_EXPR_NONE;
    return (buddy_av_expr_t)(a->expr_left > 0 ? a->expr : a->mood);
}

/* Against the rim: it squashes, harder the harder it hit. */
void buddy_avatar_set_calm(buddy_avatar_t *a, bool calm)
{
    a->calm = calm;
    if (calm) {
        a->lean_tx = a->lean_ty = 0;
        a->rolled = 0;
    }
}

bool buddy_avatar_move_tables(buddy_avatar_t *a, void *(*fast_alloc)(unsigned bytes), void (*release)(void *p))
{
    uint16_t *lut = fast_alloc(LUT_N * sizeof(uint16_t));
    uint8_t (*fur)[FUR] = fast_alloc(FUR * FUR);
    if (!lut || !fur) {
        if (release) {
            release(lut);
            release(fur);
        }
        return false;
    }
    memcpy(lut, a->lut_base, LUT_N * sizeof(uint16_t));
    memcpy(fur, a->fur, FUR * FUR);
    uint16_t *old_lut = a->lut_base;
    uint8_t (*old_fur)[FUR] = a->fur;
    a->lut_base = lut;
    a->lut = lut + LUT_PAD;
    a->fur = fur;
    if (release) {
        release(old_lut);
        release(old_fur);
    }
    return true;
}

void buddy_avatar_bump(buddy_avatar_t *a, float strength)
{
    if (a->calm) return;
    if (strength > 1) strength = 1;
    a->squash_v -= 4.0f * strength;
    if (strength > 0.6f) a->dizzy = 0.8f;
}

void buddy_avatar_set_lean(buddy_avatar_t *a, float x, float y)
{
    if (a->calm) x = y = 0;
    a->lean_tx = x < -1 ? -1 : x > 1 ? 1 : x;
    a->lean_ty = y < -1 ? -1 : y > 1 ? 1 : y;
}
const char *buddy_avatar_motion_name(int m)
{
    static const char *const NAMES[] = { "Calm", "Bouncy", "Wiggly", "Floaty" };
    return NAMES[m >= 0 && m < BUDDY_MOVE_COUNT ? m : 0];
}
const char *buddy_avatar_skin_name(int s) { return s == BUDDY_SKIN_SMOOTH ? "Smooth" : "Fuzzy"; }

void buddy_avatar_set_color(buddy_avatar_t *a, uint32_t rgb)
{
    a->color = rgb;
    build_lut(a);
}

int buddy_avatar_type_count(void) { return TYPE_COUNT; }
const char *buddy_avatar_type_name(int t) { return TYPES[t >= 0 && t < TYPE_COUNT ? t : 0].name; }
uint32_t buddy_avatar_type_color(int t) { return TYPES[t >= 0 && t < TYPE_COUNT ? t : 0].color; }

/* ---------- rig ---------- */

static float rnd(buddy_avatar_t *a)
{
    uint32_t x = a->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    a->rng = x;
    return (float)(x >> 8) / 16777216.0f;
}

static void spring(float *x, float *v, float target, float k, float damp, float dt)
{
    *v += ((target - *x) * k - *v * damp) * dt;
    *x += *v * dt;
}

static void hop(buddy_avatar_t *a, float len, float height)
{
    if (a->hop_t <= 0) {
        a->hop_t = len;
        a->hop_len = len;
        a->hop_h = height;
        a->squash_v -= 3.5f;
    }
}

void buddy_avatar_poke(buddy_avatar_t *a)
{
    if (a->calm) return;
    a->hop_t = 0;
    hop(a, 0.72f, 0.5f);
    a->spin_v = 0;
    a->spin = TAU;      /* unwinds to 0 as it lands */
}

void buddy_avatar_set_state(buddy_avatar_t *a, buddy_av_state_t s)
{
    if (s != a->state) {
        a->state = s;
        a->state_t = 0;
        a->squash_v += s == BUDDY_AV_SLEEPING ? -1.0f : 2.2f;
    }
}

void buddy_avatar_set_level(buddy_avatar_t *a, float level) { a->level = level; }

static void place_frame(buddy_avatar_t *a);

void buddy_avatar_step(buddy_avatar_t *a, float dt)
{
    if (dt > 0.05f) dt = 0.05f;
    a->t += dt;
    a->state_t += dt;
    if (a->t > 3600) {          /* keep float time precise on long uptimes */
        a->t -= 3600;
        a->blink_at -= 3600; a->look_at -= 3600; a->idle_hop_at -= 3600;
        for (int i = 0; i < 3; i++) a->shake_at[i] -= 3600;
    }
    a->level_s += (a->level - a->level_s) * (a->level > a->level_s ? 0.5f : 0.18f);
    buddy_av_state_t s = a->state;

    if (a->t >= a->look_at) {
        a->look_at = a->t + 0.9f + rnd(a) * 2.6f;
        a->look_tx = (rnd(a) - 0.5f) * 1.5f;
        a->look_ty = (rnd(a) - 0.5f) * 0.7f;
        if (rnd(a) < 0.35f) a->look_tx = a->look_ty = 0;
    }
    float tx = a->look_tx, ty = a->look_ty;
    if (s == BUDDY_AV_LISTENING) { tx = 0; ty = 0.05f; }
    if (s == BUDDY_AV_THINKING) { tx = 0.55f * sinf(a->t * 0.9f); ty = -0.7f; }
    if (s == BUDDY_AV_WORKING) { tx = 0.9f * sinf(a->t * 3.1f); ty = 0.25f; }
    if (s == BUDDY_AV_SLEEPING) { tx = 0; ty = 0.5f; }
    if (a->dizzy > 0) {
        /* Eyes roll round, slowing as it comes to. */
        float d = a->dizzy > 1 ? 1 : a->dizzy, w = a->t * (7 + 5 * d);
        tx = tx * (1 - d) + 0.9f * cosf(w) * d;
        ty = ty * (1 - d) + 0.55f * sinf(w) * d;
        a->dizzy -= dt;
    }
    if (a->grumpy > 0) a->grumpy -= dt;
    if (a->expr_left > 0) {
        a->expr_left -= dt;
        if (a->expr_left <= 0) a->expr = BUDDY_EXPR_NONE;
    }
    if (s == BUDDY_AV_IDLE) {
        switch (buddy_avatar_expression(a)) {
        case BUDDY_EXPR_SAD: tx *= 0.3f; ty = 0.55f; break;
        case BUDDY_EXPR_SLEEPY: ty = 0.35f; break;
        case BUDDY_EXPR_BORED: tx = 0.8f * sinf(a->t * 0.35f); ty = 0.2f; break;
        case BUDDY_EXPR_SCARED: tx = 0.6f * sinf(a->t * 9.0f); ty = -0.1f; break;
        case BUDDY_EXPR_SURPRISED: tx = 0; ty = -0.15f; break;
        default: break;
        }
    }
    /* Tilt: slow, so a hand's tremor never reaches it. */
    a->lean_x += (a->lean_tx - a->lean_x) * (1 - expf(-dt * 3));
    a->lean_y += (a->lean_ty - a->lean_y) * (1 - expf(-dt * 3));
    if (s != BUDDY_AV_SLEEPING) {
        tx += 0.5f * a->lean_x;
        ty += 0.3f * a->lean_y;
    }
    a->look_x += (tx - a->look_x) * (1 - expf(-dt * 11));
    a->look_y += (ty - a->look_y) * (1 - expf(-dt * 11));

    if (a->t >= a->blink_at) {
        a->blink = 1;
        a->blink_at = a->t + 1.8f + rnd(a) * 3.8f;
    }
    a->blink -= dt * 7.5f;
    if (a->blink < 0) a->blink = 0;

    buddy_av_motion_t mv = a->motion;
    if (s == BUDDY_AV_IDLE && a->t >= a->idle_hop_at && a->bpm <= 0 && mv != BUDDY_MOVE_FLOATY && !a->calm) {
        a->idle_hop_at = a->t + (mv == BUDDY_MOVE_BOUNCY ? 1.3f + rnd(a) * 1.6f : 7 + rnd(a) * 9);
        if (mv != BUDDY_MOVE_WIGGLY) hop(a, 0.56f, mv == BUDDY_MOVE_BOUNCY ? 0.3f : 0.17f);
    }
    if (s == BUDDY_AV_WORKING && a->hop_t <= 0 && !a->calm) hop(a, 0.42f, 0.13f);

    float sq_t = 0, tilt_t = 0, turn_t = a->look_x * 0.55f;
    if (s == BUDDY_AV_SLEEPING) { sq_t = -0.06f + 0.035f * sinf(a->t * 1.5f); tilt_t = 0.1f; turn_t = 0; }
    else if (s == BUDDY_AV_LISTENING) { sq_t = 0.03f + 0.14f * a->level_s; }
    else if (s == BUDDY_AV_SPEAKING) { sq_t = 0.1f * a->level_s; tilt_t = 0.05f * sinf(a->t * 4.3f); }
    else if (s == BUDDY_AV_THINKING) { tilt_t = 0.14f * sinf(a->t * 0.9f); }
    else if (mv == BUDDY_MOVE_WIGGLY) { sq_t = 0.03f * sinf(a->t * 5.3f); tilt_t = 0.13f * sinf(a->t * 3.7f); }
    else if (mv == BUDDY_MOVE_BOUNCY) { sq_t = 0.03f * sinf(a->t * 3.4f); tilt_t = 0.04f * sinf(a->t * 1.3f); }
    else { sq_t = 0.016f * sinf(a->t * 2.1f); tilt_t = 0.03f * sinf(a->t * 0.7f); }

    /* Dancing: a bounce on every beat, a sway across two. */
    float sway_t = 0;
    if (a->bpm > 0 && s != BUDDY_AV_SLEEPING) {
        a->beat += dt * a->bpm / 60.0f;
        if (a->beat >= 2) a->beat -= 2;
        float b = a->beat * PI, drive = 0.7f + a->level_s;
        float bounce = fabsf(sinf(b));
        sq_t = (0.05f - 0.13f * bounce * bounce) * drive + 0.06f;
        tilt_t = 0.24f * sinf(b * 0.5f * 2) * drive;
        sway_t = 0.26f * sinf(b) * drive;
        turn_t = 0.6f * sinf(b);
        if (a->hop_t <= 0 && bounce < 0.12f) hop(a, 30.0f / a->bpm, 0.1f + 0.12f * a->level_s);
    }
    a->sway += (sway_t - a->sway) * (1 - expf(-dt * 14));

    spring(&a->squash, &a->squash_v, sq_t, 170, 11, dt);
    spring(&a->tilt, &a->tilt_v, tilt_t + 0.16f * a->lean_x, 90, 11, dt);
    spring(&a->turn, &a->turn_v, turn_t, 110, 15, dt);
    a->shake = s == BUDDY_AV_ERROR && a->state_t < 0.7f ? 0.06f * sinf(a->state_t * 48) * (0.7f - a->state_t) : 0;

    if (a->hop_t > 0) {
        a->hop_t -= dt;
        if (a->hop_t <= 0) {
            a->hop_t = 0;
            a->squash_v -= 4.8f;    /* landing */
        }
    }
    if (a->spin != 0) {
        a->spin -= a->spin * (1 - expf(-dt * 5.5f));
        if (fabsf(a->spin) < 0.01f) a->spin = 0;
    }
    place_frame(a);
}

/* ---------- geometry ---------- */

static void insert_x(buddy_avatar_t *a, int row, float x, float w)
{
    int n = a->nx[row];
    if (n >= MAX_X) return;
    int xi = (int)(x * 16);
    int wi = (int)(w * 8);
    if (wi > 255) wi = 255;
    int i = n;
    while (i > 0 && a->xs[row][i - 1] > xi) {
        a->xs[row][i] = a->xs[row][i - 1];
        a->ws[row][i] = a->ws[row][i - 1];
        i--;
    }
    a->xs[row][i] = (int16_t)xi;
    a->ws[row][i] = (uint8_t)wi;
    a->nx[row] = (uint8_t)(n + 1);
}

enum { SH_HEART, SH_Z, SH_DROP, SH_BLUSH, SH_POOP };

static void add_shape(buddy_avatar_t *a, int kind, float x, float y, float s, uint32_t rgb, float alpha)
{
    if (a->nshapes >= (int)(sizeof(a->shape) / sizeof(a->shape[0])) || alpha <= 0.02f) return;
    a->shape[a->nshapes].kind = (uint8_t)kind;
    a->shape[a->nshapes].x = x;
    a->shape[a->nshapes].y = y;
    a->shape[a->nshapes].s = s;
    a->shape[a->nshapes].color = rgb565((float)(rgb >> 16 & 255), (float)(rgb >> 8 & 255), (float)(rgb & 255));
    a->shape[a->nshapes].alpha = (uint8_t)(fminf(alpha, 1.0f) * 255);
    a->nshapes++;
}

static inline float frac(float x) { return x - floorf(x); }

/* The face's expression (eyes, mouth) and what floats round it. */
static void express_face(buddy_avatar_t *a, float b, float R)
{
    a->eye_happy = false;
    a->nshapes = 0;
    if (a->calm) return;
    /* Messes on the floor beside it, a little steam over them. */
    if (a->state == BUDDY_AV_IDLE || a->state == BUDDY_AV_SLEEPING) {
        static const float SIDE[3] = { 1.0f, -1.0f, 1.3f };
        for (int i = 0; i < a->poop; i++) {
            add_shape(a, SH_POOP, a->cx + SIDE[i] * R, a->cy + 0.62f * R + 0.06f * R * (i == 2), 0.15f * R, 0x8a5a33, 1);
        }
    }
    if (a->state == BUDDY_AV_SLEEPING) {
        /* Asleep: z's drift up and away. */
        for (int i = 0; i < 3; i++) {
            float p = frac(a->t / 2.6f + i / 3.0f);
            add_shape(a, SH_Z, a->cx + 0.5f * R + 0.5f * R * p, a->cy - 0.7f * R - 0.75f * R * p,
                      (0.06f + 0.07f * p) * R, 0xdfe6ff, p < 0.15f ? p / 0.15f : 1 - (p - 0.15f) / 0.85f);
        }
        return;
    }
    if (a->state != BUDDY_AV_IDLE) return;
    float t = a->t;
    switch (buddy_avatar_expression(a)) {
    case BUDDY_EXPR_LOVE:
        for (int i = 0; i < 2; i++) {
            float p = frac(t / 1.5f + i * 0.5f);
            float x = a->cx + (i ? 0.48f : -0.44f) * R + 0.08f * R * sinf(p * 7 + i);
            add_shape(a, SH_HEART, x, a->cy - 1.0f * R - 0.5f * R * p, (0.09f + 0.06f * sinf(p * PI)) * R, 0xff4d6d,
                      p < 0.2f ? p / 0.2f : 1 - (p - 0.2f) / 0.8f);
        }
        /* happy under the hearts */
        __attribute__((fallthrough));
    case BUDDY_EXPR_HAPPY:
        a->eye_happy = true;
        a->mouth_curve = 1.4f;
        a->mouth_w = 0.18f * R;
        add_shape(a, SH_BLUSH, a->eye_l[0] - 0.05f * R, a->eye_l[1] + 0.2f * R, 0.1f * R, 0xff6b8a, 0.55f);
        add_shape(a, SH_BLUSH, a->eye_r[0] + 0.05f * R, a->eye_r[1] + 0.2f * R, 0.1f * R, 0xff6b8a, 0.55f);
        break;
    case BUDDY_EXPR_SURPRISED:
        a->eye_a *= 1.22f;
        a->eye_b = fmaxf(a->eye_b, b * 0.5f) * 1.25f;
        a->mouth_w = 0.08f * R;
        a->mouth_open = 0.075f * R;
        break;
    case BUDDY_EXPR_SCARED:
        a->eye_a *= 1.18f;
        a->eye_b *= 1.22f;
        a->mouth_curve = -0.35f + 0.45f * sinf(t * 24);
        add_shape(a, SH_DROP, a->cx + 0.66f * R, a->cy - 0.5f * R + 0.18f * R * frac(t / 1.1f), 0.07f * R, 0x7cc8ff, 0.95f);
        break;
    case BUDDY_EXPR_SAD:
        a->mouth_curve = -0.85f;
        for (int i = 0; i < 2; i++) {
            float p = frac(t / 1.2f + i * 0.5f);
            const float *e = i ? a->eye_r : a->eye_l;
            add_shape(a, SH_DROP, e[0] + (i ? 0.03f : -0.03f) * R, e[1] + a->eye_b + 0.05f * R + 0.45f * R * p,
                      0.042f * R, 0x7cc8ff, 1 - p);
        }
        break;
    case BUDDY_EXPR_SICK:
        a->eye_b *= 0.55f;
        a->mouth_curve = -0.3f + 0.35f * sinf(t * 6);
        add_shape(a, SH_DROP, a->cx + 0.64f * R, a->cy - 0.45f * R + 0.12f * R * frac(t / 1.6f), 0.065f * R, 0x9be38a, 0.9f);
        break;
    case BUDDY_EXPR_SLEEPY:
        a->eye_b *= 0.4f;
        a->mouth_curve = 0.2f;
        break;
    case BUDDY_EXPR_EATING:
        a->eye_happy = true;
        a->mouth_w = 0.13f * R;
        a->mouth_open = (0.02f + 0.075f * (0.5f + 0.5f * sinf(t * 13))) * R;
        break;
    case BUDDY_EXPR_YAWN:
        a->lid = 1;
        a->mouth_w = 0.1f * R;
        a->mouth_open = 0.15f * R;
        break;
    case BUDDY_EXPR_BORED:
        a->eye_b *= 0.5f;
        a->mouth_curve = 0;
        break;
    default:
        break;
    }
}

static void place_frame(buddy_avatar_t *a)
{
    const type_t *ty = &TYPES[a->type];
    float size = (float)a->size;
    float R = size * 0.32f;
    float q = a->hop_len > 0 ? a->hop_t / a->hop_len : 0;
    float lift = q > 0 ? 4 * q * (1 - q) * a->hop_h : 0;
    float stretch = a->squash + (q > 0 ? 0.1f * sinf(q * PI) : 0);
    a->sy = 1 + stretch;
    a->sx = 1 - stretch * 0.75f;
    a->roll = a->tilt + a->shake + a->spin + a->rolled;
    a->R = R;
    a->cx = size * 0.5f + (a->shake + a->sway + 0.07f * a->lean_x) * R;
    /* The feet stay on the floor as it squashes. */
    a->cy = size * 0.56f - (a->sy - 1) * R - lift * R + 0.04f * a->lean_y * R;
    if (a->motion == BUDDY_MOVE_FLOATY && a->bpm <= 0) {
        a->cy += (-0.1f + 0.09f * sinf(a->t * 1.4f)) * R;
        a->cx += 0.05f * sinf(a->t * 0.8f) * R;
    }

    float cr = cosf(a->roll), sr = sinf(a->roll);
    memset(a->nx, 0, (size_t)a->size);
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    float *px = a->px, *py = a->py;
    /* Fur reaches past the outline and ruffles as the body moves. */
    bool fuzzy = a->skin == BUDDY_SKIN_FUZZY;
    float ruffle = 1 + 0.12f * fabsf(a->squash_v);
    if (ruffle > 1.5f) ruffle = 1.5f;
    for (int i = 0; i < N; i++) {
        float f = fuzzy ? 1 + 0.042f * ruffle * a->tuft[i] * (1 + 0.3f * sinf(a->t * 5 + (float)i * 0.41f)) : 1;
        float ux = a->out[i][0] * f * R * a->sx, uy = a->out[i][1] * f * R * a->sy;
        px[i] = a->cx + ux * cr - uy * sr;
        py[i] = a->cy + ux * sr + uy * cr;
        if (px[i] < minx) minx = px[i];
        if (px[i] > maxx) maxx = px[i];
        if (py[i] < miny) miny = py[i];
        if (py[i] > maxy) maxy = py[i];
    }
    for (int i = 0; i < N; i++) {
        int j = i + 1 == N ? 0 : i + 1;
        float y0 = py[i], y1 = py[j], x0 = px[i], x1 = px[j];
        if (y0 > y1) { float t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t; }
        if (y1 - y0 < 1e-4f) continue;
        float m = (x1 - x0) / (y1 - y0);
        int r0 = (int)ceilf(y0 - 0.5f), r1 = (int)ceilf(y1 - 0.5f);
        if (r0 < 0) r0 = 0;
        if (r1 > a->size) r1 = a->size;
        float w = fabsf(m);
        if (w < 1) w = 1;
        if (fuzzy) w = w * 1.8f + 1.6f;
        if (w > 12) w = 12;
        for (int r = r0; r < r1; r++) insert_x(a, r, x0 + (r + 0.5f - y0) * m, w);
    }
    a->y_first = (int)miny - 1;
    a->y_last = (int)maxy + 2;
    if (a->y_first < 0) a->y_first = 0;
    if (a->y_last >= a->size) a->y_last = a->size - 1;

    /* The face rides the body and slides with the head's turn. */
    float fx = (a->turn * 0.34f + a->look_x * 0.06f) * R * a->sx;
    float fy = (ty->face_y + a->look_y * 0.09f) * R * a->sy;
    float gap = ty->eye_gap * R * a->sx * (1 - 0.14f * fabsf(a->turn));
    float ex = gap, ey = fy;
    a->eye_l[0] = a->cx + (fx - ex) * cr - ey * sr;
    a->eye_l[1] = a->cy + (fx - ex) * sr + ey * cr;
    a->eye_r[0] = a->cx + (fx + ex) * cr - ey * sr;
    a->eye_r[1] = a->cy + (fx + ex) * sr + ey * cr;
    a->eye_a = ty->eye_r * R * a->sx;
    float open = 1 - sinf(a->blink * PI);
    float b = ty->eye_r * R * 1.22f * a->sy;
    a->lid = a->state == BUDDY_AV_SLEEPING ? 1 : 0;
    a->eye_b = b * (open < 0.08f ? 0.08f : open);
    if (a->state == BUDDY_AV_LISTENING) a->eye_b *= 1.08f;
    float my = fy + (ty->eye_r * 1.7f + 0.1f) * R * a->sy;
    a->mouth_x = a->cx + fx * cr - my * sr;
    a->mouth_y = a->cy + fx * sr + my * cr;
    a->mouth_w = 0.15f * R;
    a->mouth_open = a->state == BUDDY_AV_SPEAKING ? 0.03f * R + 0.17f * R * a->level_s : 0;
    a->mouth_curve = a->state == BUDDY_AV_ERROR ? -0.6f : a->state == BUDDY_AV_THINKING ? 0.1f : 1;
    if (a->state == BUDDY_AV_IDLE) {
        if (a->grumpy > 0) a->mouth_curve = -0.7f;
        else if (a->dizzy > 0) a->mouth_curve = -0.15f + 0.3f * sinf(a->t * 13);
    }

    express_face(a, b, R);

    /* The highlight stays upper left however the body turns. */
    a->hi_x = a->cx - 0.36f * R * a->sx;
    a->hi_y = a->cy - 0.44f * R * a->sy;

    int pad = 3;
    float antenna = ty->shape == SHAPE_BOT ? 0.42f * R : 0;
    /* The antenna can point any way while it spins. */
    a->bx0 = (int)(minx - antenna) - pad;
    a->bx1 = (int)(maxx + antenna) + pad + 1;
    a->by0 = (int)(miny - antenna) - pad;
    a->by1 = (int)(maxy + antenna) + pad + 1;
    /* Hearts, z's and drops can be outside the body. */
    for (int i = 0; i < a->nshapes; i++) {
        float r = a->shape[i].s * 1.4f + 2;
        if (a->shape[i].x - r < a->bx0) a->bx0 = (int)(a->shape[i].x - r);
        if (a->shape[i].x + r > a->bx1) a->bx1 = (int)(a->shape[i].x + r) + 1;
        if (a->shape[i].y - 2.2f * r < a->by0) a->by0 = (int)(a->shape[i].y - 2.2f * r);
        if (a->shape[i].y + r > a->by1) a->by1 = (int)(a->shape[i].y + r) + 1;
    }
    if (a->bx0 < 0) a->bx0 = 0;
    if (a->by0 < 0) a->by0 = 0;
    if (a->bx1 >= a->size) a->bx1 = a->size - 1;
    if (a->by1 >= a->size) a->by1 = a->size - 1;
}

/* ---------- drawing ---------- */

/* The highlight's falloff, s^3 for s = SPEC_N steps of 0..1, in 1/2^24 of the
 * light (times the skin's strength at use): the pixel loop's float work was a
 * third of the drawing. */
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define BIG_BSS EXT_RAM_BSS_ATTR   /* PSRAM: internal RAM is short at boot */
#else
#define BIG_BSS
#endif
#define SPEC_N 256
BIG_BSS static int32_t s_spec3[SPEC_N + 2];   /* one over: rounding can just reach it */
static void spec_table(void)
{
    if (s_spec3[SPEC_N]) return;
    for (int i = 0; i <= SPEC_N + 1; i++) {
        float t = (float)(i > SPEC_N ? SPEC_N : i) / SPEC_N;
        s_spec3[i] = (int32_t)lroundf(t * t * t * 16777216.0f);
    }
}

static const uint8_t BAYER[4][4] = { { 0, 4, 1, 5 }, { 6, 2, 7, 3 }, { 1, 5, 0, 4 }, { 7, 3, 6, 2 } };

/* c * cov/256 per channel: the background is black, so that's the blend. */
static inline uint16_t dim565(uint16_t c, int cov)
{
    uint32_t r = (uint32_t)(c >> 11) * (uint32_t)cov >> 8;
    uint32_t g = (uint32_t)(c >> 5 & 63) * (uint32_t)cov >> 8;
    uint32_t b = (uint32_t)(c & 31) * (uint32_t)cov >> 8;
    return (uint16_t)(r << 11 | g << 5 | b);
}

static inline uint16_t mix565(uint16_t a, uint16_t b, int cov)
{
    return (uint16_t)(dim565(a, 256 - cov) + dim565(b, cov));
}

static inline int px_edge(int x, int left, int right)
{
    int p = x * 16 + 8, l = p - left, r = right - p;
    return l < r ? l : r;
}

/* The body's lit surface over one span of a row. */
static void shade_span(const buddy_avatar_t *a, uint16_t *row, int rx0, int x_from, int x_to, int y,
                       const int16_t *xs, const uint8_t *ws, int k)
{
    float inv = 1.0f / a->R;
    float v = ((float)y + 0.5f - a->cy) * inv / a->sy;
    /* Light from the upper left: a planar term and a dome falling off outwards. */
    float base = 0.60f - 0.20f * v - 0.20f * v * v;
    float u0 = ((float)x_from + 0.5f - a->cx) * inv / a->sx, du = inv / a->sx;
    /* L(x) = base - 0.17u - 0.20u^2, by forward differences in 1/2^24 (the
     * LUT index is L >> 16). Finer than that and the steps' rounding builds up
     * along a long span: its far end comes out darker than the same pixel in a
     * short one, a seam where one span splits in two (a star's legs). */
    const float ONE = 16777216.0f;
    int32_t L = (int32_t)lroundf((base - 0.17f * u0 - 0.20f * u0 * u0) * ONE);
    int32_t d1 = (int32_t)lroundf((-0.17f * du - 0.20f * (2 * u0 * du + du * du)) * ONE);
    int32_t d2 = (int32_t)lroundf(-0.40f * du * du * ONE);

    /* Soft specular, only where its circle reaches this row. */
    float hr = 0.62f * a->R, hy = (float)y + 0.5f - a->hi_y;
    float hw2 = hr * hr - hy * hy;
    int hx0 = 1 << 30, hx1 = -1;
    float h_inv = 1 / (hr * hr);
    /* The skin's strength, in 1/256: the highlight adds s^3 * spec. */
    int32_t spec_k = a->skin == BUDDY_SKIN_FUZZY ? 51 : 87;
    if (hw2 > 0) {
        float hw = sqrtf(hw2);
        hx0 = (int)(a->hi_x - hw);
        hx1 = (int)(a->hi_x + hw);
    }
    /* s = 1 - (dx^2 + hy^2) / hr^2 across the row, by forward differences in
     * 1/2^24 as L is (it's quadratic in x): Q at x, dQ to the next pixel. */
    float dx0 = (float)x_from + 0.5f - a->hi_x;
    int32_t Q = (int32_t)lroundf((1 - (dx0 * dx0 + hy * hy) * h_inv) * ONE);
    int32_t dQ = (int32_t)lroundf(-(2 * dx0 + 1) * h_inv * ONE), ddQ = (int32_t)lroundf(-2 * h_inv * ONE);

    int left = xs[k], right = xs[k + 1], wl = ws[k] > 8 ? ws[k] : 8, wr = ws[k + 1] > 8 ? ws[k + 1] : 8;
    /* 128/wl and 128/wr in 1/2^16, for the edges' coverage without a divide. */
    int32_t inv_wl = (128 << 16) / wl, inv_wr = (128 << 16) / wr;
    const uint8_t *by = BAYER[y & 3];
    bool fuzzy = a->skin == BUDDY_SKIN_FUZZY;
    int fur_y = (y - (int)a->cy) & (FUR - 1), fur_x = (int)a->cx;
    const uint8_t *fr = a->fur[fur_y];
    int rim = (int)(0.09f * a->R) * 16 + 16;
    int32_t rim_k = (int32_t)(0.20f * ONE) / rim;
    /* Most of a span is deep inside it: no coverage or rim to work out there. */
    int core0 = (left + rim) / 16 + 2, core1 = (right - rim) / 16 - 2;
    uint16_t *out = row - rx0;
    const uint16_t *lut = a->lut;
    int fur_k = fuzzy ? 78 << 8 : 0;
    int x = x_from;
    /* Jump to the first pixel asked for: the same sum the steps would give. */
    if (x < rx0) {
        int64_t k = rx0 - x;
        L += (int32_t)(k * d1 + k * (k - 1) / 2 * d2);
        d1 += (int32_t)(k * d2);
        Q += (int32_t)(k * dQ + k * (k - 1) / 2 * ddQ);
        dQ += (int32_t)(k * ddQ);
        x = rx0;
    }
    while (x <= x_to) {
        int in_core = x >= core0 && x <= core1;
        int in_spec = x >= hx0 && x <= hx1;
        if (in_core) {
            /* The tight run: to the core's end, or to where the highlight
             * starts or stops. */
            int end = core1 < x_to ? core1 : x_to;
            if (!in_spec && hx0 > x && hx0 - 1 < end) end = hx0 - 1;
            if (in_spec && hx1 < end) end = hx1;
            if (!in_spec) {
                for (; x <= end; x++) {
                    int i = ((L + ((int32_t)fr[(x - fur_x) & (FUR - 1)] - 128) * fur_k) >> 16) + by[x & 3] - 4;
                    L += d1;
                    d1 += d2;
                    Q += dQ;
                    dQ += ddQ;
                    out[x] = lut[i];
                }
            } else {
                for (; x <= end; x++) {
                    int32_t l = L + ((int32_t)fr[(x - fur_x) & (FUR - 1)] - 128) * fur_k;
                    if (Q > 0) l += s_spec3[Q >> 16] * spec_k >> 8;
                    L += d1;
                    d1 += d2;
                    Q += dQ;
                    dQ += ddQ;
                    out[x] = lut[(l >> 16) + by[x & 3] - 4];
                }
            }
            continue;
        }
        int32_t l = L;
        L += d1;
        d1 += d2;
        if (in_spec && Q > 0) l += s_spec3[Q >> 16] * spec_k >> 8;
        Q += dQ;
        dQ += ddQ;
        l += ((int32_t)fr[(x - fur_x) & (FUR - 1)] - 128) * fur_k;
        /* A back light along the edge keeps the outline on black. */
        int de = px_edge(x, left, right);
        if (de < rim) l += (rim - de) * rim_k;
        uint16_t c = lut[(l >> 16) + by[x & 3] - 4];
        /* Coverage at the two edges, in 1/16 px against ramps in 1/8 px. */
        int px16 = x * 16 + 8;
        int dl = px16 - left, dr = right - px16;   /* past a ramp's width it's 0 or full */
        int cl = dl >= wl ? 256 : dl <= -wl ? 0 : (int)((dl * inv_wl) >> 16) + 128;
        int cr = dr >= wr ? 256 : dr <= -wr ? 0 : (int)((dr * inv_wr) >> 16) + 128;
        int cov = cl < cr ? cl : cr;
        if (cov < 256) {
            if (cov > 0) {
                c = dim565(c, cov);
                /* Spans can meet in one pixel: keep the brighter. */
                if (c > out[x]) out[x] = c;
            }
        } else {
            out[x] = c;
        }
        x++;
    }
}

static void disc_row(uint16_t *row, int rx0, int rx1, int y, float cx, float cy, float ra, float rb, uint16_t color)
{
    float dy = ((float)y + 0.5f - cy) / rb;
    /* A fringe on the top and bottom rows as well as the sides. */
    if (dy <= -1.05f || dy >= 1.05f) return;
    float t = 1 - dy * dy;
    float hw = t > 0 ? ra * sqrtf(t) : 0;
    int vcov = 256;
    float edge = (1 - fabsf(dy)) * rb;
    if (edge < 0.5f) vcov = (int)((edge + 0.5f) * 256);
    int x0 = (int)floorf(cx - hw - 1), x1 = (int)ceilf(cx + hw + 1);
    if (x0 < rx0) x0 = rx0;
    if (x1 > rx1) x1 = rx1;
    for (int x = x0; x <= x1; x++) {
        float d = hw - fabsf((float)x + 0.5f - cx);
        int cov = d >= 0.5f ? 256 : d <= -0.5f ? 0 : (int)((d + 0.5f) * 256);
        cov = cov * vcov >> 8;
        if (cov > 0) row[x - rx0] = cov >= 256 ? color : mix565(row[x - rx0], color, cov);
    }
}

/* A shallow curve: closed lids and the mouth. */
static void arc_row(uint16_t *row, int rx0, int rx1, int y, float cx, float cy, float half, float bow, float th, uint16_t color)
{
    /* Most rows are nowhere near it. */
    float fy = (float)y + 0.5f, lo = bow < 0 ? cy + bow : cy, hi = bow < 0 ? cy : cy + bow;
    if (fy < lo - th - 1 || fy > hi + th + 1) return;
    int x0 = (int)(cx - half - th), x1 = (int)(cx + half + th) + 1;
    if (x0 < rx0) x0 = rx0;
    if (x1 > rx1) x1 = rx1;
    for (int x = x0; x <= x1; x++) {
        float u = ((float)x + 0.5f - cx) / half;
        if (u < -1) u = -1;
        if (u > 1) u = 1;
        float cy_x = cy + bow * (1 - u * u);
        float ex = fabsf((float)x + 0.5f - cx) - half;
        float d = fabsf((float)y + 0.5f - cy_x);
        if (ex > 0) d = sqrtf(d * d + ex * ex);
        float e = th - d;
        int cov = e >= 0.5f ? 256 : e <= -0.5f ? 0 : (int)((e + 0.5f) * 256);
        if (cov > 0) row[x - rx0] = mix565(row[x - rx0], color, cov);
    }
}

/* Inside a shape (centre, size s) at a point, for the 2x2 samples below. */
static bool in_shape(int kind, float u, float v, float s)
{
    switch (kind) {
    case SH_HEART: {
        /* (x^2 + y^2 - 1)^3 - x^2 y^3 <= 0, y up. */
        float x = u / s, yy = -v / s * 1.05f + 0.15f;
        float q = x * x + yy * yy - 1;
        return q * q * q - x * x * yy * yy * yy <= 0;
    }
    case SH_DROP: {
        /* A round bottom with a point above it. */
        if (u * u + v * v <= s * s) return true;
        if (v >= 0 || v < -2.1f * s) return false;
        float w = s * (v + 2.1f * s) / (2.1f * s);
        return fabsf(u) <= w * 0.95f;
    }
    case SH_Z: {
        /* Three strokes: top, the diagonal, the bottom. */
        float th = 0.24f * s;
        if (u < -s - th || u > s + th || v < -s - th || v > s + th) return false;
        if (fabsf(v + s) <= th || fabsf(v - s) <= th) return fabsf(u) <= s;
        float d = fabsf(u + v) * 0.7071f;   /* the line from top right to bottom left */
        return d <= th;
    }
    case SH_BLUSH:
        return u * u / (s * s) + v * v / (0.36f * s * s) <= 1;
    case SH_POOP: {
        /* Three soft tiers, smaller up the swirl, and a tip. */
        float e0 = u * u / (s * s) + (v - 0.45f * s) * (v - 0.45f * s) / (0.2f * s * s);
        float e1 = u * u / (0.6f * s * s) + v * v / (0.14f * s * s);
        float e2 = u * u / (0.3f * s * s) + (v + 0.4f * s) * (v + 0.4f * s) / (0.09f * s * s);
        float tip = (u - 0.1f * s) * (u - 0.1f * s) / (0.05f * s * s) + (v + 0.72f * s) * (v + 0.72f * s) / (0.05f * s * s);
        return e0 <= 1 || e1 <= 1 || e2 <= 1 || tip <= 1;
    }
    }
    return false;
}

static void shape_row(uint16_t *row, int rx0, int rx1, int y, int kind, float cx, float cy, float s, uint16_t color,
                      uint8_t alpha)
{
    float top = cy - 2.3f * s - 1, bot = cy + 1.3f * s + 1;
    if (y < top || y > bot) return;
    int x0 = (int)floorf(cx - 1.4f * s - 1), x1 = (int)ceilf(cx + 1.4f * s + 1);
    if (x0 < rx0) x0 = rx0;
    if (x1 > rx1) x1 = rx1;
    for (int x = x0; x <= x1; x++) {
        int n = 0;
        for (int k = 0; k < 4; k++) {
            float u = (float)x + 0.25f + 0.5f * (k & 1) - cx, v = (float)y + 0.25f + 0.5f * (k >> 1) - cy;
            n += in_shape(kind, u, v, s);
        }
        if (!n) continue;
        int cov = n * 64 * alpha / 255;
        if (kind == SH_BLUSH) cov /= 2;   /* a tint over the cheek */
        row[x - rx0] = cov >= 255 ? color : mix565(row[x - rx0], color, cov);
    }
}

static void draw_row(const buddy_avatar_t *a, uint16_t *row, int x0, int x1, int y)
{
    const type_t *ty = &TYPES[a->type];
    memset(row, 0, (size_t)(x1 - x0 + 1) * sizeof(uint16_t));
    int n = y >= 0 && y < a->size ? a->nx[y] : 0;
    for (int k = 0; k + 1 < n; k += 2) {
        int wl = (a->ws[y][k] > 8 ? a->ws[y][k] : 8), wr = (a->ws[y][k + 1] > 8 ? a->ws[y][k + 1] : 8);
        int from = (a->xs[y][k] - wl) / 16 - 1, to = (a->xs[y][k + 1] + wr) / 16 + 1;
        /* Always from the span's own start, so any strip gives identical pixels. */
        if (from < 0) from = 0;
        if (to > x1) to = x1;
        if (from <= to && to >= x0) shade_span(a, row, x0, from, to, y, a->xs[y], a->ws[y], k);
    }
    /* Pale eyes only on a dark body: a recoloured Bot in yellow needs dark ones. */
    bool light = ty->light_ink;
    if (a->color) {
        uint32_t c = a->color;
        light = 0.299f * (c >> 16 & 255) + 0.587f * (c >> 8 & 255) + 0.114f * (c & 255) < 100;
    }
    uint16_t ink = light ? 0xffff : rgb565(18, 16, 26);
    uint16_t shine = light ? rgb565(90, 170, 255) : 0xffff;
    float R = a->R;
    if (ty->shape == SHAPE_BOT) {
        /* Antenna: a stem and a lit ball above the head, turning with it. */
        float sr = sinf(a->roll), cr = cosf(a->roll);
        float top = -0.98f * R * a->sy, tip = top - 0.3f * R;
        float bx = a->cx - tip * sr, by = a->cy + tip * cr;
        float mx = a->cx - top * sr, my = a->cy + top * cr;
        float t = ((float)y + 0.5f - my) / (by - my);
        if (t >= 0 && t <= 1) {
            float sx = mx + (bx - mx) * t;
            disc_row(row, x0, x1, y, sx, (float)y + 0.5f, 0.035f * R, 2, rgb565(120, 132, 150));
        }
        disc_row(row, x0, x1, y, bx, by, 0.1f * R, 0.1f * R, rgb565(255, 90, 80));
    }
    if (a->eye_happy && !a->lid) {
        /* ^^: arcs bowed upward. */
        float th = 0.03f * R + 0.6f;
        arc_row(row, x0, x1, y, a->eye_l[0], a->eye_l[1] + a->eye_a * 0.3f, a->eye_a, -a->eye_a * 0.6f, th, ink);
        arc_row(row, x0, x1, y, a->eye_r[0], a->eye_r[1] + a->eye_a * 0.3f, a->eye_a, -a->eye_a * 0.6f, th, ink);
    } else if (a->lid) {
        float th = 0.022f * R + 0.6f;
        arc_row(row, x0, x1, y, a->eye_l[0], a->eye_l[1], a->eye_a, a->eye_a * 0.5f, th, ink);
        arc_row(row, x0, x1, y, a->eye_r[0], a->eye_r[1], a->eye_a, a->eye_a * 0.5f, th, ink);
    } else {
        disc_row(row, x0, x1, y, a->eye_l[0], a->eye_l[1], a->eye_a, a->eye_b, ink);
        disc_row(row, x0, x1, y, a->eye_r[0], a->eye_r[1], a->eye_a, a->eye_b, ink);
        if (a->eye_b > a->eye_a * 0.5f) {
            float o = a->eye_a * 0.34f, s = a->eye_a * 0.34f, lx = a->look_x * a->eye_a * 0.2f;
            disc_row(row, x0, x1, y, a->eye_l[0] - o + lx, a->eye_l[1] - a->eye_b * 0.36f, s, s, shine);
            disc_row(row, x0, x1, y, a->eye_r[0] - o + lx, a->eye_r[1] - a->eye_b * 0.36f, s, s, shine);
        }
    }
    if (a->mouth_open > 0) {
        disc_row(row, x0, x1, y, a->mouth_x, a->mouth_y, a->mouth_w * 0.85f, a->mouth_open, ink);
    } else if (a->state != BUDDY_AV_SLEEPING) {
        arc_row(row, x0, x1, y, a->mouth_x, a->mouth_y, a->mouth_w, a->mouth_curve * 0.07f * R, 0.02f * R + 0.5f, ink);
    }
    for (int i = 0; i < a->nshapes; i++) shape_row(row, x0, x1, y, a->shape[i].kind, a->shape[i].x, a->shape[i].y,
                                                   a->shape[i].s, a->shape[i].color, a->shape[i].alpha);
}

void buddy_avatar_draw(const buddy_avatar_t *a, uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    for (int y = y0; y <= y1; y++) {
        draw_row(a, dst + (y - y0) * stride_px, x0, x1, y);
    }
}

void buddy_avatar_bbox(const buddy_avatar_t *a, int *x0, int *y0, int *x1, int *y1)
{
    *x0 = a->bx0; *y0 = a->by0; *x1 = a->bx1; *y1 = a->by1;
}

void buddy_avatar_set_size(buddy_avatar_t *a, int size)
{
    a->size = size > MAX_SIZE ? MAX_SIZE : size;
    place_frame(a);
}

buddy_avatar_t *buddy_avatar_create(int size, void *(*alloc)(unsigned bytes), void *(*fast_alloc)(unsigned bytes))
{
    buddy_avatar_t *a = alloc(sizeof(*a));
    if (!a) return NULL;
    memset(a, 0, sizeof(*a));
    a->lut_base = (fast_alloc ? fast_alloc(LUT_N * sizeof(uint16_t)) : NULL);
    a->fur = fast_alloc ? fast_alloc(FUR * FUR) : NULL;
    if (!a->lut_base) a->lut_base = alloc(LUT_N * sizeof(uint16_t));
    if (!a->fur) a->fur = alloc(FUR * FUR);
    a->lut = a->lut_base ? a->lut_base + LUT_PAD : NULL;
    a->xs = alloc(MAX_SIZE * sizeof(*a->xs));
    a->ws = alloc(MAX_SIZE * sizeof(*a->ws));
    a->nx = alloc(MAX_SIZE);
    if (!a->xs || !a->ws || !a->nx || !a->lut_base || !a->fur) return NULL;
    a->size = size > MAX_SIZE ? MAX_SIZE : size;
    a->rng = 0x9e3779b9u;
    a->blink_at = 2;
    a->idle_hop_at = 7;
    spec_table();
    build_fur(a);
    buddy_avatar_set_type(a, 0);
    place_frame(a);
    return a;
}

/*
 * Swipe typing: which word a finger's path across the keys spelled.
 *
 * A word's ideal path runs straight from key centre to key centre through its
 * letters (a doubled letter is one stop: "too" draws as "to"). The finger's
 * path is compared with each word's, SHARK2-style: both are resampled to the
 * same number of points spaced evenly along their length, so point k of one
 * meets point k of the other however fast or unevenly the finger moved. Two
 * distances come of that: where (the points' mean distance apart, in key
 * widths: did the finger go over these keys) and shape (the same after both
 * are centred and scaled to one size: did it make this word's turns, wherever
 * it made them). Less of both and a more common word wins.
 *
 * Comparing every word would be too slow on the watch, so most are turned
 * away first, for the price of a few table lookups: the word's first key must
 * be near where the finger landed, its last near where it lifted, every
 * letter's key near somewhere the finger went, in order, and its ideal path
 * about as long as the finger's. The few dozen left (a few hundred for a
 * long, wandering path) are compared in full, and each comparison stops as
 * soon as the word can no longer beat the third best.
 *
 * All float, never double: the S3's FPU is single precision only.
 */
#include "muse_swipe.h"

#include <math.h>
#include <string.h>

#define N 32            /* points both paths are resampled to */
#define DENSE 96        /* the finger's path for the near-every-key test */

/* Turned away before the full comparison (in key widths). */
#define END_R 1.5f      /* first and last key from where the finger landed and lifted */
#define PASS_R 1.25f    /* every key from the path */
#define LEN_LO 0.55f    /* the finger's path at least this much of the ideal's, */
#define LEN_SLACK 1.0f  /* less this; */
#define LEN_HI 1.6f     /* at most this much, */
#define LEN_PAD 2.0f    /* plus this */

/* The score: frequency against the two distances. */
#define W_FREQ 0.08f    /* a point of Zipf x 10 */
#define W_LOC 3.0f      /* a key width of mean distance */
#define W_SHAPE 3.0f    /* the whole gesture's size of mean distance */
#define W_END 1.0f      /* a key width between the first and last keys and the ends */

/* The working state, static so a decode takes little of the UI task's stack
 * (and only the UI task decodes). */
static struct {
    swipe_pt_t user[N], user_norm[N], dense[DENSE];
    swipe_pt_t stops[MUSE_WORDS_MAXLEN], ideal[N], ideal_norm[N];
    float d_start[26], d_end[26], d_path[26];   /* each letter's key from the landing, lift, path */
    uint8_t near[26][(DENSE + 7) / 8];          /* the dense points near each letter's key */
    uint8_t kk[26][26];                         /* key to key, in 16ths of a key width */
} S;

static inline float dist(swipe_pt_t a, swipe_pt_t b)
{
    float dx = a.x - b.x, dy = a.y - b.y;
    return sqrtf(dx * dx + dy * dy);
}

/* m points evenly along the polyline p[0..n-1]; returns its length. */
static float resample(const swipe_pt_t *p, int n, swipe_pt_t *out, int m)
{
    float len = 0;
    for (int i = 1; i < n; i++) len += dist(p[i - 1], p[i]);
    out[0] = p[0];
    if (n < 2 || len <= 0.0f) {
        for (int k = 1; k < m; k++) out[k] = p[0];
        return 0.0f;
    }
    float step = len / (float)(m - 1), done = 0.0f;   /* path behind p[i-1] */
    int i = 1;
    float seg = dist(p[0], p[1]);
    for (int k = 1; k < m - 1; k++) {
        float at = step * (float)k;
        while (i < n - 1 && done + seg < at) {
            done += seg;
            i++;
            seg = dist(p[i - 1], p[i]);
        }
        float t = seg > 0.0f ? (at - done) / seg : 0.0f;
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        out[k].x = p[i - 1].x + (p[i].x - p[i - 1].x) * t;
        out[k].y = p[i - 1].y + (p[i].y - p[i - 1].y) * t;
    }
    out[m - 1] = p[n - 1];
    return len;
}

/* Centred on its centroid and scaled so its bounding box's longer side is 1:
 * the shape alone. A path that's a point stays at the origin. */
static void normalise(const swipe_pt_t *p, swipe_pt_t *out)
{
    float cx = 0, cy = 0, x0 = p[0].x, x1 = p[0].x, y0 = p[0].y, y1 = p[0].y;
    for (int k = 0; k < N; k++) {
        cx += p[k].x;
        cy += p[k].y;
        x0 = fminf(x0, p[k].x);
        x1 = fmaxf(x1, p[k].x);
        y0 = fminf(y0, p[k].y);
        y1 = fmaxf(y1, p[k].y);
    }
    cx /= N;
    cy /= N;
    float side = fmaxf(x1 - x0, y1 - y0), s = side > 0.0f ? 1.0f / side : 0.0f;
    for (int k = 0; k < N; k++) {
        out[k].x = (p[k].x - cx) * s;
        out[k].y = (p[k].y - cy) * s;
    }
}

/* Squared distance from p to the segment a-b. */
static float seg_dist2(swipe_pt_t p, swipe_pt_t a, swipe_pt_t b)
{
    float vx = b.x - a.x, vy = b.y - a.y, wx = p.x - a.x, wy = p.y - a.y;
    float l2 = vx * vx + vy * vy, t = l2 > 0.0f ? (wx * vx + wy * vy) / l2 : 0.0f;
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    float dx = wx - vx * t, dy = wy - vy * t;
    return dx * dx + dy * dy;
}

int muse_swipe_decode(const swipe_pt_t *path, int n, const swipe_pt_t keys[26], float key_w,
                      char out[MUSE_SWIPE_TOP][MUSE_WORDS_MAXLEN + 1], int *scores)
{
    if (n < 2 || key_w <= 0.0f) return 0;
    const float inv_kw = 1.0f / key_w;

    /* The finger's path: resampled, its shape, and densely for the key test. */
    float user_len = resample(path, n, S.user, N) * inv_kw;
    if (user_len <= 0.0f) return 0;
    normalise(S.user, S.user_norm);
    resample(path, n, S.dense, DENSE);

    /* Per letter, in key widths: its key's distance from the landing, the lift
     * and the path, and which dense points are near it (the in-order test). */
    memset(S.near, 0, sizeof(S.near));
    const float near_r2 = (PASS_R + 0.25f) * key_w * (PASS_R + 0.25f) * key_w;
    for (int c = 0; c < 26; c++) {
        S.d_start[c] = dist(keys[c], path[0]) * inv_kw;
        S.d_end[c] = dist(keys[c], path[n - 1]) * inv_kw;
        float best = 1e18f;
        for (int i = 1; i < n; i++) best = fminf(best, seg_dist2(keys[c], path[i - 1], path[i]));
        S.d_path[c] = sqrtf(best) * inv_kw;
        for (int k = 0; k < DENSE; k++) {
            float dx = keys[c].x - S.dense[k].x, dy = keys[c].y - S.dense[k].y;
            if (dx * dx + dy * dy < near_r2) S.near[c][k >> 3] |= (uint8_t)(1u << (k & 7));
        }
    }
    /* An ideal path's length is a sum of these. */
    for (int a = 0; a < 26; a++)
        for (int b = 0; b < 26; b++) {
            float d = dist(keys[a], keys[b]) * inv_kw * 16.0f + 0.5f;
            S.kk[a][b] = (uint8_t)(d > 255.0f ? 255.0f : d);
        }

    float top_s[MUSE_SWIPE_TOP];
    int found = 0;
    for (int t = 0; t < MUSE_SWIPE_TOP; t++) {
        top_s[t] = -1e9f;
        out[t][0] = '\0';
    }

    for (int len = 2; len <= MUSE_WORDS_MAXLEN; len++) {
        const muse_words_t *set = &MUSE_WORDS[len];
        for (int i = 0; i < set->count; i++) {
            const char *w = set->words + (size_t)i * (size_t)len;
            float prior = W_FREQ * (float)set->freq[i];
            if (prior <= top_s[MUSE_SWIPE_TOP - 1]) break;   /* sorted: none after can win */
            int c0 = w[0] - 'a', cl = w[len - 1] - 'a';
            if (S.d_start[c0] > END_R || S.d_end[cl] > END_R) continue;
            int ilen16 = 0;
            int k = 0;
            for (k = 0; k < len; k++) {
                int c = w[k] - 'a';
                if (S.d_path[c] > PASS_R) break;
                if (k) ilen16 += S.kk[w[k - 1] - 'a'][c];
            }
            if (k < len) continue;
            float ilen = (float)ilen16 * (1.0f / 16.0f);
            if (user_len < ilen * LEN_LO - LEN_SLACK || user_len > ilen * LEN_HI + LEN_PAD) continue;
            /* In order: each key near the path where the last one was, or later. */
            int at = 0;
            for (k = 0; k < len && at < DENSE; k++) {
                const uint8_t *b = S.near[w[k] - 'a'];
                while (at < DENSE && !(b[at >> 3] & (1u << (at & 7)))) at++;
            }
            if (at >= DENSE) continue;

            /* The full comparison, given up as soon as the word can't make
             * the top three: where first (it rules most out), then shape. */
            float bar = top_s[MUSE_SWIPE_TOP - 1];
            float s = prior - W_END * (S.d_start[c0] + S.d_end[cl]);
            if (s <= bar) continue;
            int ns = 0;
            for (k = 0; k < len; k++)
                if (!k || w[k] != w[k - 1]) S.stops[ns++] = keys[w[k] - 'a'];
            resample(S.stops, ns, S.ideal, N);
            const float loc_w = W_LOC * inv_kw / N;
            for (k = 0; k < N && s > bar; k++) s -= loc_w * dist(S.user[k], S.ideal[k]);
            if (s <= bar) continue;
            normalise(S.ideal, S.ideal_norm);
            for (k = 0; k < N && s > bar; k++) s -= (W_SHAPE / N) * dist(S.user_norm[k], S.ideal_norm[k]);
            if (s <= top_s[MUSE_SWIPE_TOP - 1]) continue;
            int pos = 0;
            while (s <= top_s[pos]) pos++;
            for (int j = MUSE_SWIPE_TOP - 1; j > pos; j--) {
                top_s[j] = top_s[j - 1];
                memcpy(out[j], out[j - 1], sizeof(out[j]));
            }
            top_s[pos] = s;
            memcpy(out[pos], w, (size_t)len);
            out[pos][len] = '\0';
            if (found < MUSE_SWIPE_TOP) found++;
        }
    }
    if (scores)
        for (int t = 0; t < found; t++) scores[t] = (int)(top_s[t] * 100.0f);
    return found;
}

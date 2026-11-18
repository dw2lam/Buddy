/*
 * The AirPlay page's cover and spectrum (see muse_np.h).
 *
 * Spectrum: the last 1024 samples (mono, ~23 ms at 44.1 kHz) through a Hann
 * window and an FFT, ~30 times a second on the audio task (well under a
 * millisecond each), into 24 bands spaced evenly in pitch from 60 Hz to
 * 14 kHz. A band narrower than the FFT's bins reads between the two nearest,
 * so the low bars don't move in lockstep.
 *
 * Cover: TJpgDec (LVGL's copy, muse_tjpgd.c) hands over the picture a block
 * at a time, left to right and down; each source pixel adds into the one
 * small pixel it falls in, a few rows of sums at a time, so a 600 px cover
 * comes out at 180 px with no more than ~40 KB on the side.
 */
/* TJpgDec's declarations (muse_tjpgd.c builds it); before anything can
 * include LVGL's config. */
#define LV_USE_TJPGD 1
#include "muse_np.h"

#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "muse_mem.h"
#include "src/libs/tjpgd/tjpgd.h"

/* ======================= spectrum ======================= */

#define FFT_N 1024
#define FFT_LOG 10
#define LO_HZ 60.0f
#define HI_HZ 14000.0f
#define PER_S 30
#define RANGE_DB 30.0f   /* from a dot to the rim */
#define FLOOR_DB -50.0f  /* quieter than this is near silence: not scaled up */

typedef struct {
    float re[FFT_N], im[FFT_N];
    float win[FFT_N];
    float cs[FFT_N / 2], sn[FFT_N / 2];
    int16_t ring[FFT_N];
    int pos, since, rate;
    float band[MUSE_NP_BANDS];
    float ref;   /* dB: the loudest band of late */
} analyser_t;

static analyser_t *s_an;
static volatile uint8_t s_bands[MUSE_NP_BANDS];
static volatile int64_t s_last_us;

static analyser_t *analyser(void)
{
    if (s_an) return s_an;
    analyser_t *a = heap_caps_calloc(1, sizeof(*a), MUSE_BIG_CAPS);
    if (!a) return NULL;
    a->ref = FLOOR_DB;
    for (int i = 0; i < FFT_N; i++) {
        a->win[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (FFT_N - 1));
    }
    for (int i = 0; i < FFT_N / 2; i++) {
        a->cs[i] = cosf(2.0f * (float)M_PI * i / FFT_N);
        a->sn[i] = -sinf(2.0f * (float)M_PI * i / FFT_N);
    }
    s_an = a;
    return a;
}

static void fft(analyser_t *a)
{
    float *re = a->re, *im = a->im;
    for (int i = 1, j = 0; i < FFT_N; i++) {   /* bit-reversed order */
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= FFT_N; len <<= 1) {
        int half = len >> 1, step = FFT_N / len;
        for (int i = 0; i < FFT_N; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = a->cs[k * step], wi = a->sn[k * step];
                int p = i + k, q = p + half;
                float tr = re[q] * wr - im[q] * wi;
                float ti = re[q] * wi + im[q] * wr;
                re[q] = re[p] - tr; im[q] = im[p] - ti;
                re[p] += tr; im[p] += ti;
            }
        }
    }
}

/* Power at a fractional bin, between the two nearest. */
static float power_at(const analyser_t *a, float bin)
{
    int b = (int)bin;
    if (b < 1) b = 1;
    if (b >= FFT_N / 2 - 1) b = FFT_N / 2 - 2;
    float f = bin - b;
    if (f < 0) f = 0;
    float p0 = a->re[b] * a->re[b] + a->im[b] * a->im[b];
    float p1 = a->re[b + 1] * a->re[b + 1] + a->im[b + 1] * a->im[b + 1];
    return p0 + (p1 - p0) * f;
}

static void analyse(analyser_t *a)
{
    for (int i = 0; i < FFT_N; i++) {
        a->re[i] = a->ring[(a->pos + i) % FFT_N] * a->win[i];
        a->im[i] = 0;
    }
    fft(a);
    /* A full-scale sine peaks at 32767 * N / 4 through the window. */
    const float full = 32767.0f * FFT_N / 4;
    const float hz_per_bin = (float)a->rate / FFT_N;
    const float ratio = powf(HI_HZ / LO_HZ, 1.0f / MUSE_NP_BANDS);
    float lo = LO_HZ, db[MUSE_NP_BANDS], peak = -200.0f;
    for (int b = 0; b < MUSE_NP_BANDS; b++) {
        float hi = lo * ratio;
        float b0 = lo / hz_per_bin, b1 = hi / hz_per_bin;
        float p = 0;
        if (b1 - b0 < 2.0f) {
            p = power_at(a, sqrtf(b0 * b1));
        } else {
            for (int k = (int)ceilf(b0); k < (int)b1 && k < FFT_N / 2; k++) {
                float q = a->re[k] * a->re[k] + a->im[k] * a->im[k];
                if (q > p) p = q;
            }
        }
        /* dB below full scale, tilted up 3 dB an octave above 250 Hz (music
         * thins out going up). */
        db[b] = 10.0f * log10f(p / (full * full) + 1e-12f) + 3.0f * log2f(sqrtf(lo * hi) / 250.0f);
        if (db[b] > peak) peak = db[b];
        lo = hi;
    }
    /* Shown against the loudest band of late, which reaches the rim, down
     * to RANGE_DB under it, a dot: quiet songs move as much as loud ones,
     * and a kick stands out from what's around it. The reference follows a
     * louder peak at once and a quieter one over a few seconds. */
    if (peak > a->ref) a->ref = peak;
    else a->ref -= 0.12f;
    if (a->ref < FLOOR_DB) a->ref = FLOOR_DB;
    for (int b = 0; b < MUSE_NP_BANDS; b++) {
        float v = (db[b] - (a->ref - RANGE_DB)) / RANGE_DB;
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        v = v * v;   /* the top of the range gets more of the length */
        float *was = &a->band[b];
        *was = v > *was ? v : *was * 0.80f;   /* up at once, down over ~0.3 s */
        s_bands[b] = (uint8_t)(*was * 255.0f + 0.5f);
    }
}

void muse_np_audio(const int16_t *lr, size_t frames, int rate)
{
    analyser_t *a = analyser();
    if (!a || rate <= 0) return;
    a->rate = rate;
    for (size_t i = 0; i < frames; i++) {
        a->ring[a->pos] = (int16_t)(((int32_t)lr[2 * i] + lr[2 * i + 1]) / 2);
        a->pos = (a->pos + 1) % FFT_N;
    }
    a->since += (int)frames;
    if (a->since >= rate / PER_S) {
        a->since = 0;
        analyse(a);
        s_last_us = (int64_t)xTaskGetTickCount() * portTICK_PERIOD_MS * 1000;
    }
}

void muse_np_bands(uint8_t out[MUSE_NP_BANDS])
{
    int64_t now = (int64_t)xTaskGetTickCount() * portTICK_PERIOD_MS * 1000;
    /* No audio for a while (paused, or the analyser's gone): let them fall. */
    bool quiet = !s_an || now - s_last_us > 150000;
    for (int i = 0; i < MUSE_NP_BANDS; i++) {
        if (quiet) s_bands[i] = (uint8_t)(s_bands[i] * 4 / 5);
        out[i] = s_bands[i];
    }
}

void muse_np_stop(void)
{
    analyser_t *a = s_an;
    s_an = NULL;
    s_last_us = 0;
    if (a) heap_caps_free(a);
}

/* ======================= cover ======================= */

#define ACC_ROWS 20   /* rows of sums in flight: one band of blocks (16 rows) at any scale */

typedef struct {
    const uint8_t *src;
    size_t len, at;
    int sw, sh, dw, dh;
    uint32_t *acc;     /* ACC_ROWS x dw x {r, g, b} */
    uint8_t *cx;       /* source columns in each small column */
    int next;          /* the next small row to finish */
    uint16_t *out;
    uint64_t vr, vg, vb, vw;   /* colour sums weighted by how vivid */
} dec_t;

static size_t in_fn(JDEC *jd, uint8_t *buf, size_t n)
{
    dec_t *d = jd->device;
    if (n > d->len - d->at) n = d->len - d->at;
    if (buf) memcpy(buf, d->src + d->at, n);
    d->at += n;
    return n;
}

/* The last source row in small row dy. */
static int last_row(const dec_t *d, int dy) { return ((dy + 1) * d->sh + d->dh - 1) / d->dh - 1; }

static void finish_row(dec_t *d, int dy)
{
    uint32_t *acc = d->acc + (size_t)(dy % ACC_ROWS) * d->dw * 3;
    int y0 = (dy * d->sh + d->dh - 1) / d->dh, y1 = last_row(d, dy) + 1;
    int rows = y1 - y0;
    uint16_t *o = d->out + (size_t)dy * d->dw;
    for (int x = 0; x < d->dw; x++) {
        int n = rows * d->cx[x];
        if (n <= 0) n = 1;
        int r = acc[3 * x] / n, g = acc[3 * x + 1] / n, b = acc[3 * x + 2] / n;
        o[x] = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
        int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        int w = (mx - mn) * (mx - mn) / 16;   /* the vivid pixels count most */
        d->vr += (uint64_t)r * w; d->vg += (uint64_t)g * w; d->vb += (uint64_t)b * w; d->vw += w;
    }
    memset(acc, 0, (size_t)d->dw * 3 * sizeof(uint32_t));
}

static int out_fn(JDEC *jd, void *bitmap, JRECT *rect)
{
    dec_t *d = jd->device;
    /* Rows above this block's are all in: finish the small rows they make. */
    while (d->next < d->dh && last_row(d, d->next) < rect->top) finish_row(d, d->next++);
    const uint8_t *p = bitmap;
    for (int y = rect->top; y <= rect->bottom; y++) {
        int dy = y * d->dh / d->sh;
        uint32_t *acc = d->acc + (size_t)(dy % ACC_ROWS) * d->dw * 3;
        for (int x = rect->left; x <= rect->right; x++, p += 3) {
            uint32_t *s = acc + 3 * (x * d->dw / d->sw);
            s[0] += p[2]; s[1] += p[1]; s[2] += p[0];   /* LVGL's TJpgDec writes B, G, R */
        }
    }
    return 1;
}

bool muse_np_decode(const uint8_t *jpg, size_t len, int max, muse_np_art_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!jpg || len < 4 || jpg[0] != 0xff || jpg[1] != 0xd8) return false;
    const size_t pool_n = 8192;
    void *pool = heap_caps_malloc(pool_n, MUSE_BIG_CAPS);
    dec_t d = { .src = jpg, .len = len };
    JDEC jd;
    bool ok = false;
    if (!pool) return false;
    if (jd_prepare(&jd, in_fn, pool, pool_n, &d) != JDR_OK) goto done;
    d.sw = jd.width;
    d.sh = jd.height;
    /* Fit in max x max, never enlarged; each small pixel at most 16 x 16
     * source ones, so its sums fit. */
    if (d.sw <= 0 || d.sh <= 0 || d.sw > 16 * max || d.sh > 16 * max) goto done;
    if (d.sw >= d.sh) {
        d.dw = d.sw < max ? d.sw : max;
        d.dh = (d.sh * d.dw + d.sw / 2) / d.sw;
    } else {
        d.dh = d.sh < max ? d.sh : max;
        d.dw = (d.sw * d.dh + d.sh / 2) / d.sh;
    }
    if (d.dw < 1) d.dw = 1;
    if (d.dh < 1) d.dh = 1;
    d.acc = heap_caps_calloc((size_t)ACC_ROWS * d.dw * 3, sizeof(uint32_t), MUSE_BIG_CAPS);
    d.cx = heap_caps_calloc(d.dw, 1, MUSE_BIG_CAPS);
    d.out = heap_caps_malloc((size_t)d.dw * d.dh * 2, MUSE_BIG_CAPS);
    if (!d.acc || !d.cx || !d.out) goto done;
    for (int x = 0; x < d.sw; x++) d.cx[x * d.dw / d.sw]++;
    if (jd_decomp(&jd, out_fn, 0) != JDR_OK) goto done;
    while (d.next < d.dh) finish_row(&d, d.next++);

    out->px = d.out;
    out->w = d.dw;
    out->h = d.dh;
    d.out = NULL;
    if (d.vw > (uint64_t)d.dw * d.dh * 4) {   /* enough colour to tint with */
        int r = d.vr / d.vw, g = d.vg / d.vw, b = d.vb / d.vw;
        int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        if (mx > 0) {   /* as bright as it goes, same hue */
            r = r * 255 / mx; g = g * 255 / mx; b = b * 255 / mx;
            out->tint = (uint32_t)(r << 16 | g << 8 | b);
        }
    }
    ok = true;
done:
    heap_caps_free(d.acc);
    heap_caps_free(d.cx);
    heap_caps_free(d.out);
    heap_caps_free(pool);
    return ok;
}

void muse_np_round(muse_np_art_t *a, int r, uint32_t bg)
{
    if (!a->px || r <= 0) return;
    if (r > a->w / 2) r = a->w / 2;
    if (r > a->h / 2) r = a->h / 2;
    int br = (bg >> 16) & 0xff, bgc = (bg >> 8) & 0xff, bb = bg & 0xff;
    for (int y = 0; y < r; y++) {
        for (int x = 0; x < r; x++) {
            /* How much of this pixel is inside the corner's arc. */
            float dx = r - x - 0.5f, dy = r - y - 0.5f;
            float cover = r - sqrtf(dx * dx + dy * dy) + 0.5f;
            if (cover >= 1) continue;
            if (cover < 0) cover = 0;
            int k = (int)(cover * 256);
            const int xs[4] = { x, a->w - 1 - x, x, a->w - 1 - x };
            const int ys[4] = { y, y, a->h - 1 - y, a->h - 1 - y };
            for (int c = 0; c < 4; c++) {
                uint16_t *p = &a->px[ys[c] * a->w + xs[c]];
                int pr = (*p >> 8) & 0xf8, pg = (*p >> 3) & 0xfc, pb = (*p << 3) & 0xf8;
                pr = (pr * k + br * (256 - k)) >> 8;
                pg = (pg * k + bgc * (256 - k)) >> 8;
                pb = (pb * k + bb * (256 - k)) >> 8;
                *p = (uint16_t)(((pr & 0xf8) << 8) | ((pg & 0xfc) << 3) | (pb >> 3));
            }
        }
    }
}

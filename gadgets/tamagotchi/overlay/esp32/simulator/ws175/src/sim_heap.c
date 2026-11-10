/*
 * The board's heap, metered: two pools (internal SRAM and PSRAM) with the
 * board's sizes, and ESP-IDF's placement rules. Memory itself comes from the
 * Mac; every block is recorded so frees credit the right pool, including
 * blocks freed with plain free() (the firmware mixes them).
 *
 * Sizes, from the board build's ELF (build-muse-waveshare-s3-175-bench):
 *   PSRAM 8 MB - 0x330000 XIP copy of .flash.text/.rodata (CONFIG_SPIRAM_
 *         XIP_FROM_PSRAM) - 0x9DE4 .ext_ram.bss            = 4,874,780 B
 *   internal: DRAM heap from 0x3FCB6B20 (.dram0.heap_start) to 0x3FCF0000,
 *         plus 8 KB of RTC fast memory                     =   242,912 B
 * Radio stacks, Link, Muse's chat session and AirPlay aren't simulated, so
 * once the UI is up (2.5 s after muse_app_run) the simulator sets aside what
 * they hold on the board (sim_heap_calibrate), leaving what the board's logs
 * show free: internal "int=21K/7K" (free / largest block) whatever the
 * screen, and PSRAM 567-628 KB with Maps open (its 12 tile slots and frame
 * take ~1.97 MB), i.e. ~2.85 MB at the calibration point, before the first
 * swipe allocates the avatar's 200 KB still. (The board's "psram=2150K"
 * heartbeats were taken with more open.) --free-int / --free-psram move it.
 * The largest internal block is enforced too: on the board internal RAM is
 * fragmented, and an 8 KB internal stack fails with 21 KB free.
 *
 * Not modelled: the host's 64-bit pointers make LVGL's widgets and lists
 * bigger than on the board's 32-bit CPU, and fragmentation beyond the
 * largest-block cap.
 */
#include <execinfo.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sim.h"
#include "sdkconfig.h"

#define POOL_INT 0
#define POOL_PSRAM 1

typedef struct {
    const char *name;
    size_t total, used, min_free, reserved;
    unsigned fails;
} pool_t;

static pool_t s_pool[2] = {
    { "internal", 242912, 0, 242912, 0, 0 },
    { "PSRAM", 4874780, 0, 4874780, 0, 0 },
};
static size_t s_int_largest_cap;   /* 0: no cap (before calibration) */
static size_t s_int_largest_after = 7 * 1024 + 512;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    void *p;
    uint32_t size;
    uint8_t pool;
} rec_t;

static rec_t *s_tab;
static size_t s_cap, s_n;
#define TOMB ((void *)1)

static size_t slot_of(void *p, size_t cap)
{
    uintptr_t h = (uintptr_t)p;
    h ^= h >> 17;
    h *= 0xed5ad4bbU;
    h ^= h >> 11;
    return h & (cap - 1);
}

static void tab_put(void *p, size_t size, int pool);

static void grow(void)
{
    rec_t *old = s_tab;
    size_t oldcap = s_cap;
    s_cap = s_cap ? s_cap * 2 : (1u << 16);
    s_tab = calloc(s_cap, sizeof(rec_t));
    s_n = 0;
    for (size_t i = 0; i < oldcap; i++) {
        if (old[i].p && old[i].p != TOMB) tab_put(old[i].p, old[i].size, old[i].pool);
    }
    free(old);
}

static void tab_put(void *p, size_t size, int pool)
{
    if ((s_n + 1) * 2 > s_cap) grow();
    size_t i = slot_of(p, s_cap);
    while (s_tab[i].p && s_tab[i].p != TOMB) i = (i + 1) & (s_cap - 1);
    s_tab[i] = (rec_t){ p, (uint32_t)size, (uint8_t)pool };
    s_n++;
}

static rec_t *tab_find(void *p)
{
    if (!s_cap) return NULL;
    size_t i = slot_of(p, s_cap);
    while (s_tab[i].p) {
        if (s_tab[i].p == p) return &s_tab[i];
        i = (i + 1) & (s_cap - 1);
    }
    return NULL;
}

static size_t pool_free(int pool)
{
    pool_t *P = &s_pool[pool];
    size_t used = P->used + P->reserved;
    return used >= P->total ? 0 : P->total - used;
}

static size_t largest(int pool)
{
    size_t f = pool_free(pool);
    if (pool == POOL_INT && s_int_largest_cap && f > s_int_largest_cap) return s_int_largest_cap;
    return f;
}

/* Book `size` in a pool; false if it doesn't fit. Called locked. */
static bool book(int pool, size_t size)
{
    /* Block overhead, as multi_heap's (8 bytes, 4-aligned). */
    size_t need = ((size + 3) & ~(size_t)3) + 8;
    if (need > largest(pool)) return false;
    s_pool[pool].used += need;
    size_t f = pool_free(pool);
    if (f < s_pool[pool].min_free) s_pool[pool].min_free = f;
    return true;
}

static void unbook(int pool, size_t size)
{
    size_t need = ((size + 3) & ~(size_t)3) + 8;
    s_pool[pool].used = s_pool[pool].used > need ? s_pool[pool].used - need : 0;
}

/* Which pools, in order, an allocation with these caps may come from. */
static int pools_for(size_t size, uint32_t caps, bool plain_malloc, int out[2])
{
    if (caps & MALLOC_CAP_SPIRAM) {
        out[0] = POOL_PSRAM;
        return 1;
    }
    if (caps & (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_EXEC | MALLOC_CAP_IRAM_8BIT | MALLOC_CAP_RTCRAM)) {
        out[0] = POOL_INT;
        return 1;
    }
    if (plain_malloc && size > CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) {
        out[0] = POOL_PSRAM;
        out[1] = POOL_INT;
        return 2;
    }
    out[0] = POOL_INT;
    out[1] = POOL_PSRAM;
    return 2;
}

/* MUSE_SIM_HEAPLOG=BYTES: log every allocation at least that big, with its caller. */
static size_t s_log_min = (size_t)-1;

static void log_alloc(size_t size, int pool, void *p)
{
    void *bt[9];
    int n = backtrace(bt, 9);
    char **sym = backtrace_symbols(bt, n);
    fprintf(stderr, "@heap %s %zu %s", pool ? "PSRAM" : "internal", size, p ? "ok" : "FAILED");
    for (int i = 2; i < n; i++) fprintf(stderr, " <- %s", strlen(sym[i]) > 59 ? sym[i] + 59 : sym[i]);
    fputc('\n', stderr);
    free(sym);
}

static void *alloc(size_t size, size_t align, uint32_t caps, bool plain, bool zero)
{
    int pools[2];
    int n = pools_for(size, caps, plain, pools);
    pthread_mutex_lock(&s_lock);
    int pool = -1;
    for (int i = 0; i < n; i++) {
        if (book(pools[i], size)) {
            pool = pools[i];
            break;
        }
    }
    if (pool < 0) {
        s_pool[pools[0]].fails++;
        pthread_mutex_unlock(&s_lock);
        if (size >= 256) {
            fprintf(stderr, "W (%lu) sim_heap: %s: no room for %zu bytes (free %zu, largest %zu)\n",
                    (unsigned long)(sim_uptime_us() / 1000), s_pool[pools[0]].name, size, pool_free(pools[0]),
                    largest(pools[0]));
        }
        return NULL;
    }
    void *p = NULL;
    if (align > 16) {
        if (posix_memalign(&p, align, size ? size : 1)) p = NULL;
        if (p && zero) memset(p, 0, size);
    } else {
        p = zero ? calloc(1, size ? size : 1) : malloc(size ? size : 1);
    }
    if (!p) {
        unbook(pool, size);
        pthread_mutex_unlock(&s_lock);
        return NULL;
    }
    tab_put(p, size, pool);
    pthread_mutex_unlock(&s_lock);
    if (size >= s_log_min) log_alloc(size, pool, p);
    return p;
}

static void release(void *p)
{
    if (!p) return;
    pthread_mutex_lock(&s_lock);
    rec_t *r = tab_find(p);
    if (r) {
        unbook(r->pool, r->size);
        r->p = TOMB;
        s_n--;
    }
    pthread_mutex_unlock(&s_lock);
    free(p);   /* blocks from the Mac's own allocators (strdup in libc...) too */
}

/* ---- ESP-IDF API ---- */

void *heap_caps_malloc(size_t size, uint32_t caps) { return alloc(size, 0, caps, false, false); }
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) { return alloc(n * size, 0, caps, false, true); }
void *heap_caps_aligned_alloc(size_t a, size_t size, uint32_t caps) { return alloc(size, a, caps, false, false); }
void *heap_caps_aligned_calloc(size_t a, size_t n, size_t size, uint32_t caps) { return alloc(n * size, a, caps, false, true); }
void heap_caps_free(void *p) { release(p); }

void *heap_caps_malloc_prefer(size_t size, size_t num, ...)
{
    va_list ap;
    va_start(ap, num);
    void *p = NULL;
    for (size_t i = 0; i < num && !p; i++) p = heap_caps_malloc(size, va_arg(ap, uint32_t));
    va_end(ap);
    return p;
}

static void *re_alloc(void *p, size_t size, uint32_t caps, bool plain)
{
    if (!p) return alloc(size, 0, caps, plain, false);
    if (!size) {
        release(p);
        return NULL;
    }
    pthread_mutex_lock(&s_lock);
    rec_t *r = tab_find(p);
    size_t old = r ? r->size : 0;
    pthread_mutex_unlock(&s_lock);
    if (!r) {
        /* Not ours (the Mac's libc made it): keep it the Mac's. */
        return realloc(p, size);
    }
    void *q = alloc(size, 0, caps, plain, false);
    if (!q) return NULL;
    memcpy(q, p, old < size ? old : size);
    release(p);
    return q;
}

void *heap_caps_realloc(void *p, size_t size, uint32_t caps) { return re_alloc(p, size, caps, false); }

static int pool_of_caps(uint32_t caps)
{
    return caps & MALLOC_CAP_SPIRAM ? POOL_PSRAM : caps & (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) ? POOL_INT : -1;
}

size_t heap_caps_get_total_size(uint32_t caps)
{
    int p = pool_of_caps(caps);
    return p < 0 ? s_pool[0].total + s_pool[1].total : s_pool[p].total;
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    pthread_mutex_lock(&s_lock);
    int p = pool_of_caps(caps);
    size_t f = p < 0 ? pool_free(0) + pool_free(1) : pool_free(p);
    pthread_mutex_unlock(&s_lock);
    return f;
}

size_t heap_caps_get_minimum_free_size(uint32_t caps)
{
    int p = pool_of_caps(caps);
    return p < 0 ? s_pool[0].min_free + s_pool[1].min_free : s_pool[p].min_free;
}

size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    pthread_mutex_lock(&s_lock);
    int p = pool_of_caps(caps);
    size_t f = p < 0 ? (largest(1) > largest(0) ? largest(1) : largest(0)) : largest(p);
    pthread_mutex_unlock(&s_lock);
    return f;
}

void heap_caps_get_info(multi_heap_info_t *info, uint32_t caps)
{
    memset(info, 0, sizeof(*info));
    info->total_free_bytes = heap_caps_get_free_size(caps);
    info->largest_free_block = heap_caps_get_largest_free_block(caps);
    info->minimum_free_bytes = heap_caps_get_minimum_free_size(caps);
    info->total_allocated_bytes = heap_caps_get_total_size(caps) - info->total_free_bytes;
}

void heap_caps_print_heap_info(uint32_t caps)
{
    printf("free %zu largest %zu min %zu\n", heap_caps_get_free_size(caps), heap_caps_get_largest_free_block(caps),
           heap_caps_get_minimum_free_size(caps));
}

int heap_caps_check_integrity_all(int print_errors)
{
    (void)print_errors;
    return 1;
}

size_t esp_get_free_heap_size(void) { return heap_caps_get_free_size(MALLOC_CAP_8BIT); }
size_t esp_get_free_internal_heap_size(void) { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL); }
size_t esp_get_minimum_free_heap_size(void) { return heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT); }

int sim_heap_is_psram(const void *p)
{
    pthread_mutex_lock(&s_lock);
    rec_t *r = tab_find((void *)p);
    int v = r && r->pool == POOL_PSRAM;
    pthread_mutex_unlock(&s_lock);
    return v;
}

/* ---- the C library, as the firmware's prefix routes it ---- */

void *sim_malloc(size_t n) { return alloc(n, 0, MALLOC_CAP_DEFAULT, true, false); }
void *sim_calloc(size_t n, size_t m) { return alloc(n * m, 0, MALLOC_CAP_DEFAULT, true, true); }
void *sim_realloc(void *p, size_t n) { return re_alloc(p, n, MALLOC_CAP_DEFAULT, true); }
void sim_free(void *p) { release(p); }

char *sim_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = sim_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

char *sim_strndup(const char *s, size_t n)
{
    size_t l = strnlen(s, n);
    char *d = sim_malloc(l + 1);
    if (d) {
        memcpy(d, s, l);
        d[l] = '\0';
    }
    return d;
}

/* ---- LVGL's allocator (muse_lv_mem.c, compiled with heap_caps_* renamed) ----
 *
 * LVGL's widgets, styles, lists and timers are full of pointers: on the Mac
 * they're up to twice the size they are on the S3. Small LVGL blocks are
 * booked at 32-bit size (MUSE_SIM_LV_SCALE, default 0.62 of the 64-bit size,
 * for blocks under 512 bytes; image and text buffers above that are booked
 * as they are). sim.status shows how much that is. */
static double s_lv_scale = 0.62;
static size_t s_lv_small_bytes, s_lv_small_n;

static size_t lv_booked(size_t size)
{
    return size < 512 ? (size_t)(size * s_lv_scale) : size;
}

void *sim_lv_malloc(size_t size, uint32_t caps)
{
    void *p = alloc(lv_booked(size) ? lv_booked(size) : 1, 0, caps, false, false);
    if (!p || lv_booked(size) == size) return p;
    /* Booked small, but the Mac needs the full size. */
    pthread_mutex_lock(&s_lock);
    rec_t *r = tab_find(p);
    size_t booked = r->size;
    r->p = TOMB;
    s_n--;
    pthread_mutex_unlock(&s_lock);
    void *q = realloc(p, size);
    if (!q) {
        free(p);
        pthread_mutex_lock(&s_lock);
        unbook(r->pool, booked);
        pthread_mutex_unlock(&s_lock);
        return NULL;
    }
    pthread_mutex_lock(&s_lock);
    tab_put(q, booked, r->pool);
    s_lv_small_bytes += size;
    s_lv_small_n++;
    pthread_mutex_unlock(&s_lock);
    return q;
}

void *sim_lv_realloc(void *p, size_t size, uint32_t caps)
{
    if (!p) return sim_lv_malloc(size, caps);
    pthread_mutex_lock(&s_lock);
    rec_t *r = tab_find(p);
    size_t old_booked = r ? r->size : 0;
    int pool = r ? r->pool : POOL_PSRAM;
    pthread_mutex_unlock(&s_lock);
    if (!r) return realloc(p, size);
    size_t want = lv_booked(size);
    pthread_mutex_lock(&s_lock);
    unbook(pool, old_booked);
    bool ok = book(pool, want);
    if (!ok) {
        book(pool, old_booked);
        s_pool[pool].fails++;
        pthread_mutex_unlock(&s_lock);
        return NULL;
    }
    r->p = TOMB;
    s_n--;
    pthread_mutex_unlock(&s_lock);
    void *q = realloc(p, size);
    pthread_mutex_lock(&s_lock);
    if (q) {
        tab_put(q, want, pool);
    } else {
        unbook(pool, want);
    }
    pthread_mutex_unlock(&s_lock);
    return q;
}

void sim_lv_free(void *p)
{
    release(p);
}

/* ---- the simulator's own bookings ---- */

typedef struct {
    int pool;
    size_t bytes;
} charge_t;

void *sim_heap_charge(size_t bytes, uint32_t caps, const char *what)
{
    (void)what;
    int pools[2];
    pools_for(bytes, caps, false, pools);
    int pool = pools[0];
    pthread_mutex_lock(&s_lock);
    bool ok = book(pool, bytes);
    if (!ok) s_pool[pool].fails++;
    pthread_mutex_unlock(&s_lock);
    if (!ok) return NULL;
    charge_t *c = malloc(sizeof(*c));   /* the Mac's malloc, not metered */
    c->pool = pool;
    c->bytes = bytes;
    return c;
}

void sim_heap_uncharge(void *charge)
{
    charge_t *c = charge;
    if (!c) return;
    pthread_mutex_lock(&s_lock);
    unbook(c->pool, c->bytes);
    pthread_mutex_unlock(&s_lock);
    free(c);
}

void sim_heap_configure(size_t int_total, size_t psram_total, size_t int_largest)
{
    const char *l = getenv("MUSE_SIM_HEAPLOG");
    if (l) s_log_min = (size_t)atol(l);
    const char *k = getenv("MUSE_SIM_LV_SCALE");
    if (k) s_lv_scale = atof(k);
    pthread_mutex_lock(&s_lock);
    if (int_total) s_pool[POOL_INT].total = s_pool[POOL_INT].min_free = int_total;
    if (psram_total) s_pool[POOL_PSRAM].total = s_pool[POOL_PSRAM].min_free = psram_total;
    if (int_largest) s_int_largest_after = int_largest;
    pthread_mutex_unlock(&s_lock);
}

void sim_heap_set_largest(size_t int_largest)
{
    pthread_mutex_lock(&s_lock);
    s_int_largest_after = int_largest;
    if (s_int_largest_cap) s_int_largest_cap = int_largest;
    pthread_mutex_unlock(&s_lock);
}

void sim_heap_calibrate(size_t int_free_target, size_t psram_free_target)
{
    pthread_mutex_lock(&s_lock);
    size_t targets[2] = { int_free_target, psram_free_target };
    for (int p = 0; p < 2; p++) {
        s_pool[p].reserved = 0;
        size_t f = pool_free(p);
        if (f > targets[p]) {
            s_pool[p].reserved = f - targets[p];
        } else {
            ESP_LOGW("sim_heap", "%s: only %zu free before setting aside the radios' share (board has %zu)",
                     s_pool[p].name, f, targets[p]);
        }
        s_pool[p].min_free = pool_free(p);
    }
    s_int_largest_cap = s_int_largest_after;
    g_sim.heap_calibrated = true;
    ESP_LOGI("sim_heap", "set aside %zu KB internal, %zu KB PSRAM for what isn't simulated (Wi-Fi, BLE, Link, "
             "Muse chat, AirPlay): free now %zu KB / %zu KB, largest internal block %zu",
             s_pool[0].reserved / 1024, s_pool[1].reserved / 1024, pool_free(0) / 1024, pool_free(1) / 1024,
             largest(0));
    pthread_mutex_unlock(&s_lock);
}

void sim_heap_stats(sim_heap_stats_t *o)
{
    pthread_mutex_lock(&s_lock);
    o->int_total = s_pool[0].total;
    o->int_free = pool_free(0);
    o->int_min = s_pool[0].min_free;
    o->int_largest = largest(0);
    o->psram_total = s_pool[1].total;
    o->psram_free = pool_free(1);
    o->psram_min = s_pool[1].min_free;
    o->psram_largest = largest(1);
    o->reserved_int = s_pool[0].reserved;
    o->reserved_psram = s_pool[1].reserved;
    o->fails_int = s_pool[0].fails;
    o->fails_psram = s_pool[1].fails;
    o->lv_small_bytes = s_lv_small_bytes;
    o->lv_small_n = s_lv_small_n;
    pthread_mutex_unlock(&s_lock);
}

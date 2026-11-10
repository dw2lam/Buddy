/*
 * Offline A* router over .rpk packs (see include/buddy_route.h and
 * scripts/gen_route_pack.py for the file layout). Plain C, stdio only, so the
 * same file builds for ESP-IDF and for the host test.
 */
#include "buddy_route.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK BUDDY_ROUTE_BLOCK
#define HDR_SIZE 128
#define SCRATCH_PTS 1024            /* edges carry at most 1000 points */
#define NBUCKET 64
#define START_IDX 0xFFFFFFu
#define CLOSED 0xFFFFFFFFu
#define INF 0xFFFFFFFFu
#define M_PER_E5 1.1119493f         /* metres per 1e-5 degree of latitude */
#define DEG2RAD 0.017453292519943295
#define DEFAULT_MAX_EXP 200000u
#define FRAC_ONE 65535u

#define ARC_OUT 0x20
#define ARC_IN 0x40
#define ARC_RBT 0x80
#define EDGE_FWD 1
#define EDGE_BWD 2
#define EDGE_RBT 4
#define EDGE_INFRA 8
#define VID_MASK 0xFFFFFFu          /* search key = vertex id | (incoming arc + 1) << 24 at a via vertex */
#define RESTR_REC 8
#define UTURN_PEN_TIME 600u         /* U-turn back to the vertex just left: 60 s (car, 0.1 s units) */
#define UTURN_PEN_DIST 100u         /* ... 100 m (foot, bike) */

typedef struct {
    uint32_t id, g, parent, hpos;   /* id = search key (VID_MASK bits = vertex id, top 8 bits = tag);
                                       parent = node index | arc index (at the parent) << 24 */
} node_t;

typedef struct {
    uint32_t f, n;
} hent_t;

struct buddy_route {
    FILE *f;
    uint8_t mode, unit;
    float h_scale, speed;
    uint32_t g0, gblocks, nverts, nedges, edges_off, edges_len, strings_off, strings_len;
    uint32_t grid_off, grid_list_off;
    int32_t glat0, glon0;
    uint16_t gdlat, gdlon, grows, gcols;
    uint32_t file_size;
    float reach_base, reach_growth, reach_mul, reach_add;
    float reach2[256];              /* pruning radius per reach code, squared metres (+inf = never) */
    uint32_t restr_off, restr_count;    /* v2: turn restriction records (0 = none) */
    /* block cache */
    uint16_t ncache, nused;
    int16_t last;
    uint8_t *cdata;
    uint32_t *cblk, *cstamp;
    int16_t *cnext;
    int16_t chead[NBUCKET];
    uint32_t tick, reads, hits;
    bool ioerr, fmterr;
    buddy_route_pt_t *scratch;
    /* search */
    node_t *nodes;
    uint32_t *hash;
    hent_t *heap;
    uint32_t max_nodes, hsize, nnodes, nheap;
};

typedef struct {
    int32_t lat, lon;
    const uint8_t *arcs;
    uint8_t narcs, reach;
} vtx_t;

typedef struct {
    uint32_t off, a, b, name, ref;
    uint16_t len, w, npts;
    uint8_t cls, flags;
    int32_t lat0, lon0;
} edge_t;

static inline uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline size_t align8(size_t x) { return (x + 7) & ~(size_t)7; }

/* ------------------------------------------------------------------ block cache */

static const uint8_t *blk(buddy_route_t *r, uint32_t b)
{
    int16_t s = r->last;
    if (s >= 0 && r->cblk[s] == b) {
        r->hits++;
        r->cstamp[s] = ++r->tick;
        return r->cdata + (size_t)s * BLOCK;
    }
    uint32_t hb = (b * 2654435761u) >> 26;
    for (s = r->chead[hb]; s >= 0; s = r->cnext[s]) {
        if (r->cblk[s] == b) {
            r->hits++;
            r->cstamp[s] = ++r->tick;
            r->last = s;
            return r->cdata + (size_t)s * BLOCK;
        }
    }
    if (r->nused < r->ncache) {
        s = (int16_t)r->nused++;
    } else {                                    /* evict the least recently used */
        uint32_t best = UINT32_MAX;
        s = 0;
        for (int16_t i = 0; i < (int16_t)r->ncache; i++) {
            if (r->cstamp[i] < best) {
                best = r->cstamp[i];
                s = i;
            }
        }
        uint32_t ob = (r->cblk[s] * 2654435761u) >> 26;
        int16_t *pp = &r->chead[ob];
        while (*pp >= 0 && *pp != s) pp = &r->cnext[*pp];
        if (*pp == s) *pp = r->cnext[s];
    }
    uint8_t *d = r->cdata + (size_t)s * BLOCK;
    size_t n = 0;
    if (fseek(r->f, (long)b * BLOCK, SEEK_SET) == 0) n = fread(d, 1, BLOCK, r->f);
    if (n < BLOCK) {
        if (n == 0 && (uint64_t)b * BLOCK < r->file_size) r->ioerr = true;
        memset(d + n, 0, BLOCK - n);
    }
    r->cblk[s] = b;
    r->cnext[s] = r->chead[hb];
    r->chead[hb] = s;
    r->cstamp[s] = ++r->tick;
    r->last = s;
    r->reads++;
    return d;
}

static bool rd(buddy_route_t *r, uint32_t off, void *dst, uint32_t n)
{
    uint8_t *d = dst;
    while (n) {
        uint32_t o = off & (BLOCK - 1), k = BLOCK - o;
        if (k > n) k = n;
        memcpy(d, blk(r, off / BLOCK) + o, k);
        d += k;
        off += k;
        n -= k;
    }
    return !r->ioerr;
}

/* ------------------------------------------------------------------ pack records */

static bool vertex(buddy_route_t *r, uint32_t id, vtx_t *v)
{
    uint32_t k = id >> 8, slot = id & 255;
    if (k >= r->gblocks) return false;
    const uint8_t *B = blk(r, r->g0 + k);
    uint32_t nv = u16(B);
    if (slot >= nv) return false;
    const uint8_t *V = B + 8 + 12 * slot;
    v->lat = (int32_t)u32(V);
    v->lon = (int32_t)u32(V + 4);
    uint32_t first = u16(V + 8);
    v->narcs = V[10];
    v->reach = V[11];
    if (8 + 12 * nv + 16 * (first + v->narcs) > BLOCK) return false;
    v->arcs = B + 8 + 12 * nv + 16 * first;
    return true;
}

#define ARC_T(a) (u32(a) & 0xFFFFFFu)
#define ARC_REACH(a) ((a)[3])         /* reach code of the target vertex */
#define ARC_E(a) (u32((a) + 4) & ~3u)   /* edge offsets are 4-byte aligned */
#define ARC_RESTR(a) ((a)[4] & 1u)     /* v2: arriving at the target over this arc is restricted */
#define ARC_W(a) u16((a) + 8)
#define ARC_DLAT(a) ((int16_t)u16((a) + 10))
#define ARC_DLON(a) ((int16_t)u16((a) + 12))
#define ARC_INFO(a) ((a)[14])
#define ARC_BRG(a) ((a)[15])

static bool edge_hdr(buddy_route_t *r, uint32_t off, edge_t *e)
{
    uint8_t h[32];
    if (off < r->edges_off || off + 32 > r->edges_off + r->edges_len || !rd(r, off, h, 32)) return false;
    e->off = off;
    e->a = u32(h);
    e->b = u32(h + 4);
    e->name = u32(h + 8);
    e->ref = u32(h + 12);
    e->len = u16(h + 16);
    e->w = u16(h + 18);
    e->cls = h[20];
    e->flags = h[21];
    e->npts = u16(h + 22);
    e->lat0 = (int32_t)u32(h + 24);
    e->lon0 = (int32_t)u32(h + 28);
    return e->npts >= 2 && e->npts <= SCRATCH_PTS;
}

/* Decodes the polyline into r->scratch. */
static bool edge_pts(buddy_route_t *r, const edge_t *e)
{
    buddy_route_pt_t *p = r->scratch;
    p[0].lat = e->lat0;
    p[0].lon = e->lon0;
    uint8_t buf[256];
    uint32_t off = e->off + 32, i = 1;
    while (i < e->npts) {
        uint32_t k = e->npts - i;
        if (k > 64) k = 64;
        if (!rd(r, off, buf, 4 * k)) return false;
        for (uint32_t j = 0; j < k; j++, i++) {
            p[i].lat = p[i - 1].lat + (int16_t)u16(buf + 4 * j);
            p[i].lon = p[i - 1].lon + (int16_t)u16(buf + 4 * j + 2);
        }
        off += 4 * k;
    }
    return true;
}

static void read_str(buddy_route_t *r, uint32_t off, char *dst, size_t n)
{
    dst[0] = 0;
    if (off == 0xFFFFFFFFu || off >= r->strings_len || n == 0) return;
    uint32_t len = r->strings_len - off;
    if (len > n - 1) len = (uint32_t)(n - 1);
    rd(r, r->strings_off + off, dst, len);
    dst[len] = 0;
    /* cut on a UTF-8 boundary if the name was longer than the buffer */
    size_t l = strlen(dst);
    if (l == n - 1) {
        while (l > 0 && ((uint8_t)dst[l - 1] & 0xC0) == 0x80) l--;
        if (l > 0 && ((uint8_t)dst[l - 1] & 0xC0) == 0xC0) l--;
        dst[l] = 0;
    }
}

/* ------------------------------------------------------------------ open / close */

static size_t fixed_size(uint16_t cache_blocks)
{
    return align8(sizeof(buddy_route_t)) + align8(SCRATCH_PTS * sizeof(buddy_route_pt_t)) +
           (size_t)cache_blocks * BLOCK + align8((size_t)cache_blocks * 10);
}

static uint32_t hash_size(uint32_t n) { return n + n / 3 + 1; }

size_t buddy_route_mem_size(uint16_t cache_blocks, uint32_t max_nodes)
{
    return fixed_size(cache_blocks) + align8((size_t)hash_size(max_nodes) * 4) + (size_t)max_nodes * 24 + 16;
}

int buddy_route_open(buddy_route_t **out, const char *path, void *mem, size_t mem_size, uint16_t cache_blocks)
{
    if (!out || !path || !mem || cache_blocks < 4 || cache_blocks > 4096) return BUDDY_ROUTE_ERR_ARG;
    *out = NULL;
    size_t fixed = fixed_size(cache_blocks);
    if (mem_size < fixed + 1024 * 30) return BUDDY_ROUTE_ERR_NOMEM;
    uint8_t *m = (uint8_t *)(((uintptr_t)mem + 7) & ~(uintptr_t)7);
    size_t avail = mem_size - (size_t)(m - (uint8_t *)mem);
    buddy_route_t *r = (buddy_route_t *)m;
    memset(r, 0, sizeof(*r));
    m += align8(sizeof(*r));
    r->scratch = (buddy_route_pt_t *)m;
    m += align8(SCRATCH_PTS * sizeof(buddy_route_pt_t));
    r->cdata = m;
    m += (size_t)cache_blocks * BLOCK;
    r->cblk = (uint32_t *)m;
    r->cstamp = r->cblk + cache_blocks;
    r->cnext = (int16_t *)(r->cstamp + cache_blocks);
    m += align8((size_t)cache_blocks * 10);
    r->ncache = cache_blocks;
    r->last = -1;
    for (int i = 0; i < NBUCKET; i++) r->chead[i] = -1;

    size_t rest = avail - fixed;
    uint32_t n = (uint32_t)(rest * 3 / 88);
    while (n > 1000 && buddy_route_mem_size(cache_blocks, n) > avail) n -= n / 64 + 1;
    r->max_nodes = n > START_IDX - 1 ? START_IDX - 1 : n;
    r->hsize = hash_size(r->max_nodes);
    r->hash = (uint32_t *)m;
    m += align8((size_t)r->hsize * 4);
    r->nodes = (node_t *)m;
    m += (size_t)r->max_nodes * sizeof(node_t);
    r->heap = (hent_t *)m;

    r->f = fopen(path, "rb");
    if (!r->f) return BUDDY_ROUTE_ERR_IO;
    uint8_t h[HDR_SIZE];
    if (fread(h, 1, HDR_SIZE, r->f) != HDR_SIZE) {
        fclose(r->f);
        return BUDDY_ROUTE_ERR_IO;
    }
    uint16_t version = u16(h + 4);
    if (memcmp(h, "BRPK", 4) || (version != 1 && version != 2) || u16(h + 6) != HDR_SIZE || h[9] != 12) {
        fclose(r->f);
        return BUDDY_ROUTE_ERR_FORMAT;
    }
    r->mode = h[8];
    r->unit = h[10];
    memcpy(&r->h_scale, h + 12, 4);
    memcpy(&r->speed, h + 16, 4);
    r->g0 = u32(h + 20);
    r->gblocks = u32(h + 24);
    r->nverts = u32(h + 28);
    r->nedges = u32(h + 32);
    r->edges_off = u32(h + 36);
    r->edges_len = u32(h + 40);
    r->strings_off = u32(h + 44);
    r->strings_len = u32(h + 48);
    r->grid_off = u32(h + 52);
    r->grid_list_off = u32(h + 56);
    r->glat0 = (int32_t)u32(h + 60);
    r->glon0 = (int32_t)u32(h + 64);
    r->gdlat = u16(h + 68);
    r->gdlon = u16(h + 70);
    r->grows = u16(h + 72);
    r->gcols = u16(h + 74);
    memcpy(&r->reach_base, h + 76, 4);
    memcpy(&r->reach_growth, h + 80, 4);
    r->file_size = u32(h + 92);
    memcpy(&r->reach_mul, h + 96, 4);
    memcpy(&r->reach_add, h + 100, 4);
    if (version >= 2) {
        r->restr_off = u32(h + 104);
        r->restr_count = u32(h + 108);
    }
    if (!r->gdlat || !r->gdlon || r->speed < 0 || !(r->h_scale > 0) ||
        (r->restr_count && (r->restr_off < r->edges_off ||
                            (uint64_t)r->restr_off + (uint64_t)r->restr_count * RESTR_REC > r->file_size))) {
        fclose(r->f);
        return BUDDY_ROUTE_ERR_FORMAT;
    }
    *out = r;
    return BUDDY_ROUTE_OK;
}

void buddy_route_close(buddy_route_t *r)
{
    if (r && r->f) {
        fclose(r->f);
        r->f = NULL;
    }
}

buddy_route_mode_t buddy_route_mode(const buddy_route_t *r) { return (buddy_route_mode_t)r->mode; }
uint32_t buddy_route_max_nodes(const buddy_route_t *r) { return r->max_nodes; }

void buddy_route_io_stats(const buddy_route_t *r, uint32_t *reads, uint32_t *hits)
{
    if (reads) *reads = r->reads;
    if (hits) *hits = r->hits;
}

/* ------------------------------------------------------------------ snapping */

static bool is_fast_class(uint8_t c) { return c == 0 || c == 1 || c == 9 || c == 10; }

typedef struct {
    float qlat, qlon, kx;
    float best_eff;
    buddy_route_pos_t *out;
} snapq_t;

static bool snap_edge(buddy_route_t *r, uint32_t eoff, snapq_t *q)
{
    edge_t e;
    if (!edge_hdr(r, eoff, &e) || !edge_pts(r, &e)) return false;
    const buddy_route_pt_t *p = r->scratch;
    float pen = (r->mode == BUDDY_ROUTE_CAR && is_fast_class(e.cls)) ? 25.f : 0.f;
    if (pen >= q->best_eff) return true;
    float total = 0, bd = 1e30f, balong = 0, bx = 0, by = 0;
    float ax = (p[0].lon - q->qlon) * q->kx, ay = (p[0].lat - q->qlat) * M_PER_E5;
    for (uint32_t i = 1; i < e.npts; i++) {
        float cx = (p[i].lon - q->qlon) * q->kx, cy = (p[i].lat - q->qlat) * M_PER_E5;
        float dx = cx - ax, dy = cy - ay, l2 = dx * dx + dy * dy;
        float t = l2 > 0 ? -(ax * dx + ay * dy) / l2 : 0;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        float px = ax + t * dx, py = ay + t * dy, d = px * px + py * py;
        float sl = sqrtf(l2);
        if (d < bd) {
            bd = d;
            balong = total + t * sl;
            bx = px;
            by = py;
        }
        total += sl;
        ax = cx;
        ay = cy;
    }
    float dist = sqrtf(bd);
    if (dist + pen < q->best_eff) {
        q->best_eff = dist + pen;
        buddy_route_pos_t *o = q->out;
        o->edge = eoff;
        o->a = e.a;
        o->b = e.b;
        o->weight = e.w;
        o->length_m = e.len;
        o->flags = e.flags;
        o->cls = e.cls;
        float fr = total > 0 ? balong / total : 0;
        o->frac = (uint16_t)lrintf(fr * FRAC_ONE);
        o->lat = (int32_t)lrintf(q->qlat + by / M_PER_E5);
        o->lon = (int32_t)lrintf(q->qlon + bx / q->kx);
        o->dist_m = (uint32_t)lrintf(dist);
    }
    return true;
}

int buddy_route_snap(buddy_route_t *r, double lat, double lon, uint32_t max_dist_m, buddy_route_pos_t *out)
{
    if (!r || !out) return BUDDY_ROUTE_ERR_ARG;
    if (!max_dist_m) max_dist_m = 1000;
    memset(out, 0, sizeof(*out));
    snapq_t q = {.qlat = (float)(lat * 1e5), .qlon = (float)(lon * 1e5),
                 .kx = (float)(M_PER_E5 * cos(lat * DEG2RAD)), .best_eff = 1e30f, .out = out};
    double fr = (lat * 1e5 - r->glat0) / r->gdlat, fc = (lon * 1e5 - r->glon0) / r->gdlon;
    int rq = (int)floor(fr), cq = (int)floor(fc);
    float ch = r->gdlat * M_PER_E5, cw = r->gdlon * q.kx, cs = ch < cw ? ch : cw;
    float border = (float)fmin(fmin((fr - rq) * ch, (rq + 1 - fr) * ch), fmin((fc - cq) * cw, (cq + 1 - fc) * cw));
    int K = (int)(max_dist_m / cs) + 2;
    for (int k = 0; k <= K; k++) {
        if (k > 0 && q.best_eff <= border + (k - 1) * cs) break;
        for (int dr = -k; dr <= k; dr++) {
            for (int dc = -k; dc <= k; dc++) {
                if (dr != -k && dr != k && dc != -k && dc != k) continue;   /* ring only */
                int rr = rq + dr, cc = cq + dc;
                if (rr < 0 || cc < 0 || rr >= r->grows || cc >= r->gcols) continue;
                uint32_t cell = (uint32_t)rr * r->gcols + (uint32_t)cc;
                uint8_t se[8];
                if (!rd(r, r->grid_off + 4 * cell, se, 8)) return BUDDY_ROUTE_ERR_IO;
                uint32_t s = u32(se), e = u32(se + 4);
                for (uint32_t i = s; i < e; i++) {
                    uint8_t eo[4];
                    if (!rd(r, r->grid_list_off + 4 * i, eo, 4)) return BUDDY_ROUTE_ERR_IO;
                    if (!snap_edge(r, u32(eo), &q)) return r->ioerr ? BUDDY_ROUTE_ERR_IO : BUDDY_ROUTE_ERR_FORMAT;
                }
            }
        }
    }
    if (q.best_eff > 1e29f || out->dist_m > max_dist_m) return BUDDY_ROUTE_ERR_NOT_FOUND;
    return BUDDY_ROUTE_OK;
}

/* ------------------------------------------------------------------ search tables */

static inline uint32_t hslot(const buddy_route_t *r, uint32_t id)
{
    uint32_t h = id * 0x9E3779B1u;
    h ^= h >> 15;
    return (uint32_t)(((uint64_t)h * r->hsize) >> 32);
}

/* Index of id's node, adding it when absent (*added). -1 when the table is full. */
static int64_t node_get(buddy_route_t *r, uint32_t id, bool *added)
{
    uint32_t s = hslot(r, id);
    for (;;) {
        uint32_t v = r->hash[s];
        if (!v) break;
        if (r->nodes[v - 1].id == id) {
            *added = false;
            return v - 1;
        }
        if (++s == r->hsize) s = 0;
    }
    if (r->nnodes >= r->max_nodes) return -1;
    uint32_t n = r->nnodes++;
    r->hash[s] = n + 1;
    r->nodes[n].id = id;
    *added = true;
    return n;
}

static void heap_up(buddy_route_t *r, uint32_t i)
{
    hent_t e = r->heap[i];
    while (i) {
        uint32_t p = (i - 1) >> 1;
        if (r->heap[p].f <= e.f) break;
        r->heap[i] = r->heap[p];
        r->nodes[r->heap[i].n].hpos = i;
        i = p;
    }
    r->heap[i] = e;
    r->nodes[e.n].hpos = i;
}

static void heap_down(buddy_route_t *r, uint32_t i)
{
    hent_t e = r->heap[i];
    for (;;) {
        uint32_t c = 2 * i + 1;
        if (c >= r->nheap) break;
        if (c + 1 < r->nheap && r->heap[c + 1].f < r->heap[c].f) c++;
        if (r->heap[c].f >= e.f) break;
        r->heap[i] = r->heap[c];
        r->nodes[r->heap[i].n].hpos = i;
        i = c;
    }
    r->heap[i] = e;
    r->nodes[e.n].hpos = i;
}

static void heap_push(buddy_route_t *r, uint32_t n, uint32_t f)
{
    uint32_t i = r->nheap++;
    r->heap[i].f = f;
    r->heap[i].n = n;
    heap_up(r, i);
}

static hent_t heap_pop(buddy_route_t *r)
{
    hent_t top = r->heap[0];
    r->nodes[top.n].hpos = CLOSED;
    if (--r->nheap) {
        r->heap[0] = r->heap[r->nheap];
        heap_down(r, 0);
    }
    return top;
}

/* ------------------------------------------------------------------ A* */

typedef struct {
    uint32_t best, goal;    /* goal node index, or INF for the direct same-edge case */
    uint8_t goal_side;      /* 0: reached through T.a, 1: through T.b */
} found_t;

static uint32_t part(uint32_t w, uint32_t frac) { return (uint32_t)(((uint64_t)w * frac + FRAC_ONE / 2) / FRAC_ONE); }

/* reach code -> squared pruning radius, with the margin (mul, add) applied */
static void reach_table(buddy_route_t *r, float mul, float add)
{
    for (int k = 0; k < 256; k++) {
        float m = k == 0 ? 0.f : r->reach_base * powf(r->reach_growth, (float)(k - 1));
        m = m * mul + add;
        r->reach2[k] = k == 255 ? INFINITY : m * m;
    }
}

/* ------------------------------------------------------------------ turn restrictions */

/* Index of the arc of v along edge eoff, -1 if none (parallel edges have distinct offsets). */
static int arc_of_edge(const vtx_t *v, uint32_t eoff)
{
    for (uint32_t i = 0; i < v->narcs; i++)
        if (ARC_E(v->arcs + 16 * i) == eoff) return (int)i;
    return -1;
}

/* The turn restrictions at via vertex `via` for arrivals over its arc `from`. With ban, sets
 * bit i of ban[] for each arc i the turn may not leave by (an `only` record bans all but its
 * to arc). Returns whether any record applies. Records are 8 B (u32 via, u8 from, u8 to,
 * u8 kind 0 no / 1 only, u8 0), sorted by via id, read through the block cache. */
static bool restr_bans(buddy_route_t *r, uint32_t via, uint32_t from, uint8_t ban[32])
{
    if (ban) memset(ban, 0, 32);
    if (!r->restr_count) return false;
    uint8_t rec[RESTR_REC];
    uint32_t lo = 0, hi = r->restr_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (!rd(r, r->restr_off + mid * RESTR_REC, rec, 4)) return false;
        if (u32(rec) < via) lo = mid + 1;
        else hi = mid;
    }
    bool any = false, only = false;
    uint8_t keep[32] = {0};
    for (uint32_t i = lo; i < r->restr_count; i++) {
        if (!rd(r, r->restr_off + i * RESTR_REC, rec, RESTR_REC) || u32(rec) != via) break;
        if (rec[4] != from) continue;
        any = true;
        if (!ban) break;
        uint8_t to = rec[5], bit = (uint8_t)(1u << (to & 7));
        if (rec[6] == 1) {
            only = true;
            keep[to >> 3] |= bit;
        } else {
            ban[to >> 3] |= bit;
        }
    }
    if (only)
        for (int k = 0; k < 32; k++) ban[k] |= (uint8_t)~keep[k];
    return any;
}

#define BANNED(ban, i) ((ban)[(i) >> 3] & (1u << ((i) & 7)))

/*
 * Turn restrictions make the search edge-based only where they apply: arriving at a via
 * vertex over a restricted arc (ARC_RESTR on the arc that leads there) gives a search key
 * tagged with that incoming arc, so the vertex has one state per restricted arrival plus the
 * plain state for every other arrival, and expanding a tagged state skips the banned turns.
 * Elsewhere the search stays node-based. Entering the target edge is a turn too.
 */
static int search(buddy_route_t *r, const buddy_route_pos_t *S, const buddy_route_pos_t *T, bool prune,
                  uint32_t max_exp, found_t *fo, buddy_route_stats_t *st)
{
    memset(r->hash, 0, (size_t)r->hsize * 4);
    r->nnodes = r->nheap = 0;
    const float kx = (float)(M_PER_E5 * cos(T->lat * 1e-5 * DEG2RAD));
    const float hs = r->h_scale * 0.99f;
    const float skx = (float)(M_PER_E5 * cos(S->lat * 1e-5 * DEG2RAD));
    bool added;
    uint8_t ban[32];

    /* seeds: the two ends of the start edge, if the edge may be driven that way */
    for (int side = 0; side < 2; side++) {
        uint8_t need = side == 0 ? EDGE_BWD : EDGE_FWD;
        if (!(S->flags & need)) continue;
        uint32_t id = side == 0 ? S->a : S->b;
        uint32_t g = side == 0 ? part(S->weight, S->frac) : part(S->weight, FRAC_ONE - S->frac);
        vtx_t v;
        if (!vertex(r, id, &v)) return BUDDY_ROUTE_ERR_FORMAT;
        int32_t vlat = v.lat, vlon = v.lon;
        uint32_t key = id;
        int ai = r->restr_count ? arc_of_edge(&v, S->edge) : -1;
        if (ai >= 0 && restr_bans(r, id, (uint32_t)ai, NULL)) key |= (uint32_t)(ai + 1) << 24;
        int64_t n = node_get(r, key, &added);
        if (n < 0) return BUDDY_ROUTE_ERR_LIMIT;
        if (!added && r->nodes[n].g <= g) continue;
        r->nodes[n].g = g;
        r->nodes[n].parent = START_IDX | (uint32_t)side << 24;
        if (added) {
            float dx = (vlon - T->lon) * kx, dy = (vlat - T->lat) * M_PER_E5;
            heap_push(r, (uint32_t)n, g + (uint32_t)(sqrtf(dx * dx + dy * dy) * hs));
        }
    }
    while (r->nheap) {
        hent_t top = heap_pop(r);
        if (top.f >= fo->best) break;
        if (++st->expanded > max_exp) return BUDDY_ROUTE_ERR_LIMIT;
        uint32_t ni = top.n;
        uint32_t key = r->nodes[ni].id, id = key & VID_MASK, g = r->nodes[ni].g;
        /* a tagged state: look its restrictions up before reading the vertex (the lookup can
           touch other blocks; v.arcs must stay in the cache) */
        bool restricted = (key >> 24) && restr_bans(r, id, (key >> 24) - 1, ban);
        /* the vertex this state was reached from: going straight back there is a U-turn. A plain
           node-based search never does that (that vertex is settled), but a detour around a banned
           turn can (back into the via vertex in another state), so it costs a penalty */
        uint32_t pn = r->nodes[ni].parent & START_IDX;
        uint32_t back = pn == START_IDX ? INF : (r->nodes[pn].id & VID_MASK);
        uint32_t upen = r->unit == 0 ? UTURN_PEN_TIME : UTURN_PEN_DIST;
        vtx_t v;
        if (!vertex(r, id, &v)) return r->ioerr ? BUDDY_ROUTE_ERR_IO : BUDDY_ROUTE_ERR_FORMAT;
        if (id == T->a && (T->flags & EDGE_FWD)) {
            uint32_t c = g + part(T->weight, T->frac);
            int ti = restricted ? arc_of_edge(&v, T->edge) : -1;
            if (c < fo->best && !(ti >= 0 && BANNED(ban, ti))) {
                fo->best = c;
                fo->goal = ni;
                fo->goal_side = 0;
            }
        }
        if (id == T->b && (T->flags & EDGE_BWD)) {
            uint32_t c = g + part(T->weight, FRAC_ONE - T->frac);
            int ti = restricted ? arc_of_edge(&v, T->edge) : -1;
            if (c < fo->best && !(ti >= 0 && BANNED(ban, ti))) {
                fo->best = c;
                fo->goal = ni;
                fo->goal_side = 1;
            }
        }
        const uint8_t *a = v.arcs;
        for (uint32_t i = 0; i < v.narcs; i++, a += 16) {
            if (!(ARC_INFO(a) & ARC_OUT)) continue;
            if (restricted && BANNED(ban, i)) continue;
            uint32_t t = ARC_T(a);
            uint32_t ng = g + ARC_W(a) + (t == back ? upen : 0);
            if (ng >= fo->best) continue;
            int32_t wlat = v.lat + ARC_DLAT(a), wlon = v.lon + ARC_DLON(a);
            float dx = (wlon - T->lon) * kx, dy = (wlat - T->lat) * M_PER_E5, dt2 = dx * dx + dy * dy;
            if (prune && t != T->a && t != T->b) {
                /* reach pruning: a vertex whose reach is below its distance to both route ends
                   cannot be on the best route */
                float rr = r->reach2[ARC_REACH(a)];
                if (rr < dt2) {
                    float sx = (wlon - S->lon) * skx, sy = (wlat - S->lat) * M_PER_E5;
                    if (rr < sx * sx + sy * sy) continue;
                }
            }
            uint32_t tkey = t;
            if (ARC_RESTR(a)) {
                /* the state is per incoming arc: find this edge among the target's arcs. That
                   reads the target's block, so v is looked up again after it (a cache hit unless
                   the cache is tiny) to keep `a` pointing into a cached block */
                vtx_t w;
                uint32_t eoff = ARC_E(a);
                if (!vertex(r, t, &w)) return r->ioerr ? BUDDY_ROUTE_ERR_IO : BUDDY_ROUTE_ERR_FORMAT;
                int wi = arc_of_edge(&w, eoff);
                if (wi < 0 || !vertex(r, id, &v)) return r->ioerr ? BUDDY_ROUTE_ERR_IO : BUDDY_ROUTE_ERR_FORMAT;
                a = v.arcs + 16 * i;
                tkey |= (uint32_t)(wi + 1) << 24;
            }
            int64_t m = node_get(r, tkey, &added);
            if (m < 0) return BUDDY_ROUTE_ERR_LIMIT;
            node_t *nd = &r->nodes[m];
            if (!added && (nd->hpos == CLOSED || ng >= nd->g)) continue;
            uint32_t f = ng + (uint32_t)(sqrtf(dt2) * hs);
            nd->g = ng;
            nd->parent = ni | i << 24;
            if (added) {
                heap_push(r, (uint32_t)m, f);
            } else {
                r->heap[nd->hpos].f = f;
                heap_up(r, nd->hpos);
            }
        }
    }
    st->nodes = r->nnodes > st->nodes ? r->nnodes : st->nodes;
    return fo->best == INF ? BUDDY_ROUTE_ERR_NO_ROUTE : BUDDY_ROUTE_OK;
}

/* ------------------------------------------------------------------ result building */

typedef struct {
    uint32_t edge;
    uint16_t f0, f1;        /* fractions along a->b; f0 > f1 means travelled b->a */
} leg_t;

static void add_pt(buddy_route_result_t *res, int32_t lat, int32_t lon)
{
    if (res->npts && res->pts[res->npts - 1].lat == lat && res->pts[res->npts - 1].lon == lon) return;
    if (res->npts >= res->max_pts) {
        res->truncated = true;
        return;
    }
    res->pts[res->npts].lat = lat;
    res->pts[res->npts].lon = lon;
    res->npts++;
}

/* point at distance d along the scratch polyline (local metres) */
static void point_at(const buddy_route_pt_t *p, uint32_t n, float kx, float d, int32_t *lat, int32_t *lon, uint32_t *seg)
{
    float acc = 0;
    for (uint32_t i = 1; i < n; i++) {
        float dx = (p[i].lon - p[i - 1].lon) * kx, dy = (p[i].lat - p[i - 1].lat) * M_PER_E5;
        float l = sqrtf(dx * dx + dy * dy);
        if (acc + l >= d || i == n - 1) {
            float t = l > 0 ? (d - acc) / l : 0;
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            *lat = p[i - 1].lat + (int32_t)lrintf(t * (p[i].lat - p[i - 1].lat));
            *lon = p[i - 1].lon + (int32_t)lrintf(t * (p[i].lon - p[i - 1].lon));
            *seg = i;       /* the point lies on segment (i-1, i) */
            return;
        }
        acc += l;
    }
    *lat = p[n - 1].lat;
    *lon = p[n - 1].lon;
    *seg = n - 1;
}

static bool emit_leg(buddy_route_t *r, buddy_route_result_t *res, const leg_t *L, edge_t *e)
{
    if (!edge_hdr(r, L->edge, e) || !edge_pts(r, e)) return false;
    const buddy_route_pt_t *p = r->scratch;
    uint32_t n = e->npts;
    if (L->f0 == 0 && L->f1 == FRAC_ONE) {
        for (uint32_t i = 0; i < n; i++) add_pt(res, p[i].lat, p[i].lon);
        return true;
    }
    if (L->f0 == FRAC_ONE && L->f1 == 0) {
        for (uint32_t i = n; i-- > 0;) add_pt(res, p[i].lat, p[i].lon);
        return true;
    }
    float kx = (float)(M_PER_E5 * cos(e->lat0 * 1e-5 * DEG2RAD)), total = 0;
    for (uint32_t i = 1; i < n; i++) {
        float dx = (p[i].lon - p[i - 1].lon) * kx, dy = (p[i].lat - p[i - 1].lat) * M_PER_E5;
        total += sqrtf(dx * dx + dy * dy);
    }
    uint16_t lo = L->f0 < L->f1 ? L->f0 : L->f1, hi = L->f0 < L->f1 ? L->f1 : L->f0;
    int32_t la0, lo0, la1, lo1;
    uint32_t s0, s1;
    point_at(p, n, kx, total * lo / FRAC_ONE, &la0, &lo0, &s0);
    point_at(p, n, kx, total * hi / FRAC_ONE, &la1, &lo1, &s1);
    /* interior points: indices s0 .. s1-1 lie strictly between the two cut points */
    if (L->f0 <= L->f1) {
        add_pt(res, la0, lo0);
        for (uint32_t i = s0; i < s1; i++) add_pt(res, p[i].lat, p[i].lon);
        add_pt(res, la1, lo1);
    } else {
        add_pt(res, la1, lo1);
        for (uint32_t i = s1; i-- > s0;) add_pt(res, p[i].lat, p[i].lon);
        add_pt(res, la0, lo0);
    }
    return true;
}

typedef struct {
    buddy_route_step_t *s;
    buddy_route_step_t dummy;
    uint64_t dist_mm, time_ds;  /* accumulated for the current step */
} stepper_t;

static void step_close(buddy_route_t *r, stepper_t *sp)
{
    if (!sp->s) return;
    sp->s->dist_m = (uint32_t)((sp->dist_mm + 500) / 1000);
    sp->s->time_s = r->unit == 0 ? (uint32_t)((sp->time_ds + 5) / 10)
                                  : (uint32_t)lrintf((float)sp->dist_mm / 1000.f / (r->speed > 0 ? r->speed : 1.f));
    sp->dist_mm = sp->time_ds = 0;
}

static void step_open(buddy_route_t *r, buddy_route_result_t *res, stepper_t *sp, uint8_t turn, uint8_t brg,
                      int angle, const edge_t *e)
{
    step_close(r, sp);
    if (res->nsteps < res->max_steps) {
        sp->s = &res->steps[res->nsteps++];
    } else {
        res->truncated = true;
        sp->s = &sp->dummy;
    }
    memset(sp->s, 0, sizeof(*sp->s));
    sp->s->turn = turn;
    sp->s->angle = (int16_t)angle;
    sp->s->bearing = (uint16_t)((brg * 360u + 128) / 256 % 360);
    sp->s->pt = res->npts ? res->npts - 1 : 0;
    if (e) {
        read_str(r, e->name, sp->s->name, sizeof(sp->s->name));
        read_str(r, e->ref, sp->s->ref, sizeof(sp->s->ref));
    }
}

static uint8_t turn_of(int deg)
{
    int a = deg < 0 ? -deg : deg;
    if (a >= 165) return BUDDY_ROUTE_UTURN;
    if (a < 15) return BUDDY_ROUTE_CONTINUE;
    if (deg < 0) return a < 45 ? BUDDY_ROUTE_SLIGHT_LEFT : a < 120 ? BUDDY_ROUTE_LEFT : BUDDY_ROUTE_SHARP_LEFT;
    return a < 45 ? BUDDY_ROUTE_SLIGHT_RIGHT : a < 120 ? BUDDY_ROUTE_RIGHT : BUDDY_ROUTE_SHARP_RIGHT;
}

/* what a step shows for a road: its name, else its ref */
static uint32_t disp(const edge_t *e) { return e->name != 0xFFFFFFFFu ? e->name : e->ref == 0xFFFFFFFFu ? e->ref : e->ref | 0x80000000u; }

static int sdeg(uint8_t from, uint8_t to) { return (int)(int8_t)(uint8_t)(to - from) * 360 / 256; }

/* Leg accounting: the share of the edge's length/weight this leg covers. */
static void leg_add(buddy_route_t *r, buddy_route_result_t *res, stepper_t *sp, const leg_t *L, const edge_t *e,
                    uint64_t *cost)
{
    uint32_t fr = L->f0 > L->f1 ? L->f0 - L->f1 : L->f1 - L->f0;
    uint64_t mm = (uint64_t)e->len * 1000 * fr / FRAC_ONE;
    uint64_t w = (uint64_t)e->w * fr;   /* x FRAC_ONE */
    sp->dist_mm += mm;
    if (r->unit == 0) sp->time_ds += (w + FRAC_ONE / 2) / FRAC_ONE;
    *cost += w;
    if (e->flags & EDGE_INFRA) res->infra_m += (uint32_t)(mm / 1000);
}

static bool regular_turn(uint8_t t) { return t >= BUDDY_ROUTE_CONTINUE && t <= BUDDY_ROUTE_UTURN; }

static bool same_road(const buddy_route_step_t *a, const buddy_route_step_t *b)
{
    return !strcmp(a->name, b->name) && !strcmp(a->ref, b->ref);
}

static void drop_step(buddy_route_result_t *res, uint32_t i)
{
    res->steps[i - 1].dist_m += res->steps[i].dist_m;
    res->steps[i - 1].time_s += res->steps[i].time_s;
    memmove(&res->steps[i], &res->steps[i + 1], (res->nsteps - i - 1) * sizeof(*res->steps));
    res->nsteps--;
}

/* Two maneuvers less than 20 m apart (crossing a street on foot, a jog in a road) read as
 * one: fold them into a single step with the summed angle, or drop both when they cancel.
 * Then drop "continue" steps that add nothing (unnamed, same road, or a short name blip). */
static void merge_short_steps(buddy_route_result_t *res)
{
    buddy_route_step_t *st = res->steps;
    uint32_t i = 1;
    while (i + 1 < res->nsteps) {
        buddy_route_step_t *s = &st[i], *nx = &st[i + 1];
        if (!(regular_turn(s->turn) && regular_turn(nx->turn) && s->dist_m < 20)) {
            i++;
            continue;
        }
        int net = s->angle + nx->angle;
        uint32_t d = s->dist_m + nx->dist_m, t = s->time_s + nx->time_s;
        uint32_t drop;
        if (abs(net) < 30 && !strcmp(nx->name, st[i - 1].name) && !strcmp(nx->ref, st[i - 1].ref)) {
            st[i - 1].dist_m += d;          /* a jog that cancels out: no instruction at all */
            st[i - 1].time_s += t;
            drop = 2;
        } else {
            uint32_t pt = s->pt;
            *s = *nx;
            s->pt = pt;
            s->angle = (int16_t)net;
            s->turn = abs(net) < 30 ? BUDDY_ROUTE_CONTINUE : turn_of(net);
            s->dist_m = d;
            s->time_s = t;
            drop = 1;
        }
        memmove(&st[i + 2 - drop], &st[i + 2], (res->nsteps - i - 2) * sizeof(*st));
        res->nsteps -= (uint16_t)drop;
        if (drop == 2 && i > 1) i--;
    }
    /* "continue" steps that only flag a short gap in the name: A, (unnamed or B < 150 m), A */
    for (i = 1; i + 1 < res->nsteps;) {
        if (st[i].turn == BUDDY_ROUTE_CONTINUE && !st[i].name[0] && !st[i].ref[0]) {
            drop_step(res, i);
        } else if (st[i].turn == BUDDY_ROUTE_CONTINUE && st[i + 1].turn == BUDDY_ROUTE_CONTINUE &&
                   st[i].dist_m < 150 && same_road(&st[i + 1], &st[i - 1])) {
            drop_step(res, i);
            drop_step(res, i);
        } else if (st[i].turn == BUDDY_ROUTE_CONTINUE && same_road(&st[i], &st[i - 1])) {
            drop_step(res, i);
        } else {
            i++;
        }
    }
}

static int build_result(buddy_route_t *r, const buddy_route_pos_t *S, const buddy_route_pos_t *T, const found_t *fo,
                        buddy_route_result_t *res)
{
    /* the vertex chain, reusing the heap memory (no longer needed) */
    uint32_t *path = (uint32_t *)r->heap, k = 0;
    if (fo->goal != INF) {
        for (uint32_t n = fo->goal;; n = r->nodes[n].parent & START_IDX) {
            if (k >= r->max_nodes * 2) return BUDDY_ROUTE_ERR_FORMAT;
            path[k++] = n;
            if ((r->nodes[n].parent & START_IDX) == START_IDX) break;
        }
        for (uint32_t i = 0; i < k / 2; i++) {
            uint32_t t = path[i];
            path[i] = path[k - 1 - i];
            path[k - 1 - i] = t;
        }
    }
    stepper_t sp = {0};
    uint64_t cost = 0;
    edge_t ein, eout;
    leg_t L;
    if (fo->goal == INF) {      /* start and end on the same edge */
        L = (leg_t){S->edge, S->frac, T->frac};
        if (!emit_leg(r, res, &L, &eout)) return BUDDY_ROUTE_ERR_FORMAT;
        step_open(r, res, &sp, BUDDY_ROUTE_DEPART, 0, 0, &eout);
        leg_add(r, res, &sp, &L, &eout, &cost);
        ein = eout;
    } else {
        uint8_t side0 = (uint8_t)(r->nodes[path[0]].parent >> 24);
        L = (leg_t){S->edge, S->frac, side0 == 0 ? 0 : (uint16_t)FRAC_ONE};
        if (!emit_leg(r, res, &L, &ein)) return BUDDY_ROUTE_ERR_FORMAT;
        step_open(r, res, &sp, BUDDY_ROUTE_DEPART, 0, 0, &ein);
        leg_add(r, res, &sp, &L, &ein, &cost);
        int16_t rbt_step = -1;
        uint32_t cur_disp = disp(&ein);
        uint8_t exits = 0;
        for (uint32_t j = 0; j < k; j++) {
            uint32_t vid = r->nodes[path[j]].id & VID_MASK;
            /* the outgoing leg */
            uint32_t out_edge;
            if (j + 1 < k) {
                vtx_t v;
                if (!vertex(r, vid, &v)) return BUDDY_ROUTE_ERR_FORMAT;
                uint32_t ai = r->nodes[path[j + 1]].parent >> 24;
                if (ai >= v.narcs) return BUDDY_ROUTE_ERR_FORMAT;
                out_edge = ARC_E(v.arcs + 16 * ai);
            } else {
                out_edge = T->edge;
            }
            edge_t e2;
            if (!edge_hdr(r, out_edge, &e2)) return BUDDY_ROUTE_ERR_FORMAT;
            if (j + 1 < k) {
                bool fwd = e2.a == vid;
                L = (leg_t){out_edge, fwd ? 0 : (uint16_t)FRAC_ONE, fwd ? (uint16_t)FRAC_ONE : 0};
            } else {
                L = (leg_t){T->edge, fo->goal_side == 0 ? 0 : (uint16_t)FRAC_ONE, T->frac};
            }
            /* the junction at vid: incoming ein, outgoing e2 */
            vtx_t v;
            if (!vertex(r, vid, &v)) return BUDDY_ROUTE_ERR_FORMAT;
            const uint8_t *ain = NULL, *aout = NULL;     /* the same arc for a U-turn */
            for (uint32_t i = 0; i < v.narcs; i++) {
                const uint8_t *a = v.arcs + 16 * i;
                if (ARC_E(a) == ein.off && !ain) ain = a;
                if (ARC_E(a) == e2.off && !aout) aout = a;
            }
            if (!ain || !aout) return BUDDY_ROUTE_ERR_FORMAT;
            uint8_t hin = (uint8_t)(ARC_BRG(ain) + 128), hout = ARC_BRG(aout);
            int ang = sdeg(hin, hout);
            int nopt = 0, best_alt = 999, best_alt_cls = -1;
            bool exit_here = false;
            for (uint32_t i = 0; i < v.narcs; i++) {
                const uint8_t *a = v.arcs + 16 * i;
                if (a == ain || a == aout || !(ARC_INFO(a) & ARC_OUT)) continue;
                nopt++;
                if (!(ARC_INFO(a) & ARC_RBT)) exit_here = true;
                int alt = sdeg(hin, ARC_BRG(a));
                if (abs(alt - ang) < abs(best_alt - ang)) {
                    best_alt = alt;
                    best_alt_cls = ARC_INFO(a) & 31;
                }
            }
            bool rin = ein.flags & EDGE_RBT, rout = e2.flags & EDGE_RBT;
            /* the first emitted leg's points are in; this vertex is res->npts - 1 */
            if (rout && !rin) {
                step_open(r, res, &sp, BUDDY_ROUTE_ROUNDABOUT, hout, ang, NULL);
                rbt_step = (int16_t)(sp.s == &sp.dummy ? -1 : sp.s - res->steps);
                exits = 0;
            } else if (rin && rout) {
                if (exit_here) exits++;
            } else if (rin && !rout) {
                exits++;
                cur_disp = disp(&e2);
                if (rbt_step >= 0) {
                    buddy_route_step_t *s = &res->steps[rbt_step];
                    s->exit = exits;
                    read_str(r, e2.name, s->name, sizeof(s->name));
                    read_str(r, e2.ref, s->ref, sizeof(s->ref));
                }
                rbt_step = -1;
            } else {
                bool name_change = disp(&e2) != disp(&ein) && disp(&e2) != cur_disp;
                bool has_name = disp(&e2) != 0xFFFFFFFFu;
                /* a fork: another way on within 35 deg of ours and near straight. Staying on the same
                   road past a ramp of a lower class is not a fork. */
                bool near_alt = nopt && abs(best_alt - ang) < 35 && abs(best_alt) < 60 &&
                                (name_change || best_alt_cls == (ARC_INFO(aout) & 31));
                int a = abs(ang);
                uint8_t turn = 0xFF;
                if (nopt == 0) {
                    if (name_change && has_name) turn = BUDDY_ROUTE_CONTINUE;
                } else if (a >= 30) {
                    turn = turn_of(ang);
                    /* same road bending at a side street: no instruction when it is clearly the
                       straightest way on */
                    bool straightest = true;
                    for (uint32_t i = 0; i < v.narcs; i++) {
                        const uint8_t *x = v.arcs + 16 * i;
                        if (x == ain || x == aout || !(ARC_INFO(x) & ARC_OUT)) continue;
                        if (abs(sdeg(hin, ARC_BRG(x))) < a + 30) straightest = false;
                    }
                    if (!name_change && straightest && a < 60) turn = 0xFF;
                } else if (name_change || near_alt) {
                    if (near_alt) {
                        turn = ang < best_alt ? BUDDY_ROUTE_SLIGHT_LEFT : BUDDY_ROUTE_SLIGHT_RIGHT;
                        if (!name_change && a < 8 && abs(best_alt) > 20) turn = 0xFF;   /* main road goes straight */
                    } else if (has_name) {
                        turn = BUDDY_ROUTE_CONTINUE;   /* "continue onto <unnamed>" says nothing */
                    }
                }
                if (turn != 0xFF) {
                    step_open(r, res, &sp, turn, hout, ang, &e2);
                    cur_disp = disp(&e2);
                }
            }
            if (!emit_leg(r, res, &L, &eout)) return BUDDY_ROUTE_ERR_FORMAT;
            leg_add(r, res, &sp, &L, &eout, &cost);
            ein = eout;
        }
    }
    step_open(r, res, &sp, BUDDY_ROUTE_ARRIVE, 0, 0, &ein);
    step_close(r, &sp);
    merge_short_steps(res);
    /* the polyline ends exactly at the snapped points (the cut points are re-interpolated
       from the shape and can differ by a unit) */
    if (res->npts >= 2 && !res->truncated) {
        res->pts[0].lat = S->lat;
        res->pts[0].lon = S->lon;
        res->pts[res->npts - 1].lat = T->lat;
        res->pts[res->npts - 1].lon = T->lon;
    }
    /* totals from the steps' unrounded sums would drift; recompute */
    res->dist_m = 0;
    res->time_s = 0;
    for (uint32_t i = 0; i < res->nsteps; i++) {
        res->dist_m += res->steps[i].dist_m;
        res->time_s += res->steps[i].time_s;
    }
    if (res->nsteps) {
        res->steps[0].pt = 0;
        res->steps[res->nsteps - 1].pt = res->npts ? res->npts - 1 : 0;
        float kx = (float)(M_PER_E5 * cos(S->lat * 1e-5 * DEG2RAD));
        for (uint32_t i = 1; i < res->npts; i++) {      /* depart heading: first point >= 10 m out */
            float dx = (res->pts[i].lon - res->pts[0].lon) * kx, dy = (res->pts[i].lat - res->pts[0].lat) * M_PER_E5;
            if (dx * dx + dy * dy >= 100.f || i == res->npts - 1) {
                int b = (int)lrintf(atan2f(dx, dy) * 57.29578f);
                res->steps[0].bearing = (uint16_t)((b + 360) % 360);
                break;
            }
        }
    }
    res->cost = (uint32_t)((cost + FRAC_ONE / 2) / FRAC_ONE);
    return r->ioerr ? BUDDY_ROUTE_ERR_IO : BUDDY_ROUTE_OK;
}

int buddy_route_find(buddy_route_t *r, const buddy_route_pos_t *from, const buddy_route_pos_t *to,
                     const buddy_route_opts_t *opts, buddy_route_result_t *res)
{
    if (!r || !from || !to || !res || !res->pts || !res->steps || res->max_pts < 2 || res->max_steps < 2)
        return BUDDY_ROUTE_ERR_ARG;
    uint32_t reads0 = r->reads, hits0 = r->hits;
    res->npts = 0;
    res->nsteps = 0;
    res->truncated = false;
    res->dist_m = res->time_s = res->cost = res->infra_m = 0;
    memset(&res->stats, 0, sizeof(res->stats));
    uint32_t max_exp = opts && opts->max_expansions ? opts->max_expansions : DEFAULT_MAX_EXP;
    bool hier = !(opts && opts->exact);
    bool prune = hier && r->reach_base > 0;
    if (prune) reach_table(r, opts && opts->reach_mul > 0 ? opts->reach_mul : r->reach_mul,
                           opts && opts->reach_add > 0 ? opts->reach_add : r->reach_add);

    found_t fo = {INF, INF, 0};
    if (from->edge == to->edge) {
        if (to->frac >= from->frac && (from->flags & EDGE_FWD)) fo.best = part(from->weight, to->frac - from->frac);
        else if (to->frac < from->frac && (from->flags & EDGE_BWD)) fo.best = part(from->weight, from->frac - to->frac);
    }
    int err = BUDDY_ROUTE_OK;
    if (fo.best == INF) {
        res->stats.passes = 1;
        err = search(r, from, to, prune, max_exp, &fo, &res->stats);
        res->stats.search_reads = r->reads - reads0;
        if (err == BUDDY_ROUTE_ERR_NO_ROUTE && prune) {
            res->stats.passes = 2;
            fo = (found_t){INF, INF, 0};
            err = search(r, from, to, false, max_exp, &fo, &res->stats);
            res->stats.search_reads = r->reads - reads0;
        }
    }
    if (err == BUDDY_ROUTE_OK) err = build_result(r, from, to, &fo, res);
    res->stats.block_reads = r->reads - reads0;
    res->stats.block_hits = r->hits - hits0;
    return err;
}

/* ------------------------------------------------------------------ text */

static const char *compass(uint16_t b)
{
    static const char *n[8] = {"north", "northeast", "east", "southeast", "south", "southwest", "west", "northwest"};
    return n[((b + 22) % 360) / 45];
}

void buddy_route_step_text(const buddy_route_step_t *s, char *buf, size_t n)
{
    const char *road = s->name[0] ? s->name : s->ref[0] ? s->ref : NULL;
    char onto[64] = "";
    if (road) snprintf(onto, sizeof(onto), " onto %s", road);
    switch (s->turn) {
    case BUDDY_ROUTE_DEPART:
        snprintf(buf, n, "Head %s%s%s", compass(s->bearing), road ? " on " : "", road ? road : "");
        break;
    case BUDDY_ROUTE_CONTINUE: snprintf(buf, n, "Continue%s", onto); break;
    case BUDDY_ROUTE_SLIGHT_LEFT: snprintf(buf, n, "Keep left%s", onto); break;
    case BUDDY_ROUTE_LEFT: snprintf(buf, n, "Turn left%s", onto); break;
    case BUDDY_ROUTE_SHARP_LEFT: snprintf(buf, n, "Sharp left%s", onto); break;
    case BUDDY_ROUTE_SLIGHT_RIGHT: snprintf(buf, n, "Keep right%s", onto); break;
    case BUDDY_ROUTE_RIGHT: snprintf(buf, n, "Turn right%s", onto); break;
    case BUDDY_ROUTE_SHARP_RIGHT: snprintf(buf, n, "Sharp right%s", onto); break;
    case BUDDY_ROUTE_UTURN: snprintf(buf, n, "Make a U-turn%s", onto); break;
    case BUDDY_ROUTE_ROUNDABOUT: snprintf(buf, n, "At the roundabout, take exit %u%s", s->exit, onto); break;
    case BUDDY_ROUTE_ARRIVE: snprintf(buf, n, "Arrive at the destination"); break;
    default: snprintf(buf, n, "?"); break;
    }
}

const char *buddy_route_err_str(int err)
{
    switch (err) {
    case BUDDY_ROUTE_OK: return "ok";
    case BUDDY_ROUTE_ERR_IO: return "read error";
    case BUDDY_ROUTE_ERR_FORMAT: return "bad routing pack";
    case BUDDY_ROUTE_ERR_NOMEM: return "not enough memory";
    case BUDDY_ROUTE_ERR_NOT_FOUND: return "no road nearby";
    case BUDDY_ROUTE_ERR_NO_ROUTE: return "no route";
    case BUDDY_ROUTE_ERR_LIMIT: return "route too long for the search budget";
    case BUDDY_ROUTE_ERR_ARG: return "bad argument";
    default: return "?";
    }
}

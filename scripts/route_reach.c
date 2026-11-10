/*
 * scripts/route_reach.c - sampled vertex reach for the car routing pack.
 * Built and run by scripts/gen_route_pack.py; not part of the firmware.
 *
 * Reach (Gutman 2004): for a vertex v on a shortest path P from s to t,
 * reach_P(v) = min(metres from s to v, metres from v to t) along P; reach(v) is
 * the maximum over all shortest paths. The device prunes a vertex whose reach is
 * below min(straight-line distance to the start, to the target): such a vertex
 * cannot be on the best route that far from both ends.
 *
 * Exact reach needs a shortest-path tree from every vertex. This samples K
 * sources: one Dijkstra tree (on the routing weight, travel time) per source,
 * reach_T(v) = min(m(v), height(v)) with m = metres from the source and height =
 * the longest metres from v down to a descendant; reach(v) = max over the trees.
 * That is a lower bound of the true reach; the generator adds a margin.
 * With turn restrictions the generator passes the device's search states as the
 * nodes (vertex i < nv, then one state per restricted arrival at a via vertex)
 * and takes a vertex's reach as the largest of its states'.
 *
 * In:  argv[1] graph file: u32 nv, u32 narcs, u32 src[narcs], u32 dst[narcs],
 *                          u32 weight[narcs], f32 len_m[narcs], u32 nsrc, u32 sources[nsrc]
 * Out: argv[2] f32 reach_m[nv]
 *      argv[3] threads
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t nv, na, nsrc, *src, *dst, *wt, *first, *sources;
static float *len;
static float *reach_all;
static int nthreads;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t done;

typedef struct { uint32_t d, v; } he_t;

static void *worker(void *arg)
{
    intptr_t tid = (intptr_t)arg;
    uint32_t *dist = malloc(4 * (size_t)nv), *par = malloc(4 * (size_t)nv), *order = malloc(4 * (size_t)nv);
    float *m = malloc(4 * (size_t)nv), *h = malloc(4 * (size_t)nv), *reach = calloc(nv, 4);
    uint8_t *settled = malloc(nv);
    he_t *heap = malloc(sizeof(he_t) * ((size_t)na + 16));
    for (uint32_t k = (uint32_t)tid; k < nsrc; k += (uint32_t)nthreads) {
        uint32_t s = sources[k];
        memset(dist, 0xFF, 4 * (size_t)nv);
        memset(settled, 0, nv);
        size_t hn = 0, no = 0;
        dist[s] = 0;
        par[s] = UINT32_MAX;
        m[s] = 0;
        heap[hn++] = (he_t){0, s};
        while (hn) {
            he_t top = heap[0];
            he_t last = heap[--hn];
            size_t i = 0;
            for (;;) {                                  /* sift down */
                size_t c = 2 * i + 1;
                if (c >= hn) break;
                if (c + 1 < hn && heap[c + 1].d < heap[c].d) c++;
                if (heap[c].d >= last.d) break;
                heap[i] = heap[c];
                i = c;
            }
            if (hn) heap[i] = last;
            uint32_t v = top.v;
            if (settled[v] || top.d != dist[v]) continue;
            settled[v] = 1;
            order[no++] = v;
            for (uint32_t a = first[v]; a < first[v + 1]; a++) {
                uint32_t w = dst[a], nd = top.d + wt[a];
                if (settled[w]) continue;
                if (nd < dist[w] || (nd == dist[w] && m[v] + len[a] < m[w])) {
                    dist[w] = nd;
                    par[w] = a;
                    m[w] = m[v] + len[a];
                    size_t j = hn++;                     /* sift up */
                    while (j) {
                        size_t p = (j - 1) / 2;
                        if (heap[p].d <= nd) break;
                        heap[j] = heap[p];
                        j = p;
                    }
                    heap[j] = (he_t){nd, w};
                }
            }
        }
        for (size_t i = 0; i < no; i++) h[order[i]] = 0;
        for (size_t i = no; i-- > 1;) {                 /* heights, leaves first */
            uint32_t v = order[i], a = par[v], p = src[a];
            float x = h[v] + len[a];
            if (x > h[p]) h[p] = x;
        }
        for (size_t i = 0; i < no; i++) {
            uint32_t v = order[i];
            float r = m[v] < h[v] ? m[v] : h[v];
            if (r > reach[v]) reach[v] = r;
        }
        pthread_mutex_lock(&mu);
        done++;
        if (done % 100 == 0) fprintf(stderr, "reach: %u/%u trees\n", done, nsrc);
        pthread_mutex_unlock(&mu);
    }
    pthread_mutex_lock(&mu);
    for (uint32_t v = 0; v < nv; v++)
        if (reach[v] > reach_all[v]) reach_all[v] = reach[v];
    pthread_mutex_unlock(&mu);
    free(dist); free(par); free(order); free(m); free(h); free(reach); free(settled); free(heap);
    return NULL;
}

static void *slurp(FILE *f, size_t n)
{
    void *p = malloc(n ? n : 1);
    if (fread(p, 1, n, f) != n) {
        fprintf(stderr, "short read\n");
        exit(1);
    }
    return p;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: route_reach graph.bin reach.f32 threads\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    uint32_t hd[2];
    if (fread(hd, 4, 2, f) != 2) return 1;
    nv = hd[0];
    na = hd[1];
    uint32_t *s0 = slurp(f, 4 * (size_t)na), *d0 = slurp(f, 4 * (size_t)na), *w0 = slurp(f, 4 * (size_t)na);
    float *l0 = slurp(f, 4 * (size_t)na);
    if (fread(&nsrc, 4, 1, f) != 1) return 1;
    sources = slurp(f, 4 * (size_t)nsrc);
    fclose(f);
    /* CSR by source */
    first = calloc((size_t)nv + 1, 4);
    for (uint32_t a = 0; a < na; a++) first[s0[a] + 1]++;
    for (uint32_t v = 0; v < nv; v++) first[v + 1] += first[v];
    uint32_t *fill = malloc(4 * (size_t)nv);
    memcpy(fill, first, 4 * (size_t)nv);
    src = malloc(4 * (size_t)na);
    dst = malloc(4 * (size_t)na);
    wt = malloc(4 * (size_t)na);
    len = malloc(4 * (size_t)na);
    for (uint32_t a = 0; a < na; a++) {
        uint32_t j = fill[s0[a]]++;
        src[j] = s0[a];
        dst[j] = d0[a];
        wt[j] = w0[a];
        len[j] = l0[a];
    }
    reach_all = calloc(nv, 4);
    nthreads = atoi(argv[3]);
    if (nthreads < 1) nthreads = 1;
    pthread_t th[64];
    if (nthreads > 64) nthreads = 64;
    for (intptr_t t = 0; t < nthreads; t++) pthread_create(&th[t], NULL, worker, (void *)t);
    for (int t = 0; t < nthreads; t++) pthread_join(th[t], NULL);
    FILE *o = fopen(argv[2], "wb");
    if (!o || fwrite(reach_all, 4, nv, o) != nv) return 1;
    fclose(o);
    return 0;
}

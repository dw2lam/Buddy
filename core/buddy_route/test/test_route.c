/* Host test: routes over the real packs in .mapwork/out (see run.sh).
 *
 * Each route runs twice:
 *   device-like: 1 MB arena, 64 x 4 KB block cache, cold cache, pack hierarchy on
 *   exact:       64 MB arena, plain A* (no hierarchy), as the optimality reference
 * and prints time, blocks read (SD reads on the device), expansions and the
 * maneuvers, checks the numbers are plausible, and writes the polyline to
 * <outdir>/<name>.json for `gen_route_pack.py preview`.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "buddy_route.h"

#define DEVICE_ARENA (1024 * 1024)
#define DEVICE_CACHE 64
#define EXACT_ARENA (64 * 1024 * 1024)
#define MAX_PTS 20000
#define MAX_STEPS 400

typedef struct {
    const char *name, *mode;
    double lat0, lon0, lat1, lon1;
    /* plausible ranges */
    double km_min, km_max, min_min, min_max;
} route_case_t;

static const route_case_t CASES[] = {
    {"car-london-toronto", "car", 42.9836, -81.2497, 43.6487, -79.3817, 180, 215, 105, 160},
    {"car-waterloo-guelph", "car", 43.4643, -80.5204, 43.5448, -80.2482, 22, 35, 20, 40},
    {"car-toronto-intown", "car", 43.6487, -79.3960, 43.6709, -79.3857, 2.5, 5, 5, 15},
    {"foot-toronto-downtown", "foot", 43.6453, -79.3806, 43.6703, -79.3930, 2.8, 4.0, 35, 55},
    {"foot-waterloo-campus", "foot", 43.4729, -80.5422, 43.4738, -80.5275, 1.1, 2.0, 13, 26},
    {"bike-kitchener-waterloo", "bike", 43.4516, -80.4925, 43.4723, -80.5449, 4.5, 8, 15, 32},
    {"bike-toronto-waterfront", "bike", 43.6285, -79.4755, 43.6437, -79.3680, 9.5, 13.5, 35, 55},
};

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int fails;
#define CHECK(c, ...)                         \
    do {                                      \
        if (!(c)) {                           \
            printf("  FAIL: " __VA_ARGS__);   \
            printf("\n");                     \
            fails++;                          \
        }                                     \
    } while (0)

static void write_json(const char *dir, const route_case_t *c, const buddy_route_result_t *res, const char *summary)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.json", dir, c->name);
    FILE *f = fopen(path, "w");
    if (!f) {
        printf("  (cannot write %s)\n", path);
        return;
    }
    fprintf(f, "{\"name\":\"%s\",\"mode\":\"%s\",\"summary\":\"%s\",\"pts\":[", c->name, c->mode, summary);
    for (uint32_t i = 0; i < res->npts; i++)
        fprintf(f, "%s[%.5f,%.5f]", i ? "," : "", res->pts[i].lat * 1e-5, res->pts[i].lon * 1e-5);
    fprintf(f, "],\"steps\":[");
    for (uint32_t i = 0; i < res->nsteps; i++) {
        char t[160];
        buddy_route_step_text(&res->steps[i], t, sizeof(t));
        const buddy_route_pt_t *p = &res->pts[res->steps[i].pt];
        fprintf(f, "%s{\"at\":[%.5f,%.5f],\"text\":\"", i ? "," : "", p->lat * 1e-5, p->lon * 1e-5);
        for (const char *s = t; *s; s++) {
            if (*s == '"' || *s == '\\') fputc('\\', f);
            fputc(*s, f);
        }
        fprintf(f, "\",\"dist_m\":%u}", res->steps[i].dist_m);
    }
    fprintf(f, "]}\n");
    fclose(f);
}

/* CPU-only time of one find: a cache big enough for every block, measured on the second run */
static double cpu_ms(const char *pack, void *mem, size_t memsz, const buddy_route_pos_t *A, const buddy_route_pos_t *B,
                     buddy_route_result_t *res)
{
    buddy_route_t *r;
    if (buddy_route_open(&r, pack, mem, memsz, 4096)) return NAN;
    buddy_route_find(r, A, B, NULL, res);
    double best = 1e9;
    for (int i = 0; i < 5; i++) {
        double t0 = now_ms();
        buddy_route_find(r, A, B, NULL, res);
        double t = now_ms() - t0;
        if (t < best) best = t;
    }
    buddy_route_close(r);
    return best;
}

/* snap + find with a fresh (cold) handle */
static int run(const char *pack, void *mem, size_t memsz, uint16_t cache, const route_case_t *c, bool exact,
               buddy_route_result_t *res, double *ms, uint32_t *snap_reads, uint32_t *max_nodes,
               buddy_route_pos_t *A, buddy_route_pos_t *B)
{
    buddy_route_t *r;
    int err = buddy_route_open(&r, pack, mem, memsz, cache);
    if (err) return err;
    *max_nodes = buddy_route_max_nodes(r);
    double t0 = now_ms();
    err = buddy_route_snap(r, c->lat0, c->lon0, 0, A);
    if (!err) err = buddy_route_snap(r, c->lat1, c->lon1, 0, B);
    buddy_route_io_stats(r, snap_reads, NULL);
    buddy_route_opts_t o = {.exact = exact};
    if (!err) err = buddy_route_find(r, A, B, &o, res);
    *ms = now_ms() - t0;
    buddy_route_close(r);
    return err;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "../../../.mapwork/out";
    const char *outdir = argc > 2 ? argv[2] : "../../../.mapwork/preview/routes";
    void *dev = malloc(DEVICE_ARENA), *big = malloc(EXACT_ARENA);
    buddy_route_result_t res = {0}, ref = {0};
    res.pts = malloc(sizeof(buddy_route_pt_t) * MAX_PTS);
    res.max_pts = MAX_PTS;
    res.steps = malloc(sizeof(buddy_route_step_t) * MAX_STEPS);
    res.max_steps = MAX_STEPS;
    ref.pts = malloc(sizeof(buddy_route_pt_t) * MAX_PTS);
    ref.max_pts = MAX_PTS;
    ref.steps = malloc(sizeof(buddy_route_step_t) * MAX_STEPS);
    ref.max_steps = MAX_STEPS;
    printf("arena %u KB, cache %u blocks (%u KB), mem_size(64, 16000) = %zu KB\n", DEVICE_ARENA / 1024,
           DEVICE_CACHE, DEVICE_CACHE * 4, buddy_route_mem_size(DEVICE_CACHE, 16000) / 1024);
    printf("%-26s %8s %7s %7s %6s %6s %6s %7s %8s | %8s %7s %6s %6s | %s\n", "route", "km", "min", "cpu ms", "reads",
           "snapR", "expand", "nodes", "dev-est", "exact-km", "min", "expand", "nodes", "cost vs exact");
    for (size_t i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        const route_case_t *c = &CASES[i];
        char pack[512];
        snprintf(pack, sizeof(pack), "%s/ontario-%s.rpk", dir, c->mode);
        buddy_route_pos_t A, B, A2, B2;
        double ms, ms2;
        uint32_t sr, sr2, mn, mn2;
        int err = run(pack, dev, DEVICE_ARENA, DEVICE_CACHE, c, false, &res, &ms, &sr, &mn, &A, &B);
        if (err) {
            printf("%-26s ERROR %s\n", c->name, buddy_route_err_str(err));
            fails++;
            continue;
        }
        int err2 = run(pack, big, EXACT_ARENA, 256, c, true, &ref, &ms2, &sr2, &mn2, &A2, &B2);
        double cpu = cpu_ms(pack, big, EXACT_ARENA, &A, &B, &ref);
        err2 = err2 ? err2 : run(pack, big, EXACT_ARENA, 256, c, true, &ref, &ms2, &sr2, &mn2, &A2, &B2);
        double km = res.dist_m / 1000.0, mins = res.time_s / 60.0;
        /* device estimate for snap x2 + find: 1 ms per 4 KB block read + 10x the Mac's CPU time
           (cpu = the find alone with every block cached) */
        uint32_t reads = res.stats.block_reads + sr;
        double est = reads * 1.0 + cpu * 10;
        double over = err2 ? NAN : 100.0 * ((double)res.cost / ref.cost - 1.0);
        printf("%-26s %8.2f %7.1f %7.2f %6u %6u %6u %7u %6.0fms | %8.2f %7.1f %6u %6u | %+.1f%%%s\n", c->name, km,
               mins, cpu, res.stats.block_reads, sr, res.stats.expanded, res.stats.nodes, est,
               err2 ? -1.0 : ref.dist_m / 1000.0, err2 ? -1.0 : ref.time_s / 60.0, ref.stats.expanded,
               ref.stats.nodes, over, res.stats.passes > 1 ? " (2 passes)" : "");
        printf("  search reads %u of %u; snapped: start %u m off (cls %u), end %u m off (cls %u); node budget %u; pts %u%s\n", res.stats.search_reads, res.stats.block_reads,
               A.dist_m, A.cls, B.dist_m, B.cls, mn, res.npts, res.truncated ? " TRUNCATED" : "");
        if (res.infra_m || !strcmp(c->mode, "bike"))
            printf("  on cycle infrastructure: %.2f km of %.2f km (%.0f%%)\n", res.infra_m / 1000.0, km,
                   100.0 * res.infra_m / (res.dist_m ? res.dist_m : 1));
        for (uint32_t s = 0; s < res.nsteps; s++) {
            char t[160];
            buddy_route_step_text(&res.steps[s], t, sizeof(t));
            printf("    %2u. %-60s %6.2f km %5.1f min\n", s + 1, t, res.steps[s].dist_m / 1000.0,
                   res.steps[s].time_s / 60.0);
        }
        CHECK(km >= c->km_min && km <= c->km_max, "%s: %.2f km outside %.1f..%.1f", c->name, km, c->km_min,
              c->km_max);
        CHECK(mins >= c->min_min && mins <= c->min_max, "%s: %.1f min outside %.0f..%.0f", c->name, mins,
              c->min_min, c->min_max);
        CHECK(A.dist_m < 60 && B.dist_m < 60, "%s: snapped too far", c->name);
        CHECK(!err2 && over < 8.0 && over > -0.01, "%s: hierarchy cost %+.1f%% vs exact", c->name, over);
        CHECK(res.nsteps >= 2 && res.steps[0].turn == BUDDY_ROUTE_DEPART &&
                  res.steps[res.nsteps - 1].turn == BUDDY_ROUTE_ARRIVE, "%s: steps", c->name);
        /* the polyline should start/end at the snapped points */
        CHECK(res.pts[0].lat == A.lat && res.pts[0].lon == A.lon, "%s: polyline start", c->name);
        CHECK(res.pts[res.npts - 1].lat == B.lat && res.pts[res.npts - 1].lon == B.lon, "%s: polyline end", c->name);
        /* polyline length should match the reported distance */
        double pl = 0;
        for (uint32_t k = 1; k < res.npts; k++) {
            double dy = (res.pts[k].lat - res.pts[k - 1].lat) * 1.1119493;
            double dx = (res.pts[k].lon - res.pts[k - 1].lon) * 1.1119493 * cos(res.pts[k].lat * 1e-5 * M_PI / 180);
            pl += sqrt(dx * dx + dy * dy);
        }
        CHECK(fabs(pl - res.dist_m) < 0.02 * res.dist_m + 20, "%s: polyline %.0f m vs %u m", c->name, pl,
              res.dist_m);
        if (!strcmp(c->mode, "bike"))
            CHECK(res.infra_m > res.dist_m / 3, "%s: only %u m on cycle infrastructure", c->name, res.infra_m);
        char summary[160];
        snprintf(summary, sizeof(summary), "%.1f km, %.0f min, %u steps, %u expansions, %u blocks", km, mins,
                 res.nsteps, res.stats.expanded, res.stats.block_reads);
        write_json(outdir, c, &res, summary);
    }
    /* the budget error path: a tiny arena cannot do London -> Toronto exactly */
    {
        static uint8_t small[300 * 1024];
        buddy_route_t *r;
        char pack[512];
        snprintf(pack, sizeof(pack), "%s/ontario-car.rpk", dir);
        int err = buddy_route_open(&r, pack, small, sizeof(small), 16);
        CHECK(!err, "open small");
        buddy_route_pos_t A, B;
        buddy_route_snap(r, CASES[0].lat0, CASES[0].lon0, 0, &A);
        buddy_route_snap(r, CASES[0].lat1, CASES[0].lon1, 0, &B);
        buddy_route_opts_t o = {.exact = true};
        err = buddy_route_find(r, &A, &B, &o, &res);
        printf("tiny arena (%u nodes), exact London->Toronto: %s after %u expansions\n", buddy_route_max_nodes(r),
               buddy_route_err_str(err), res.stats.expanded);
        CHECK(err == BUDDY_ROUTE_ERR_LIMIT, "expected the limit error");
        err = buddy_route_snap(r, 45.5, -75.0, 0, &A);   /* Ottawa: outside the pack */
        CHECK(err == BUDDY_ROUTE_ERR_NOT_FOUND, "snap outside the pack: %s", buddy_route_err_str(err));
        buddy_route_close(r);
    }
    printf(fails ? "%d FAILED\n" : "all checks passed\n", fails);
    return fails ? 1 : 0;
}

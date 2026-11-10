#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Offline route finder over the .rpk routing packs built by
 * scripts/gen_route_pack.py (one pack per mode: car, foot, bike). The pack is
 * read from SD in 4 KB blocks through a small LRU block cache; the byte layout
 * is in the script's docstring and in docs/MAPS.md section 6.
 *
 * Memory: nothing is malloc'd. The caller hands buddy_route_open() one arena
 * (put it in PSRAM) and everything lives in it:
 *   - the handle (with a 1 KB reach table) and a scratch buffer for one edge
 *     polyline                                                   ~10 KB
 *   - the block cache: cache_blocks x (4096 + 10) bytes; 64 is the knee (10
 *     region-wide car routes: 16 blocks 17.3k reads, 32 6.6k, 64 3.1k, 128 2.5k)
 *   - the search tables: ~29.3 bytes per search node (the rest of the arena)
 * Measured peak search nodes: 8.7k London -> Toronto, 12.1k over 247 random
 * region-wide car routes (with turn restrictions; 11.5k without), 4.4k for a 3 km walk
 * downtown. So 64 blocks + 16k
 * nodes (buddy_route_mem_size(64, 16000), ~740 KB) is enough; a 1 MB arena
 * gives ~26k nodes of headroom. Stack use is under 1 KB; internal RAM is not
 * touched. Results go into caller-owned point / step arrays.
 *
 * Search: A* on the pack's weight (car: travel time, foot: distance, bike:
 * distance x preference) with a straight-line heuristic scaled by the pack's
 * h_scale (car: 1 / fastest speed). Packs also carry a reach code per
 * vertex (Gutman's reach, sampled on the Mac from 12,000 shortest-path trees):
 * a vertex is skipped when its reach (plus a margin) is smaller than its
 * straight-line distance to both route ends, so far from the ends only the
 * roads that long trips actually use (400-series, provincial highways, main
 * county roads) are searched. London -> Toronto (195 km) settles ~8,000
 * vertices instead of ~116,000 and reads ~440 blocks. Sampled reach can be too
 * small, so a route may in principle be slightly slower than the optimum (none
 * of the test routes is; 1 of 247 random region-wide car routes is, by 0.5%; 2 of
 * 160 random bike routes were, by <= 2%); if the pruned search finds nothing it is
 * redone unpruned.
 *
 * Turn restrictions (pack version 2: car and bike; OSM no_* / only_* relations with a via
 * node): the search is edge-based only where they apply. Arriving at a via vertex over a
 * restricted arc gives that vertex a separate search state for that arc, whose expansion
 * skips the banned turns; every other vertex stays one state. Entering the destination edge
 * and leaving the start edge honour them too; the pack's reach is computed with them. A
 * detour around a banned turn could be a U-turn straight back to the vertex just left; that
 * costs a penalty (60 s car, 100 m foot/bike), so going around the block usually wins and
 * a U-turn ("Make a U-turn") is left for when it saves more than that. Not modelled:
 * restrictions with a via way or a time condition. Version 1 packs (foot, and older car/bike
 * packs) still load and route exactly as before. A route through restricted junctions reads
 * a few more blocks (the restriction section, and a target's block per restricted arrival).
 * Not modelled: turn costs (other than that U-turn penalty), traffic, elevation.
 *
 * Not thread-safe: one handle, one caller at a time. Open one handle per pack.
 */

#define BUDDY_ROUTE_BLOCK 4096

typedef enum {
    BUDDY_ROUTE_CAR = 0,
    BUDDY_ROUTE_FOOT = 1,
    BUDDY_ROUTE_BIKE = 2,
} buddy_route_mode_t;

typedef enum {
    BUDDY_ROUTE_OK = 0,
    BUDDY_ROUTE_ERR_IO = -1,        /* open/read failed */
    BUDDY_ROUTE_ERR_FORMAT = -2,    /* not a BRPK v1/v2 pack, or a corrupt block */
    BUDDY_ROUTE_ERR_NOMEM = -3,     /* arena too small for the requested cache */
    BUDDY_ROUTE_ERR_NOT_FOUND = -4, /* snap: no road within max_dist_m */
    BUDDY_ROUTE_ERR_NO_ROUTE = -5,  /* the ends are not connected for this mode */
    BUDDY_ROUTE_ERR_LIMIT = -6,     /* search node table or expansion budget used up */
    BUDDY_ROUTE_ERR_ARG = -7,
} buddy_route_err_t;

typedef struct buddy_route buddy_route_t;

/* A position snapped onto an edge of the pack. */
typedef struct {
    uint32_t edge;      /* file offset of the edge record */
    uint32_t a, b;      /* its end vertices; the edge polyline runs a -> b */
    uint16_t frac;      /* where along the edge, by length: 0 = a, 65535 = b */
    uint16_t weight;    /* edge weight and length */
    uint16_t length_m;
    uint8_t flags;      /* edge flags: bit0 a->b allowed, bit1 b->a, bit2 roundabout */
    uint8_t cls;        /* road class */
    int32_t lat, lon;   /* the snapped point, 1e-5 degrees */
    uint32_t dist_m;    /* query point to snapped point */
} buddy_route_pos_t;

typedef enum {
    BUDDY_ROUTE_DEPART = 0,
    BUDDY_ROUTE_CONTINUE,
    BUDDY_ROUTE_SLIGHT_LEFT,
    BUDDY_ROUTE_LEFT,
    BUDDY_ROUTE_SHARP_LEFT,
    BUDDY_ROUTE_SLIGHT_RIGHT,
    BUDDY_ROUTE_RIGHT,
    BUDDY_ROUTE_SHARP_RIGHT,
    BUDDY_ROUTE_UTURN,
    BUDDY_ROUTE_ROUNDABOUT, /* .exit = which exit, counted from the entry */
    BUDDY_ROUTE_ARRIVE,
} buddy_route_turn_t;

typedef struct {
    uint8_t turn;       /* buddy_route_turn_t */
    uint8_t exit;       /* roundabout exit number (1-based), else 0 */
    uint16_t bearing;   /* heading after the maneuver, degrees from north */
    int16_t angle;      /* turn angle at the maneuver, degrees, + = right */
    uint32_t pt;        /* index into the result polyline where it happens */
    uint32_t dist_m;    /* length of the stretch after it, up to the next step */
    uint32_t time_s;    /* travel time of that stretch */
    char name[40];      /* street after the maneuver, "" if unnamed (UTF-8, cut) */
    char ref[16];       /* its route number, e.g. "401" */
} buddy_route_step_t;

typedef struct {
    uint32_t expanded;      /* vertices settled */
    uint32_t nodes;         /* search table entries used (settled + frontier) */
    uint32_t block_reads;   /* 4 KB reads from the file (cache misses), search + result */
    uint32_t search_reads;  /* ... of which during the search */
    uint32_t block_hits;    /* cache hits */
    uint8_t passes;         /* 2 when the hierarchy search failed and was redone */
} buddy_route_stats_t;

typedef struct {
    int32_t lat, lon;       /* 1e-5 degrees */
} buddy_route_pt_t;

typedef struct {
    /* in: caller-owned output buffers */
    buddy_route_pt_t *pts;
    uint32_t max_pts;
    buddy_route_step_t *steps;
    uint16_t max_steps;
    /* out */
    uint32_t npts;
    uint16_t nsteps;
    bool truncated;         /* pts or steps ran out of room (the route itself is complete) */
    uint32_t dist_m;
    uint32_t time_s;        /* car: from the weights; foot/bike: at the pack's nominal speed */
    uint32_t cost;          /* in pack weight units */
    uint32_t infra_m;       /* metres on cycle infrastructure (cycleway, bike lane/track) */
    buddy_route_stats_t stats;  /* of the search plus building the result */
} buddy_route_result_t;

typedef struct {
    uint32_t max_expansions;    /* 0 = 200,000 */
    bool exact;                 /* true: no reach pruning (plain A*) */
    float reach_mul, reach_add; /* override the pack's reach margin (0 = pack value) */
} buddy_route_opts_t;

/* Bytes of arena needed for cache_blocks blocks and max_nodes search nodes. */
size_t buddy_route_mem_size(uint16_t cache_blocks, uint32_t max_nodes);

/* Opens a pack. mem must stay valid until buddy_route_close(); the remainder of
 * the arena after the cache becomes the search table. */
int buddy_route_open(buddy_route_t **out, const char *path, void *mem, size_t mem_size, uint16_t cache_blocks);
void buddy_route_close(buddy_route_t *r);

buddy_route_mode_t buddy_route_mode(const buddy_route_t *r);
uint32_t buddy_route_max_nodes(const buddy_route_t *r);
/* Cumulative block cache counters since open (snap + find + everything). */
void buddy_route_io_stats(const buddy_route_t *r, uint32_t *reads, uint32_t *hits);

/* Nearest edge to lat/lon (degrees) within max_dist_m (0 = 1000 m). Car packs
 * add a 25 m handicap to motorway/trunk edges so a fix beside a highway lands on
 * the local street. */
int buddy_route_snap(buddy_route_t *r, double lat, double lon, uint32_t max_dist_m, buddy_route_pos_t *out);

/* Route from -> to (both from buddy_route_snap on the same handle). opts may be NULL. */
int buddy_route_find(buddy_route_t *r, const buddy_route_pos_t *from, const buddy_route_pos_t *to,
                     const buddy_route_opts_t *opts, buddy_route_result_t *res);

/* "Turn left onto King Street West", "At the roundabout take exit 2 onto ..." */
void buddy_route_step_text(const buddy_route_step_t *s, char *buf, size_t n);
const char *buddy_route_err_str(int err);

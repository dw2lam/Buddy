#!/usr/bin/env python3
"""scripts/gen_route_pack.py [STAGE|MODE ...] [options]

Builds the offline routing packs for the round gadget, one per travel mode:
  .mapwork/out/ontario-car.rpk    driving, edge weight = travel time
  .mapwork/out/ontario-foot.rpk   walking, edge weight = distance
  .mapwork/out/ontario-bike.rpk   cycling, edge weight = distance x preference
The device reads them from SD in 4 KB blocks (core/buddy_route).

Data: the same Geofabrik Ontario extract as scripts/gen_map_pack.py, cut down
to highway ways (osmium tags-filter on .mapwork/work/filtered.osm.pbf). Same
bbox: S 42.85, W -81.40, N 43.95, E -79.10 (a way is kept when one of its nodes
is inside). Map data (c) OpenStreetMap contributors, ODbL 1.0.

Stages / arguments:
  parse          highway ways + node locations -> work/route_ways.pkl (cached)
  restrictions   turn restriction relations -> work/restrictions.pkl (cached; run by car/bike)
  car foot bike  build that mode's pack (default: all three)
  preview        render the routes the host test wrote (preview/routes/*.json)
                 over the day map pack -> preview/routes/*.png
Run:
  .mapwork/venv/bin/python scripts/gen_route_pack.py            # parse + 3 packs
  sh core/buddy_route/test/run.sh                                # routes -> json
  .mapwork/venv/bin/python scripts/gen_route_pack.py preview

Graph
-----
Vertices are junctions (an OSM node shared by two routable ways, or a way end).
Runs of degree-2 vertices whose two edges agree on everything an instruction or
the search can see (class, name, ref, roundabout, allowed directions, bike-infra,
toll) are contracted into one edge carrying the polyline. Edges are capped at
5 km and 1000 shape points (long chains get an extra vertex at a shape node);
raw steps longer than 1 km are pre-split so every delta fits in int16. A loop
edge (u == u) is split at its middle node. Only the largest strongly connected
component (under the mode's oneway rules) is kept, so a snap can never land on
an island or in a one-way trap the search cannot get into or out of.

Every edge appears as an arc at BOTH of its endpoints, with OUT / IN flags for
the directions the mode may travel it; the search uses OUT arcs, the maneuver
builder uses all arcs at a junction. Weights are symmetric.

Speed-up (every mode): reach (Gutman 2004), sampled. scripts/route_reach.c grows
12,000 shortest-path trees (on the pack's weight) from sources spread evenly over the vertices
and records, per vertex, the largest min(metres from the tree root, metres to
the farthest descendant). On the device a vertex is skipped when
reach * mul + add (header) is below its straight-line distance to BOTH route
ends. With mul 1.15 / add 1 km no test route and none of 258 random region-wide
pairs came out worse than plain A*, at 1/16 the expansions. With turn restrictions the
trees grow over the device's search states (a vertex, plus one state per restricted
arrival at a via vertex), since a detour forced by a ban can use small roads far from
both ends; a vertex's reach is the largest of its states'.

Turn restrictions (car, bike)
-----------------------------
OSM type=restriction relations with restriction=no_left_turn | no_right_turn |
no_straight_on | no_u_turn | only_left_turn | only_right_turn | only_straight_on |
only_u_turn, one from way, one via NODE and one to way (stage `restrictions`: osmium
tags-filter of the full extract -> work/restrictions.pkl). Skipped: via ways, *_on_red,
restriction:conditional / restriction:<vehicle> / "value @ time" variants, except= naming
the mode (car: motorcar, motor_vehicle, vehicle; bike: bicycle, vehicle). The via node must
be a vertex of the mode's graph; the from arc is its arc whose edge's segment at the via node
belongs to the from way and may be travelled into the via vertex, the to arc likewise for
the to way, travelled out (each edge keeps the OSM way of its first and last segment). If a
way passes through the via node, the arc pair whose turn angle best matches the restriction
is used. A from arc left with no way out at all is dropped (it would be a trap). Counts go
into the meta JSON (turn_restrictions). Walking has none.

Pack byte layout (.rpk, version 2 with turn restrictions, else 1; little-endian, 4 KB blocks)
-------------------------------------------------------------------------------------------
Block 0 holds the 128-byte header (rest zero):
  off size field
  0   4   magic "BRPK"
  4   2   version = 2 (car, bike: turn restrictions), 1 (foot, or --no-restrictions)
  6   2   header_size = 128
  8   1   mode: 0 car, 1 foot, 2 bike
  9   1   block_shift = 12 (4096-byte blocks)
  10  1   weight_unit: 0 = 0.1 s (car), 1 = metres x preference factor (foot, bike)
  11  1   reserved 0
  12  4   f32 h_scale: weight units per metre of straight-line distance, a lower
          bound (car: 10 / v_max[m/s]; foot 1.0; bike = smallest factor)
  16  4   f32 nominal speed m/s for ETA when weight_unit = 1 (foot 1.33, bike 4.4)
  20  4   graph_block0: file block index of the first graph block (= 1)
  24  4   graph_blocks: number of graph blocks
  28  4   vertex_count
  32  4   edge_count
  36  4   edges_off, 40 4 edges_len      edge-record section (byte offsets in file)
  44  4   strings_off, 48 4 strings_len  NUL-terminated UTF-8 names and refs
  52  4   grid_off: u32 cell_start[rows*cols + 1] (indices into the grid list)
  56  4   grid_list_off: u32 edge file offsets, grouped by cell
  60  4   i32 grid_lat0, 64 4 i32 grid_lon0   south-west corner, 1e-5 deg
  68  2   grid_dlat, 70 2 grid_dlon           cell size, 1e-5 deg
  72  2   grid_rows, 74 2 grid_cols           cell (r, c) = r * cols + c, r from south
  76  4   f32 reach_base, 80 4 f32 reach_growth: reach code k (u8) stands for
          reach_base * reach_growth^(k-1) metres (k = 1..254), 0 = none,
          255 = unbounded. reach_base = 0: no reach data (--reach-sources 0)
  84  4   meta_off, 88 4 meta_len             UTF-8 JSON (attribution, counts, ...)
  92  4   file_size
  96  4   f32 reach_mul, 100 4 f32 reach_add  pruning radius = reach * mul + add
  104 4   restr_off, 108 4 restr_count       v2: turn restriction section (v1: 0)
  112 16  reserved 0

Coordinates are i32 in 1e-5 degree units everywhere (about 1.1 m).

Graph blocks (block graph_block0 + k, k = 0 .. graph_blocks-1), 4096 bytes each:
  u16 nverts, u16 narcs, u32 reserved
  vertex[nverts], 12 B: i32 lat, i32 lon, u16 first_arc (index into this block's
                        arc array), u8 narcs, u8 reach code
  arc[narcs], 16 B:     u32 target   bits 0-23 vertex id of the other end,
                                     bits 24-31 that vertex's reach code (so
                                     pruning never reads the target's block)
                        u32 edge     file offset of the edge record (4-byte aligned);
                                     v2: bit 0 set = arriving at the target over
                                     this edge is restricted there (the device masks
                                     the low 2 bits off)
                        u16 weight   in weight units (>= 1)
                        i16 dlat, i16 dlon   target minus this vertex, 1e-5 deg
                                     (lets A* compute the target's heuristic
                                     without reading the target's block)
                        u8 info      bits 0-4 class, bit 5 OUT (may travel
                                     vertex -> target), bit 6 IN (may travel
                                     target -> vertex), bit 7 roundabout
                        u8 bearing   initial heading leaving this vertex along
                                     the edge, 256 units per turn (0 = north,
                                     clockwise), measured ~15 m out
  Vertex id = k << 8 | slot (k = graph block relative to graph_block0, < 65536;
  slot = index in the block), so no lookup table is needed to find a vertex.
  Vertex order: by reach band (>= 25 km, >= 6 km, >= 1.5 km, the rest), Hilbert order over lat/lon within a band; a new block
  starts at each band change. The middle of a long car search only touches
  high-reach vertices, which are therefore packed densely.

Edge records (4-byte aligned, ordered along a Hilbert curve by midpoint):
  u32 a, u32 b            endpoint vertex ids; the polyline runs a -> b
  u32 name, u32 ref       offsets into the string section, 0xFFFFFFFF = none
  u16 length_m, u16 weight
  u8  class
  u8  flags               bit0 a->b allowed, bit1 b->a allowed, bit2 roundabout,
                          bit3 cycle infrastructure (cycleway, bicycle=designated,
                          cycleway=lane|track), bit4 toll
  u16 npts                >= 2
  i32 lat0, i32 lon0      first point (= vertex a)
  i16 dlat, i16 dlon      x (npts - 1): deltas to the previous point; last = vertex b

Turn restrictions (v2), restr_count x 8 B at restr_off (after the grid list, before the meta),
sorted by via id, then from arc:
  u32 via vertex id, u8 from_arc, u8 to_arc (arc indices at the via vertex),
  u8 kind (0 = no: this turn is banned, 1 = only: every other turn from from_arc is banned),
  u8 0

Snap grid: cell (r, c) lists, in grid_list[cell_start[i] .. cell_start[i+1]), the
edges whose polyline passes through that cell (bbox of each polyline step).

Road classes (u8):
  0 motorway 1 trunk 2 primary 3 secondary 4 tertiary 5 unclassified 6 residential
  7 living_street 8 service 9 motorway_link 10 trunk_link 11 primary_link
  12 secondary_link 13 tertiary_link 14 track 15 path 16 footway 17 cycleway
  18 pedestrian 19 steps 20 bridleway 21 road
"""
import argparse, json, math, os, pickle, re, struct, subprocess, sys, time
from array import array

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(os.path.dirname(HERE), '.mapwork')
NAME = 'ontario'
BBOX = (42.85, -81.40, 43.95, -79.10)          # south, west, north, east (same as the map pack)
TITLE = 'Southern Ontario'
SRC = 'ontario-latest.osm.pbf'                   # in .mapwork/src
WORK_SUB = 'work'                                # the region's cache folder, shared with the map pack


def use_region(name):
    """Points the constants above at a region of scripts/map_regions.py (as gen_map_pack.py does)."""
    sys.path.insert(0, HERE)
    from map_regions import REGIONS
    if name not in REGIONS:
        sys.exit(f'unknown region {name}: one of {", ".join(REGIONS)}')
    r = REGIONS[name]
    globals().update(NAME=name, BBOX=r['bbox'], TITLE=r['title'].split(' (')[0], SRC=r['src'], WORK_SUB=r['work'])
ATTRIBUTION = '© OpenStreetMap contributors, ODbL 1.0 (openstreetmap.org/copyright)'

BLOCK = 4096
EDGE_CAP_M = 5000.0          # contracted edges are cut at about this length
EDGE_MAX_PTS = 1000
STEP_MAX_M = 1000.0          # raw OSM steps longer than this get interpolated points
MODES = ('car', 'foot', 'bike')
MODE_ID = {'car': 0, 'foot': 1, 'bike': 2}

CLASSES = ['motorway', 'trunk', 'primary', 'secondary', 'tertiary', 'unclassified', 'residential',
           'living_street', 'service', 'motorway_link', 'trunk_link', 'primary_link', 'secondary_link',
           'tertiary_link', 'track', 'path', 'footway', 'cycleway', 'pedestrian', 'steps', 'bridleway', 'road']
CLS = {c: i for i, c in enumerate(CLASSES)}

KEEP_TAGS = {'highway', 'name', 'ref', 'oneway', 'junction', 'maxspeed', 'access', 'motor_vehicle', 'motorcar',
             'vehicle', 'foot', 'bicycle', 'cycleway', 'cycleway:left', 'cycleway:right', 'cycleway:both',
             'oneway:bicycle', 'service', 'area', 'surface', 'toll', 'indoor'}


# reach codes (car): code k in 1..254 stands for reach <= REACH_BASE * REACH_GROWTH^(k-1) metres,
# 0 = no reach, 255 = unbounded (never pruned). The device prunes with
# reach * REACH_MUL + REACH_ADD (header fields), a margin for the sampling.
REACH_BASE, REACH_GROWTH = 50.0, (400000.0 / 50.0) ** (1.0 / 253)
REACH_MUL, REACH_ADD = 1.15, 1000.0
REACH_BANDS = (25000.0, 6000.0, 1500.0)   # vertex blocks are grouped by reach band, highest first

FLAG_FWD, FLAG_BWD, FLAG_RBT, FLAG_INFRA, FLAG_TOLL = 1, 2, 4, 8, 16


def P(*a):
    if a and a[0] == 'work':
        a = (WORK_SUB,) + a[1:]   # each region caches apart
    return os.path.join(WORK, *a)


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


# ---------------------------------------------------------------- geometry helpers

R_EARTH = 6371008.8


def hav_m(lat1, lon1, lat2, lon2):
    p1, p2 = np.radians(lat1), np.radians(lat2)
    dp, dl = p2 - p1, np.radians(np.asarray(lon2) - np.asarray(lon1))
    a = np.sin(dp / 2) ** 2 + np.cos(p1) * np.cos(p2) * np.sin(dl / 2) ** 2
    return 2 * R_EARTH * np.arcsin(np.sqrt(np.minimum(1.0, a)))


def bearing_u8(lat1, lon1, lat2, lon2):
    p1, p2 = np.radians(lat1), np.radians(lat2)
    dl = np.radians(np.asarray(lon2) - np.asarray(lon1))
    y = np.sin(dl) * np.cos(p2)
    x = np.cos(p1) * np.sin(p2) - np.sin(p1) * np.cos(p2) * np.cos(dl)
    deg = (np.degrees(np.arctan2(y, x)) + 360.0) % 360.0
    return (np.round(deg * 256.0 / 360.0).astype(np.int64) & 255).astype(np.uint8)


def hilbert(x, y, order=16):
    """Hilbert index of integer grid coords in [0, 2^order)."""
    x = np.asarray(x, np.int64).copy()
    y = np.asarray(y, np.int64).copy()
    n = 1 << order
    d = np.zeros_like(x)
    s = n >> 1
    while s > 0:
        rx = ((x & s) > 0).astype(np.int64)
        ry = ((y & s) > 0).astype(np.int64)
        d += s * s * ((3 * rx) ^ ry)
        flip = (ry == 0) & (rx == 1)
        x = np.where(flip, n - 1 - x, x)
        y = np.where(flip, n - 1 - y, y)
        swap = ry == 0
        x, y = np.where(swap, y, x), np.where(swap, x, y)
        s >>= 1
    return d


def hilbert_ll(lat, lon):
    s, w, n, e = BBOX
    gx = np.clip((np.asarray(lon) - (w - 0.5)) / (e - w + 1.0), 0, 1) * 65535
    gy = np.clip((np.asarray(lat) - (s - 0.5)) / (n - s + 1.0), 0, 1) * 65535
    return hilbert(gx.astype(np.int64), gy.astype(np.int64))


# ---------------------------------------------------------------- parse

def stage_parse(args, again=False):
    """again: re-read highways.osm.pbf (the cache predates a field) without re-filtering it."""
    out = P('work', 'route_ways.pkl')
    if os.path.exists(out) and not args.force and not again:
        log('parse: cached', out)
        return
    import osmium
    src = P('work', 'highways.osm.pbf')
    if not os.path.exists(src) or args.force:
        flt = P('work', 'filtered.osm.pbf')
        if not os.path.exists(flt):
            sys.exit(f'missing {flt}: run scripts/gen_map_pack.py extract first')
        subprocess.run(['osmium', 'tags-filter', flt, 'w/highway', '-o', src, '--overwrite'], check=True)
    s, w, n, e = BBOX
    ids, lats, lons = array('q'), array('d'), array('d')
    offs, wids = array('q', [0]), array('q')
    tags = []
    synth = -1
    t0 = time.time()
    n_way = n_skip = 0
    for o in osmium.FileProcessor(src).with_locations():
        if not o.is_way():
            continue
        t = o.tags
        if 'highway' not in t:
            continue
        n_way += 1
        pts = []
        try:
            for nd in o.nodes:
                loc = nd.location
                pts.append((nd.ref, loc.lat, loc.lon))
        except Exception:
            n_skip += 1
            continue
        if len(pts) < 2 or not any(s <= la <= n and w <= lo <= e for _, la, lo in pts):
            continue
        prev = None
        for ref, la, lo in pts:
            if prev is not None:
                d = float(hav_m(prev[0], prev[1], la, lo))
                if d > STEP_MAX_M:                      # interpolate so every step fits int16 deltas
                    k = int(math.ceil(d / STEP_MAX_M))
                    for j in range(1, k):
                        f = j / k
                        ids.append(synth)
                        synth -= 1
                        lats.append(prev[0] + (la - prev[0]) * f)
                        lons.append(prev[1] + (lo - prev[1]) * f)
            ids.append(ref)
            lats.append(la)
            lons.append(lo)
            prev = (la, lo)
        offs.append(len(ids))
        wids.append(o.id)
        tags.append({k: v for k, v in t if k in KEEP_TAGS})
    log(f'parse: {n_way} highway ways read, {len(tags)} kept, {len(ids)} nodes, {n_skip} broken, '
        f'{-synth - 1} interpolated, {time.time() - t0:.0f}s')
    with open(out + '.tmp', 'wb') as f:
        pickle.dump({'ids': np.frombuffer(ids, np.int64), 'lat': np.frombuffer(lats, np.float64),
                     'lon': np.frombuffer(lons, np.float64), 'off': np.frombuffer(offs, np.int64),
                     'wid': np.frombuffer(wids, np.int64), 'tags': tags}, f, protocol=5)
    os.replace(out + '.tmp', out)


# ---------------------------------------------------------------- turn restrictions

RESTR_KINDS = {'no_left_turn': 0, 'no_right_turn': 0, 'no_straight_on': 0, 'no_u_turn': 0,
               'only_left_turn': 1, 'only_right_turn': 1, 'only_straight_on': 1, 'only_u_turn': 1}
# expected turn angle per restriction (256 units per turn, + = right): picks the arcs when the
# from or to way passes through the via node instead of ending there
RESTR_ANGLE = {'left_turn': -64, 'right_turn': 64, 'straight_on': 0, 'u_turn': 128}
RESTR_EXCEPT = {'car': {'motorcar', 'motor_vehicle', 'vehicle'}, 'bike': {'bicycle', 'vehicle'}}


def stage_restrictions(args):
    """OSM type=restriction relations -> work/restrictions.pkl (cached): one tuple per relation
    (relation id, restriction value, except value, from way, via node or None, to way, via way?).
    Only member ids are needed, so the relations are filtered out of the full extract."""
    out = P('work', 'restrictions.pkl')
    if os.path.exists(out) and not args.force:
        return
    import osmium
    src, flt = P('src', SRC), P('work', 'restrictions.osm.pbf')
    if not os.path.exists(flt) or args.force:
        if not os.path.exists(src):
            sys.exit(f'missing {src}')
        subprocess.run(['osmium', 'tags-filter', src, 'r/type=restriction', '-R', '-o', flt, '--overwrite'], check=True)
    rows = []
    for o in osmium.FileProcessor(flt):
        if not o.is_relation():
            continue
        fr, to, vn, vw = [], [], [], []
        for m in o.members:
            if m.role == 'from' and m.type == 'w':
                fr.append(m.ref)
            elif m.role == 'to' and m.type == 'w':
                to.append(m.ref)
            elif m.role == 'via':
                (vn if m.type == 'n' else vw).append(m.ref)
        rows.append((o.id, o.tags.get('restriction'), o.tags.get('except', ''),
                     fr[0] if len(fr) == 1 else None, vn[0] if len(vn) == 1 and not vw else None,
                     to[0] if len(to) == 1 else None, bool(vw)))
    with open(out + '.tmp', 'wb') as f:
        pickle.dump(rows, f, protocol=5)
    os.replace(out + '.tmp', out)
    log(f'restrictions: {len(rows)} relations -> {out}')


def resolve_restrictions(mode, R, way_ids, vk, a_src, a_edge, a_side, a_out, a_in, a_brg, e_wend):
    """Node-via restrictions -> {(via vertex, from arc): (set of (to arc, kind), allowed out arcs)}.
    Arcs are numbered as built (arc j < ne: edge j at its a end, else edge j - ne at its b end).
    The from arc is the via vertex's arc along the edge whose segment at the via node belongs to
    the from way and that may be travelled INTO the via vertex; the to arc likewise for the to
    way, travelled out of it."""
    stats = {'relations_in_area': 0, 'used': {}, 'dropped': {}, 'picked_by_angle': 0}

    def drop(why, n=1):
        stats['dropped'][why] = stats['dropped'].get(why, 0) + n
    wanted = []
    for rid, kind, exc, fr, via, to, via_way in R:
        if via_way or via is not None:
            wanted.append((rid, kind, exc, fr, via, to, via_way))
    vias = np.asarray([w[4] if w[4] is not None else -1 for w in wanted], np.int64)
    # in the pack's area: the via node is a node of a parsed way (via ways: the from way is parsed)
    in_area = np.isin(vias, way_ids['nodes'])
    in_area |= np.asarray([w[6] and w[3] in way_ids['ways'] for w in wanted])
    vpos = np.clip(np.searchsorted(vk, vias), 0, len(vk) - 1)
    is_vertex = vk[vpos] == vias
    a_ord = np.argsort(a_src, kind='stable')
    a_first = np.searchsorted(a_src[a_ord], np.arange(len(vk) + 1))
    arcs_at = lambda v: a_ord[a_first[v]:a_first[v + 1]].tolist()
    recs = {}
    exc_skip = RESTR_EXCEPT.get(mode, set())
    for i, (rid, kind, exc, fr, via, to, via_way) in enumerate(wanted):
        if not in_area[i]:
            continue
        stats['relations_in_area'] += 1
        if kind not in RESTR_KINDS:
            drop('not a plain restriction (conditional, on_red, other)')
            continue
        if via_way:
            drop('via way')
            continue
        if exc_skip & {x.strip() for x in exc.split(';')}:
            drop('except this mode')
            continue
        if fr is None or to is None:
            drop('not one from + one to way')
            continue
        if not is_vertex[i]:
            drop('via node not a junction of this graph')
            continue
        v = int(vpos[i])
        J = arcs_at(v)
        F = [j for j in J if a_in[j] and e_wend[a_edge[j], a_side[j]] == fr]
        T = [j for j in J if a_out[j] and e_wend[a_edge[j], a_side[j]] == to]
        uturn = kind.endswith('u_turn')
        pairs = [(f, t) for f in F for t in T if f != t or uturn]
        if not pairs:
            drop('from/to way not at the via node in this mode')
            continue
        if len(pairs) > 1:
            want = RESTR_ANGLE[kind.split('_', 1)[1]]

            def miss(p):
                ang = (int(a_brg[p[1]]) - int(a_brg[p[0]]) - 128) & 255     # leave - arrive heading
                return abs(((ang - want + 128) & 255) - 128)
            best = min(miss(p) for p in pairs)
            pairs = [p for p in pairs if miss(p) == best]
            if not (uturn and kind.startswith('no_')):
                pairs = pairs[:1]
            stats['picked_by_angle'] += 1
        for f, t in pairs:
            recs.setdefault((v, f), set()).add((t, RESTR_KINDS[kind]))
        stats['used'][kind] = stats['used'].get(kind, 0) + 1
    # a from arc whose every way out is banned would be a trap the search cannot leave: drop it
    out = {}
    for (v, f), rs in recs.items():
        outs = {j for j in arcs_at(v) if a_out[j]}
        only = {t for t, k in rs if k == 1}
        allowed = (only & outs if only else outs) - {t for t, k in rs if k == 0}
        if allowed:
            out[(v, f)] = (rs, allowed)
        else:
            drop('would leave no way out', len(rs))
    stats['records'] = sum(len(rs) for rs, _ in out.values())
    stats['from_arcs'] = len(out)
    return out, stats


def restricted_state_graph(nv, ne, rr, a_src, a_dst, a_out):
    """The graph the device searches when restrictions apply: one state per vertex plus one per
    restricted (via vertex, from arc). Returns (n states, state -> vertex, per transition: source
    state, target state, arc). A transition over arc j (u -> w) leaves u's plain state and every
    tagged state of u that allows j; it enters w's tagged state when arriving over the other end
    of j's edge is restricted there, else w's plain state."""
    keys = sorted(rr)
    tag_of_arc = np.full(2 * ne, -1, np.int64)
    for i, (v, f) in enumerate(keys):
        tag_of_arc[f] = nv + i
    arr = np.arange(2 * ne)
    tgt_tag = tag_of_arc[np.where(arr < ne, arr + ne, arr - ne)]
    target = np.where(tgt_tag >= 0, tgt_tag, a_dst)
    j_out = np.nonzero(a_out)[0]
    s, d, j = [a_src[j_out]], [target[j_out]], [j_out]
    xs, xd, xj = [], [], []
    for i, (v, f) in enumerate(keys):
        for jj in sorted(rr[(v, f)][1]):
            xs.append(nv + i)
            xd.append(int(target[jj]))
            xj.append(jj)
    s.append(np.asarray(xs, np.int64)); d.append(np.asarray(xd, np.int64)); j.append(np.asarray(xj, np.int64))
    st_v = np.concatenate([np.arange(nv), np.asarray([v for v, _ in keys], np.int64)])
    return nv + len(keys), st_v, np.concatenate(s), np.concatenate(d), np.concatenate(j)


# ---------------------------------------------------------------- mode rules

NO_ACCESS = {'no', 'private', 'agricultural', 'forestry', 'emergency', 'military', 'restricted'}
YES_ACCESS = {'yes', 'designated', 'permissive', 'official'}
TRUE = {'yes', 'true', '1'}


def first_access(t, keys):
    for k in keys:
        v = t.get(k)
        if v:
            return v.split(';')[0].strip()
    return None


def parse_maxspeed(v):
    if not v:
        return None
    v = v.split(';')[0].strip().lower()
    named = {'ca:on:urban': 50, 'ca:urban': 50, 'ca:on:rural': 80, 'ca:rural': 80, 'walk': 6,
             'ca:on:school': 40, 'ca:on:motorway': 100}
    if v in named:
        return named[v]
    m = re.match(r'^(\d+(?:\.\d+)?)\s*(mph|km/h|kmh|kph)?$', v)
    if not m:
        return None
    s = float(m.group(1))
    if m.group(2) == 'mph':
        s *= 1.609
    return s if 3 <= s <= 150 else None


def oneway_dirs(t, implied):
    o = t.get('oneway', '').strip().lower()
    if o in TRUE:
        return 1, 0
    if o in ('-1', 'reverse'):
        return 0, 1
    if o in ('reversible', 'alternating'):
        return None
    if o == 'no':
        return 1, 1
    if t.get('junction') in ('roundabout', 'circular') or implied:
        return 1, 0
    return 1, 1


CAR_SPEED = {'motorway': 100, 'trunk': 80, 'primary': 60, 'secondary': 55, 'tertiary': 50, 'unclassified': 45,
             'residential': 35, 'living_street': 15, 'service': 15, 'road': 30, 'motorway_link': 60,
             'trunk_link': 50, 'primary_link': 40, 'secondary_link': 35, 'tertiary_link': 30}
CAR_K = {'motorway': 0.95, 'trunk': 0.95, 'motorway_link': 0.75, 'trunk_link': 0.75, 'primary': 0.8,
         'secondary': 0.8, 'primary_link': 0.7, 'secondary_link': 0.7, 'tertiary': 0.75, 'tertiary_link': 0.7}

UNPAVED = {'unpaved', 'gravel', 'dirt', 'ground', 'grass', 'sand', 'mud', 'earth', 'pebblestone', 'woodchips'}
SEMI = {'fine_gravel', 'compacted'}
BIKE_BASE = {'primary': 1.8, 'primary_link': 1.8, 'secondary': 1.5, 'secondary_link': 1.5, 'tertiary': 1.15,
             'tertiary_link': 1.15, 'unclassified': 1.0, 'residential': 1.0, 'living_street': 1.0, 'road': 1.1,
             'service': 1.1, 'track': 1.3, 'path': 1.05, 'cycleway': 0.8, 'footway': 1.2, 'pedestrian': 1.2,
             'bridleway': 1.3, 'steps': 4.0}
BIKE_MIN_FACTOR = 0.8


def bike_infra(t, hw):
    if hw == 'cycleway' or t.get('bicycle') == 'designated':
        return 'track'
    vals = {t.get(k, '') for k in ('cycleway', 'cycleway:both', 'cycleway:left', 'cycleway:right')}
    if vals & {'track', 'opposite_track'}:
        return 'track'
    if vals & {'lane', 'opposite_lane', 'buffered_lane'}:
        return 'lane'
    if vals & {'shared_lane', 'share_busway', 'opposite_share_busway'}:
        return 'shared'
    return None


def classify(mode, t):
    """-> (class, fwd, bwd, roundabout, cost_per_m, infra, toll) or None.
    cost_per_m: car = 0.1 s per metre; foot/bike = preference factor."""
    hw = t.get('highway')
    if hw not in CLS or t.get('area') == 'yes':
        return None
    rbt = int(t.get('junction') in ('roundabout', 'circular'))
    toll = int(t.get('toll') in TRUE)
    if mode == 'car':
        if hw in ('track', 'path', 'footway', 'cycleway', 'pedestrian', 'steps', 'bridleway'):
            return None
        if hw == 'service' and t.get('service') in ('parking_aisle', 'driveway', 'emergency_access', 'drive-through'):
            return None
        a = first_access(t, ('motorcar', 'motor_vehicle', 'vehicle', 'access'))
        if a in NO_ACCESS:
            return None
        d = oneway_dirs(t, hw in ('motorway', 'motorway_link'))
        if d is None:
            return None
        ms = parse_maxspeed(t.get('maxspeed'))
        v = ms * CAR_K.get(hw, 0.8) if ms else CAR_SPEED[hw]
        v = max(5.0, min(v, 120.0))
        return CLS[hw], d[0], d[1], rbt, 36.0 / v, 0, toll
    if mode == 'foot':
        if t.get('indoor') == 'yes' and hw == 'corridor':
            return None
        a = first_access(t, ('foot', 'access'))
        if hw in ('motorway', 'motorway_link', 'trunk', 'trunk_link'):
            if t.get('foot') not in YES_ACCESS:
                return None
        elif a in NO_ACCESS or a == 'use_sidepath':
            return None
        return CLS[hw], 1, 1, rbt, (1.3 if hw == 'steps' else 1.0), 0, 0
    # bike
    if hw in ('motorway', 'motorway_link', 'trunk', 'trunk_link'):
        return None
    b = t.get('bicycle')
    if b == 'no' or b == 'dismount' and hw != 'steps':
        return None
    if hw in ('footway', 'pedestrian', 'bridleway', 'steps') and b not in YES_ACCESS:
        return None
    a = first_access(t, ('bicycle', 'vehicle', 'access'))
    if a in NO_ACCESS:
        return None
    if t.get('oneway:bicycle') == 'no' or any(t.get(k, '').startswith('opposite') for k in
                                             ('cycleway', 'cycleway:both', 'cycleway:left', 'cycleway:right')):
        d = (1, 1)
    elif t.get('oneway:bicycle') in TRUE:
        d = (1, 0)
    else:
        d = oneway_dirs(t, False)
        if d is None:
            return None
    infra = bike_infra(t, hw)
    f = BIKE_BASE[hw]
    if infra == 'track':
        f = 0.8 if hw in ('cycleway', 'path', 'track', 'footway', 'pedestrian', 'bridleway') else (
            0.85 if f <= 1.15 else 0.9)
    elif infra == 'lane':
        f = 0.9 if f <= 1.15 else (1.0 if hw.startswith('secondary') else 1.05)
    elif infra == 'shared':
        f = min(f, 1.0) if f <= 1.15 else f * 0.85
    if b == 'use_sidepath':
        f *= 1.5
    sfc = t.get('surface', '')
    if sfc in UNPAVED:
        f *= 1.25
    elif sfc in SEMI:
        f *= 1.1
    return CLS[hw], d[0], d[1], rbt, max(BIKE_MIN_FACTOR, f), int(infra in ('track', 'lane')), 0


# ---------------------------------------------------------------- graph build

class Strings:
    def __init__(self):
        self.ids, self.buf = {}, bytearray()

    def get(self, s):
        if not s:
            return 0xFFFFFFFF
        s = s.strip()
        if s not in self.ids:
            self.ids[s] = len(self.buf)
            self.buf += s.encode('utf-8')[:120] + b'\0'
        return self.ids[s]


def scc(n, src, dst):
    """Strongly connected component label per vertex (iterative Tarjan)."""
    order = np.argsort(src, kind='stable')
    adj = dst[order].tolist()
    st = np.searchsorted(src[order], np.arange(n + 1)).tolist()
    index, low, comp = [-1] * n, [0] * n, [-1] * n
    onstack = bytearray(n)
    stack, nxt, ncomp = [], 0, 0
    for root in range(n):
        if index[root] != -1:
            continue
        index[root] = low[root] = nxt
        nxt += 1
        stack.append(root)
        onstack[root] = 1
        work = [[root, st[root]]]
        while work:
            fr = work[-1]
            v, i = fr
            if i < st[v + 1]:
                fr[1] = i + 1
                w = adj[i]
                if index[w] == -1:
                    index[w] = low[w] = nxt
                    nxt += 1
                    stack.append(w)
                    onstack[w] = 1
                    work.append([w, st[w]])
                elif onstack[w] and index[w] < low[v]:
                    low[v] = index[w]
            else:
                work.pop()
                if work:
                    u = work[-1][0]
                    if low[v] < low[u]:
                        low[u] = low[v]
                if low[v] == index[v]:
                    while True:
                        w = stack.pop()
                        onstack[w] = 0
                        comp[w] = ncomp
                        if w == v:
                            break
                    ncomp += 1
    return np.asarray(comp)


def build_graph(mode, W):
    t0 = time.time()
    ids, lat, lon, off, tags = W['ids'], W['lat'], W['lon'], W['off'], W['tags']
    strings = Strings()
    sel, attrs, keys = [], [], {}
    for i, t in enumerate(tags):
        a = classify(mode, t)
        if a is None:
            continue
        cls, fwd, bwd, rbt, cost, infra, toll = a
        name = strings.get(t.get('name'))
        ref = strings.get(t.get('ref'))
        key = keys.setdefault((cls, name, ref, rbt, infra, toll), len(keys))
        sel.append(i)
        attrs.append((key, fwd, bwd, cost))
    sel = np.asarray(sel, np.int64)
    A = np.asarray(attrs, np.float64)
    way_key, way_fwd, way_bwd, way_cost = A[:, 0].astype(np.int64), A[:, 1].astype(np.int8), \
        A[:, 2].astype(np.int8), A[:, 3]
    key_list = [None] * len(keys)
    for k, v in keys.items():
        key_list[v] = k
    nsel = len(sel)
    starts, lens = off[sel], off[sel + 1] - off[sel]
    total = int(lens.sum())
    first = np.concatenate([[0], np.cumsum(lens)[:-1]])
    pos = np.repeat(starts - first, lens) + np.arange(total)
    way_of = np.repeat(np.arange(nsel), lens)
    nid, plat, plon = ids[pos], lat[pos], lon[pos]

    # junctions: nodes used twice or more, plus way ends
    _, inv, cnt = np.unique(nid, return_inverse=True, return_counts=True)
    is_v = cnt[inv] >= 2
    is_v[first] = True
    is_v[first + lens - 1] = True
    same = np.zeros(total, bool)
    same[:-1] = way_of[:-1] == way_of[1:]
    step = np.zeros(total)
    step[:-1] = np.where(same[:-1], hav_m(plat[:-1], plon[:-1], plat[1:], plon[1:]), 0.0)
    cum = np.concatenate([[0.0], np.cumsum(step)])[:-1]          # cum[j] = distance from global start to j

    vp = np.nonzero(is_v)[0]
    ok = way_of[vp[:-1]] == way_of[vp[1:]]
    s_start, s_end = vp[:-1][ok], vp[1:][ok]
    keep = ~((nid[s_start] == nid[s_end]) & (cum[s_end] - cum[s_start] < 0.5))
    s_start, s_end = s_start[keep], s_end[keep]
    s_way = way_of[s_start]
    nseg = len(s_start)

    # dense vertex ids for segment ends, degree and contractibility
    vkeys, vinv = np.unique(np.concatenate([nid[s_start], nid[s_end]]), return_inverse=True)
    su, sv = vinv[:nseg], vinv[nseg:]
    nv0 = len(vkeys)
    inc_v = np.concatenate([su, sv])
    inc_s = np.concatenate([np.arange(nseg), np.arange(nseg)])
    inc_e = np.concatenate([np.zeros(nseg, np.int8), np.ones(nseg, np.int8)])
    order = np.argsort(inc_v, kind='stable')
    inc_v, inc_s, inc_e = inc_v[order], inc_s[order], inc_e[order]
    deg = np.bincount(inc_v, minlength=nv0)
    gstart = np.concatenate([[0], np.cumsum(deg)[:-1]])
    d2 = np.nonzero(deg == 2)[0]
    p = gstart[d2]
    s1, e1, s2, e2 = inc_s[p], inc_e[p], inc_s[p + 1], inc_e[p + 1]
    w1, w2 = s_way[s1], s_way[s2]
    f1 = np.where(e1 == 1, way_fwd[w1], way_bwd[w1])
    b1 = np.where(e1 == 1, way_bwd[w1], way_fwd[w1])
    f2 = np.where(e2 == 0, way_fwd[w2], way_bwd[w2])
    b2 = np.where(e2 == 0, way_bwd[w2], way_fwd[w2])
    compat = (s1 != s2) & (way_key[w1] == way_key[w2]) & (f1 == f2) & (b1 == b2)
    real = np.ones(nv0, bool)
    real[d2[compat]] = False
    incA = np.full(nv0, -1, np.int64)
    incB = np.full(nv0, -1, np.int64)
    incA[d2], incB[d2] = s1, s2

    # walk chains real -> real through contractible vertices
    su_l, sv_l, real_l, ia, ib = su.tolist(), sv.tolist(), real.tolist(), incA.tolist(), incB.tolist()
    used = bytearray(nseg)
    chains = []                                   # [(seg, rev), ...]

    def walk(s, rev):
        parts = []
        while True:
            used[s] = 1
            parts.append((s, rev))
            w = su_l[s] if rev else sv_l[s]
            if real_l[w]:
                return parts
            a, b = ia[w], ib[w]
            s = b if a == s else a
            rev = sv_l[s] == w
    for s in range(nseg):
        if used[s]:
            continue
        if real_l[su_l[s]]:
            chains.append(walk(s, False))
        elif real_l[sv_l[s]]:
            chains.append(walk(s, True))
    for s in range(nseg):                          # pure cycles of contractible vertices
        if not used[s]:
            real_l[su_l[s]] = True
            chains.append(walk(s, False))

    # flatten chains into point index lists (positions into the way arrays)
    cpos, coff, cway, crev = [], [0], [], []
    for parts in chains:
        for j, (s, rev) in enumerate(parts):
            a, b = int(s_start[s]), int(s_end[s])
            rng = range(b, a - 1, -1) if rev else range(a, b + 1)
            if j:
                rng = rng[1:]
            cpos.extend(rng)
        coff.append(len(cpos))
        cway.append(int(s_way[parts[0][0]]))
        crev.append(parts[0][1])
    cpos = np.asarray(cpos, np.int64)
    coff = np.asarray(coff, np.int64)
    nch = len(chains)
    cway = np.asarray(cway, np.int64)
    crev = np.asarray(crev, bool)
    # per flat point: distance / weight from chain start
    # (consecutive flat points can come from different ways where chain parts join, so measure
    # them directly; the step belongs to the way of its second point)
    st = hav_m(plat[cpos[:-1]], plon[cpos[:-1]], plat[cpos[1:]], plon[cpos[1:]])
    wst = st * way_cost[way_of[cpos[1:]]]
    chain_of = np.repeat(np.arange(nch), np.diff(coff))
    cross = chain_of[:-1] != chain_of[1:]
    st[cross] = 0
    wst[cross] = 0
    ccum = np.concatenate([[0.0], np.cumsum(st)])
    cwcum = np.concatenate([[0.0], np.cumsum(wst)])

    # cut chains into edges
    clen = ccum[coff[1:] - 1] - ccum[coff[:-1]]
    npts = np.diff(coff)
    loop = nid[cpos[coff[:-1]]] == nid[cpos[coff[1:] - 1]]
    need = (clen > EDGE_CAP_M) | (npts > EDGE_MAX_PTS) | loop
    ea, eb, ec = [], [], []
    simple = np.nonzero(~need)[0]
    ea.append(coff[simple]); eb.append(coff[simple + 1] - 1); ec.append(simple)
    xa, xb, xc = [], [], []
    for c in np.nonzero(need)[0].tolist():
        a, b = int(coff[c]), int(coff[c + 1]) - 1
        n = b - a + 1
        L = clen[c]
        k = max(int(math.ceil(L / EDGE_CAP_M)), int(math.ceil((n - 1) / EDGE_MAX_PTS)), 2 if loop[c] else 1)
        if n < 3 and k > 1:
            continue                                # 2-point loop: nothing to keep
        targets = ccum[a] + L * np.arange(1, k) / k
        cuts = np.searchsorted(ccum[a:b + 1], targets) + a
        cuts = sorted(set(int(x) for x in np.clip(cuts, a + 1, b - 1)))
        bounds = [a] + cuts + [b]
        for x, y in zip(bounds[:-1], bounds[1:]):
            xa.append(x); xb.append(y); xc.append(c)
    ea = np.concatenate(ea + [np.asarray(xa, np.int64)])
    eb = np.concatenate(eb + [np.asarray(xb, np.int64)])
    ec = np.concatenate(ec + [np.asarray(xc, np.int64)])

    e_len = ccum[eb] - ccum[ea]
    e_w = cwcum[eb] - cwcum[ea]
    e_way = cway[ec]
    e_rev = crev[ec]
    e_fwd = np.where(e_rev, way_bwd[e_way], way_fwd[e_way])
    e_bwd = np.where(e_rev, way_fwd[e_way], way_bwd[e_way])
    ukey, vkey = nid[cpos[ea]], nid[cpos[eb]]
    ne0 = len(ea)
    # OSM way of the first and the last segment (a contracted edge can span several ways; the
    # step into a point belongs to that point's way), for turn restrictions at the end vertices
    wid_sel = W['wid'][sel]
    e_wend = np.stack([wid_sel[way_of[cpos[ea + 1]]], wid_sel[way_of[cpos[eb]]]], axis=1)

    # largest strongly connected component (directed by the mode's oneway rules), so every
    # snapped edge can be both reached and left
    vk, vin = np.unique(np.concatenate([ukey, vkey]), return_inverse=True)
    eu, ev = vin[:ne0], vin[ne0:]
    fw, bw = e_fwd.astype(bool), e_bwd.astype(bool)
    comp = scc(len(vk), np.concatenate([eu[fw], ev[bw]]), np.concatenate([ev[fw], eu[bw]]))
    big = np.bincount(comp).argmax()
    ekeep = (comp[eu] == big) & (comp[ev] == big)
    n_drop_v = int((comp != big).sum())
    sel_e = np.nonzero(ekeep)[0]
    log(f'{mode}: {len(sel)} ways, {nseg} raw segments, {nch} chains, {ne0} edges; '
        f'largest strongly connected component keeps {len(sel_e)} edges, drops {n_drop_v} vertices '
        f'({time.time() - t0:.0f}s)')

    G = dict(mode=mode, strings=strings, key_list=key_list, cpos=cpos, ccum=ccum,
             plat=plat, plon=plon, nid=nid,
             ea=ea[sel_e], eb=eb[sel_e], e_len=e_len[sel_e], e_w=e_w[sel_e], e_way=e_way[sel_e],
             e_fwd=e_fwd[sel_e], e_bwd=e_bwd[sel_e], e_wend=e_wend[sel_e], way_key=way_key, way_cost=way_cost, nways=len(sel),
             n_islands=n_drop_v)
    return G


# ---------------------------------------------------------------- pack writer

HDR = struct.Struct('<4sHHBBBBffIIIIIIIIIIiiHHHHffIIIffII16x')
assert HDR.size == 128, HDR.size
VREC = np.dtype([('lat', '<i4'), ('lon', '<i4'), ('first', '<u2'), ('n', 'u1'), ('lvl', 'u1')])
AREC = np.dtype([('t', '<u4'), ('e', '<u4'), ('w', '<u2'), ('dlat', '<i2'), ('dlon', '<i2'), ('info', 'u1'),
                 ('brg', 'u1')])
EHDR = struct.Struct('<IIIIHHBBHii')
assert VREC.itemsize == 12 and AREC.itemsize == 16 and EHDR.size == 32
GRID_DLAT, GRID_DLON = 250, 350        # 1e-5 deg: ~278 m x ~282 m at 43.5 N


def reach_code(r):
    """metres -> u8 code, rounding up (0 = no reach, 255 = unbounded)."""
    r = np.asarray(r, np.float64)
    k = np.ceil(np.log(np.maximum(r, 1e-3) / REACH_BASE) / np.log(REACH_GROWTH)).astype(np.int64) + 1
    k = np.clip(k, 1, 255)
    return np.where(r <= 0, 0, k)


def reach_of_code(k):
    k = np.asarray(k)
    return np.where(k == 0, 0.0, np.where(k == 255, np.inf, REACH_BASE * REACH_GROWTH ** (k - 1.0)))


def compute_reach(nv, nstates, st_v, s, d, w, ln, hil, nsrc, threads):
    """Sampled vertex reach in metres (scripts/route_reach.c): nsrc Dijkstra trees from sources
    spread along the Hilbert order, i.e. evenly over the vertices (denser where roads are).
    The graph is over search states (state i < nv = vertex i; the rest are the per-arc states
    turn restrictions add, st_v = their vertex); a vertex's reach is the largest of its states'."""
    exe = P('work', 'route_reach')
    srcc = os.path.join(HERE, 'route_reach.c')
    if not os.path.exists(exe) or os.path.getmtime(exe) < os.path.getmtime(srcc):
        subprocess.run(['cc', '-O2', '-o', exe, srcc, '-lpthread'], check=True)
    s, d, w, ln = s.astype('<u4'), d.astype('<u4'), w.astype('<u4'), ln.astype('<f4')
    order = np.argsort(hil, kind='stable')
    src = order[np.linspace(0, nv - 1, min(nsrc, nv)).astype(np.int64)].astype('<u4')
    gfile, rfile = P('work', 'reach_graph.bin'), P('work', 'reach.f32')
    with open(gfile, 'wb') as f:
        f.write(struct.pack('<II', nstates, len(s)))
        for a in (s, d, w, ln):
            f.write(a.tobytes())
        f.write(struct.pack('<I', len(src)))
        f.write(src.tobytes())
    t0 = time.time()
    subprocess.run([exe, gfile, rfile, str(threads)], check=True, stderr=subprocess.DEVNULL)
    rs = np.fromfile(rfile, '<f4').astype(np.float64)
    reach = np.zeros(nv)
    np.maximum.at(reach, st_v, rs)
    os.remove(gfile)
    log(f'reach: {len(src)} trees in {time.time() - t0:.0f}s; vertices with reach >= 1/5/25/100 km: '
        f'{(reach >= 1000).sum()}/{(reach >= 5000).sum()}/{(reach >= 25000).sum()}/{(reach >= 100000).sum()}')
    return reach                     # stored raw; the margin is applied on the device


def write_pack(G, path):
    mode = G['mode']
    t0 = time.time()
    cpos, ccum, plat, plon, nid = G['cpos'], G['ccum'], G['plat'], G['plon'], G['nid']
    ea, eb = G['ea'], G['eb']
    ne = len(ea)
    key_list, way_key = G['key_list'], G['way_key']
    ekey = np.asarray([key_list[k] for k in way_key[G['e_way']].tolist()], np.int64).reshape(-1, 6)
    e_cls, e_name, e_ref, e_rbt, e_infra, e_toll = (ekey[:, i] for i in range(6))

    # weights
    if mode == 'car':
        wt = np.maximum(1, np.round(G['e_w'])).astype(np.int64)    # e_w already in 0.1 s
    else:
        wt = np.maximum(1, np.round(G['e_w'])).astype(np.int64)
    assert wt.max() < 65536 and G['e_len'].max() < 65536, (wt.max(), G['e_len'].max())
    elen = np.round(G['e_len']).astype(np.int64)

    # vertices
    ukey, vkey = nid[cpos[ea]], nid[cpos[eb]]
    vk, vin = np.unique(np.concatenate([ukey, vkey]), return_inverse=True)
    eu, ev = vin[:ne], vin[ne:]
    nv = len(vk)
    vpos = np.zeros(nv, np.int64)
    vpos[eu] = cpos[ea]
    vpos[ev] = cpos[eb]
    vlat5 = np.round(plat[vpos] * 1e5).astype(np.int64)
    vlon5 = np.round(plon[vpos] * 1e5).astype(np.int64)
    efw, ebw = G['e_fwd'].astype(np.int64), G['e_bwd'].astype(np.int64)

    # bearings ~15 m out from each end
    fa = np.clip(np.searchsorted(ccum, ccum[ea] + 15.0), ea + 1, eb)
    fb = np.clip(np.searchsorted(ccum, ccum[eb] - 15.0, side='right') - 1, ea, eb - 1)
    brg_a = bearing_u8(plat[cpos[ea]], plon[cpos[ea]], plat[cpos[fa]], plon[cpos[fa]])
    brg_b = bearing_u8(plat[cpos[eb]], plon[cpos[eb]], plat[cpos[fb]], plon[cpos[fb]])

    # arcs: one per edge end (arc j < ne: edge j at its a end, else edge j - ne at its b end)
    a_src = np.concatenate([eu, ev])
    a_dst = np.concatenate([ev, eu])
    a_edge = np.concatenate([np.arange(ne), np.arange(ne)])
    a_out = np.concatenate([efw, ebw])
    a_in = np.concatenate([ebw, efw])
    a_brg = np.concatenate([brg_a, brg_b])
    a_side = np.concatenate([np.zeros(ne, np.int64), np.ones(ne, np.int64)])

    # turn restrictions (car, bike), on these arc numbers
    rr, rstats = {}, None
    if G.get('restrictions') is not None:
        rr, rstats = resolve_restrictions(mode, G['restrictions'], G['area_ids'], vk, a_src, a_edge, a_side,
                                          a_out, a_in, a_brg, G['e_wend'])
        log(f'{mode}: restrictions {json.dumps(rstats)}')

    if G['reach_sources'] > 0:
        # on the graph the device searches: restrictions can force detours onto small roads, so
        # reach is computed with them (one extra state per restricted arrival)
        nst, st_v, ts, td, tj = restricted_state_graph(nv, ne, rr, a_src, a_dst, a_out)
        reach = compute_reach(nv, nst, st_v, ts, td, wt[a_edge[tj]], G['e_len'][a_edge[tj]],
                              hilbert_ll(plat[vpos], plon[vpos]), G['reach_sources'], G['threads'])
        vcode = reach_code(reach)
        rq = reach_of_code(vcode)
        vband = np.select([rq >= REACH_BANDS[0], rq >= REACH_BANDS[1], rq >= REACH_BANDS[2]], [0, 1, 2], 3)
    else:
        reach = None
        vcode = np.full(nv, 255, np.int64)
        vband = np.zeros(nv, np.int64)
    vorder = np.lexsort((hilbert_ll(plat[vpos], plon[vpos]), vband))

    rank = np.empty(nv, np.int64)
    rank[vorder] = np.arange(nv)
    a_ord = np.lexsort((-vcode[a_dst], rank[a_src]))
    a_pos = np.empty(len(a_ord), np.int64)              # built arc number -> position in the pack
    a_pos[a_ord] = np.arange(len(a_ord))
    a_src, a_dst, a_edge, a_out, a_in, a_brg = (x[a_ord] for x in (a_src, a_dst, a_edge, a_out, a_in, a_brg))
    vdeg = np.bincount(a_src, minlength=nv)
    assert vdeg.max() < 256

    # block packing (greedy, a reach-band change starts a block)
    sizes = 12 + 16 * vdeg[vorder]
    lv = vband[vorder].tolist()
    blk = np.empty(nv, np.int64)
    slot = np.empty(nv, np.int64)
    b, used, s, prev = 0, 8, 0, None
    for i, sz in enumerate(sizes.tolist()):
        if used + sz > BLOCK or s == 255 or (prev is not None and lv[i] != prev):
            b += 1
            used, s = 8, 0
        blk[i], slot[i] = b, s
        used += sz
        s += 1
        prev = lv[i]
    nblocks = b + 1
    assert nblocks < 65536, 'vertex ids are 24-bit (16-bit block + 8-bit slot)'
    vid = np.empty(nv, np.int64)
    vid[vorder] = (blk << 8) | slot

    # restriction records with arc indices at the via vertex, and the flag on the arc at the far
    # end of each from arc's edge (arriving over it needs a per-arc search state)
    a_flag = np.zeros(len(a_src), np.int64)
    restr = []
    if rr:
        arc_first_v = np.zeros(nv, np.int64)
        arc_first_v[vorder] = np.concatenate([[0], np.cumsum(vdeg[vorder])[:-1]])
        for (v, f), (rs, _) in rr.items():
            idx = lambda j: int(a_pos[j] - arc_first_v[v])
            for t, k in rs:
                restr.append((int(vid[v]), idx(f), idx(t), k))
            a_flag[a_pos[f + ne if f < ne else f - ne]] = 1
        restr.sort()
        assert all(0 <= x[1] < 255 and 0 <= x[2] < 255 for x in restr)

    # edge records, Hilbert order by midpoint
    mid = (ea + eb) // 2
    eord = np.argsort(hilbert_ll(plat[cpos[mid]], plon[cpos[mid]]), kind='stable')
    enpts = (eb - ea + 1)
    esize = 32 + 4 * (enpts - 1)
    edges_off = (1 + nblocks) * BLOCK
    eoff = np.empty(ne, np.int64)
    eoff[eord] = edges_off + np.concatenate([[0], np.cumsum(esize[eord])[:-1]])
    edges_len = int(esize.sum())
    assert edges_off + edges_len < 2 ** 32

    flags = (efw * FLAG_FWD) | (ebw * FLAG_BWD) | (e_rbt * FLAG_RBT) | (e_infra * FLAG_INFRA) | (e_toll * FLAG_TOLL)
    lat5 = np.round(plat * 1e5).astype(np.int64)
    lon5 = np.round(plon * 1e5).astype(np.int64)
    ebuf = bytearray(edges_len)
    vid_l, eu_l, ev_l = vid.tolist(), eu.tolist(), ev.tolist()
    for e in eord.tolist():
        a, b2 = int(ea[e]), int(eb[e])
        pp = cpos[a:b2 + 1]
        la, lo = lat5[pp], lon5[pp]
        dla, dlo = np.diff(la), np.diff(lo)
        assert np.abs(dla).max(initial=0) < 32768 and np.abs(dlo).max(initial=0) < 32768
        o = int(eoff[e]) - edges_off
        EHDR.pack_into(ebuf, o, vid_l[eu_l[e]], vid_l[ev_l[e]], int(e_name[e]), int(e_ref[e]), int(elen[e]),
                       int(wt[e]), int(e_cls[e]), int(flags[e]), b2 - a + 1, int(la[0]), int(lo[0]))
        d = np.empty((b2 - a, 2), '<i2')
        d[:, 0], d[:, 1] = dla, dlo
        ebuf[o + 32:o + 32 + d.nbytes] = d.tobytes()

    # graph blocks
    gbuf = bytearray(nblocks * BLOCK)
    va = np.zeros(nv, VREC)
    vs = vorder
    va['lat'], va['lon'] = vlat5[vs], vlon5[vs]
    va['n'], va['lvl'] = vdeg[vs], vcode[vs]
    arc = np.zeros(len(a_src), AREC)
    arc['t'] = vid[a_dst] | (vcode[a_dst] << 24)
    arc['e'] = eoff[a_edge] | a_flag         # offsets are 4-byte aligned; bit 0 = arrival is restricted
    arc['w'] = wt[a_edge]
    arc['dlat'] = vlat5[a_dst] - vlat5[a_src]
    arc['dlon'] = vlon5[a_dst] - vlon5[a_src]
    assert np.abs(vlat5[a_dst] - vlat5[a_src]).max() < 32768 and np.abs(vlon5[a_dst] - vlon5[a_src]).max() < 32768
    arc['info'] = e_cls[a_edge] | (a_out << 5) | (a_in << 6) | (e_rbt[a_edge] << 7)
    arc['brg'] = a_brg
    arc_first = np.concatenate([[0], np.cumsum(vdeg[vs])[:-1]])   # arcs are sorted by vertex rank
    blk_start_v = np.searchsorted(blk, np.arange(nblocks))
    blk_end_v = np.concatenate([blk_start_v[1:], [nv]])
    for k in range(nblocks):
        v0, v1 = int(blk_start_v[k]), int(blk_end_v[k])
        a0 = int(arc_first[v0])
        a1 = int(arc_first[v1 - 1] + vdeg[vs[v1 - 1]])
        vv = va[v0:v1].copy()
        vv['first'] = arc_first[v0:v1] - a0
        o = k * BLOCK
        struct.pack_into('<HHI', gbuf, o, v1 - v0, a1 - a0, 0)
        vb = vv.tobytes()
        gbuf[o + 8:o + 8 + len(vb)] = vb
        ab = arc[a0:a1].tobytes()
        p0 = o + 8 + len(vb)
        assert p0 + len(ab) <= o + BLOCK
        gbuf[p0:p0 + len(ab)] = ab

    # strings
    sbuf = bytes(G['strings'].buf)
    strings_off = (edges_off + edges_len + 3) & ~3

    # snap grid over every polyline step
    glat0 = int(lat5[cpos].min()) - 10
    glon0 = int(lon5[cpos].min()) - 10
    rows = int((lat5[cpos].max() - glat0) // GRID_DLAT) + 1
    cols = int((lon5[cpos].max() - glon0) // GRID_DLON) + 1
    assert rows < 65536 and cols < 65536
    e_of_pt = np.repeat(np.arange(ne), enpts - 1)
    p0 = np.concatenate([np.arange(a, b2) for a, b2 in zip(ea.tolist(), eb.tolist())]) if ne else np.zeros(0, int)
    q0, q1 = cpos[p0], cpos[p0 + 1]
    r0 = (np.minimum(lat5[q0], lat5[q1]) - glat0) // GRID_DLAT
    r1 = (np.maximum(lat5[q0], lat5[q1]) - glat0) // GRID_DLAT
    c0 = (np.minimum(lon5[q0], lon5[q1]) - glon0) // GRID_DLON
    c1 = (np.maximum(lon5[q0], lon5[q1]) - glon0) // GRID_DLON
    one = (r0 == r1) & (c0 == c1)
    cells = [r0[one] * cols + c0[one]]
    cedges = [e_of_pt[one]]
    for i in np.nonzero(~one)[0].tolist():
        rr = np.arange(r0[i], r1[i] + 1)
        cc = np.arange(c0[i], c1[i] + 1)
        cl = (rr[:, None] * cols + cc[None, :]).ravel()
        cells.append(cl)
        cedges.append(np.full(len(cl), e_of_pt[i]))
    cells = np.concatenate(cells)
    cedges = np.concatenate(cedges)
    pair = np.unique(cells * (1 << 24) + cedges)
    pc, pe = pair >> 24, pair & ((1 << 24) - 1)
    lst = eoff[pe]
    o2 = np.lexsort((lst, pc))
    pc, lst = pc[o2], lst[o2]
    ncell = rows * cols
    cstart = np.searchsorted(pc, np.arange(ncell + 1)).astype('<u4')
    grid_off = (strings_off + len(sbuf) + 3) & ~3
    grid_list_off = grid_off + 4 * (ncell + 1)
    restr_off = grid_list_off + 4 * len(lst)
    rbuf = np.zeros(len(restr), np.dtype([('via', '<u4'), ('f', 'u1'), ('t', 'u1'), ('k', 'u1'), ('z', 'u1')]))
    if restr:
        ra = np.asarray(restr, np.int64)
        rbuf['via'], rbuf['f'], rbuf['t'], rbuf['k'] = ra[:, 0], ra[:, 1], ra[:, 2], ra[:, 3]
        assert (np.diff(ra[:, 0]) >= 0).all()
    meta_off = restr_off + rbuf.nbytes
    version = 2 if restr else 1
    if not restr:
        restr_off = 0

    if mode == 'car':
        vmax = 36.0 / G['way_cost'].min()               # km/h of the fastest way
        h_scale = 36.0 / vmax / 1.0                     # 0.1 s per metre at v_max
        unit, speed = 0, 0.0
    elif mode == 'foot':
        h_scale, unit, speed = 1.0, 1, 1.33
    else:
        h_scale, unit, speed = BIKE_MIN_FACTOR, 1, 4.4
    rb = (REACH_BASE, REACH_GROWTH, REACH_MUL, REACH_ADD) if reach is not None else (0.0, 0.0, 0.0, 0.0)
    cls_hist = np.bincount(e_cls, weights=G['e_len'], minlength=len(CLASSES))
    meta = json.dumps({
        'name': f'{TITLE} routing ({mode})', 'region': NAME, 'mode': mode, 'attribution': ATTRIBUTION,
        'license': 'ODbL-1.0', 'source': f'Geofabrik {SRC}', 'bbox_swne': BBOX,
        'vertices': nv, 'edges': ne, 'arcs': int(len(a_src)), 'graph_blocks': nblocks,
        'classes': CLASSES, 'class_km': {CLASSES[i]: round(float(cls_hist[i]) / 1000, 1)
                                         for i in range(len(CLASSES)) if cls_hist[i]},
        'h_scale': h_scale, 'reach': dict(zip(('base_m', 'growth', 'mul', 'add_m'), rb)),
        'reach_sources': G['reach_sources'] if reach is not None else 0,
        **({'turn_restrictions': rstats} if rstats is not None else {}),
        'generator': 'scripts/gen_route_pack.py', 'created': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
    }, separators=(',', ':'), ensure_ascii=False).encode()
    file_size = meta_off + len(meta)
    assert file_size < 2 ** 32
    hdr = HDR.pack(b'BRPK', version, 128, MODE_ID[mode], 12, unit, 0, h_scale, speed, 1, nblocks, nv, ne,
                   edges_off, edges_len, strings_off, len(sbuf), grid_off, grid_list_off, glat0, glon0,
                   GRID_DLAT, GRID_DLON, rows, cols, rb[0], rb[1], meta_off, len(meta), file_size,
                   rb[2], rb[3], restr_off, len(restr))
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(hdr + bytes(BLOCK - len(hdr)))
        f.write(gbuf)
        assert f.tell() == edges_off
        f.write(ebuf)
        f.write(bytes(strings_off - f.tell()))
        f.write(sbuf)
        f.write(bytes(grid_off - f.tell()))
        f.write(cstart.tobytes())
        f.write(lst.astype('<u4').tobytes())
        f.write(rbuf.tobytes())
        assert f.tell() == meta_off
        f.write(meta)
    os.replace(tmp, path)
    arcs_per_v = len(a_src) / nv
    log(f'{mode}: wrote {path} {file_size / 1e6:.1f} MB in {time.time() - t0:.0f}s')
    stats = dict(mode=mode, ways=G['nways'], vertices=nv, edges=ne, arcs=int(len(a_src)),
                 arcs_per_vertex=round(arcs_per_v, 2), oneway_edges=int(((efw == 0) | (ebw == 0)).sum()),
                 graph_blocks=nblocks, graph_mb=round(nblocks * BLOCK / 1e6, 1),
                 band_blocks={f'>={int(t / 1000)}km' if i < 3 else 'rest': int(len(set(blk[vband[vorder] == i].tolist())))
                              for i, t in enumerate(list(REACH_BANDS) + [0])},
                 band_vertices=[int((vband == i).sum()) for i in range(4)],
                 edges_mb=round(edges_len / 1e6, 1), strings_kb=round(len(sbuf) / 1e3), names=len(G['strings'].ids),
                 grid=f'{rows}x{cols}', grid_mb=round((meta_off - grid_off) / 1e6, 1),
                 shape_pts=int(enpts.sum()), file_mb=round(file_size / 1e6, 1), islands_dropped=G['n_islands'],
                 version=version, restriction_records=len(restr))
    print(json.dumps(stats))
    return stats


# ---------------------------------------------------------------- preview

def stage_preview(args):
    """Draw each route the host test exported (preview/routes/*.json) over the day map pack."""
    import glob
    import importlib.util
    from PIL import Image, ImageDraw
    spec = importlib.util.spec_from_file_location('gmp', os.path.join(HERE, 'gen_map_pack.py'))
    gmp = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gmp)
    pk = gmp.Pack(P('out', f'{NAME}-day.tpk'))
    cache = {}

    def tile(z, x, y):
        if (z, x, y) not in cache:
            cache[(z, x, y)] = pk.tile(z, x, y)
        return cache[(z, x, y)]
    W, H = 900, 900
    for fn in sorted(glob.glob(P('preview', 'routes', '*.json'))):
        r = json.load(open(fn))
        pts = np.asarray(r['pts'], np.float64)
        if not len(pts):
            continue
        la0, la1, lo0, lo1 = pts[:, 0].min(), pts[:, 0].max(), pts[:, 1].min(), pts[:, 1].max()
        z = 16
        while z > 9:
            k = 256 * (1 << z)
            if (float(gmp.lon2u(lo1)) - float(gmp.lon2u(lo0))) * k < W - 120 and \
                    (float(gmp.lat2v(la0)) - float(gmp.lat2v(la1))) * k < H - 120:
                break
            z -= 1
        k = 256 * (1 << z)
        cx = (float(gmp.lon2u(lo0)) + float(gmp.lon2u(lo1))) / 2 * k
        cy = (float(gmp.lat2v(la0)) + float(gmp.lat2v(la1))) / 2 * k
        left, top = int(cx) - W // 2, int(cy) - H // 2
        img = np.full((H, W, 3), 230, np.uint8)
        for ty in range(top // 256, (top + H - 1) // 256 + 1):
            for tx in range(left // 256, (left + W - 1) // 256 + 1):
                im = tile(z, tx, ty)
                if im is None and z > 9:
                    par = tile(z - 1, tx >> 1, ty >> 1)
                    if par is not None:
                        im = par[(ty & 1) * 128:(ty & 1) * 128 + 128, (tx & 1) * 128:(tx & 1) * 128 + 128]
                        im = im.repeat(2, 0).repeat(2, 1)
                if im is None:
                    continue
                ox, oy = tx * 256 - left, ty * 256 - top
                sx0, sy0, sx1, sy1 = max(0, -ox), max(0, -oy), min(256, W - ox), min(256, H - oy)
                img[oy + sy0:oy + sy1, ox + sx0:ox + sx1] = im[sy0:sy1, sx0:sx1]
        pil = Image.fromarray(img)
        dr = ImageDraw.Draw(pil)

        def xy(la, lo):
            return float(gmp.lon2u(lo)) * k - left, float(gmp.lat2v(la)) * k - top
        line = [xy(a, b) for a, b in pts]
        col = {'car': (40, 70, 220), 'foot': (200, 40, 160), 'bike': (0, 150, 70)}.get(r.get('mode'), (220, 0, 0))
        dr.line(line, fill=(255, 255, 255), width=8, joint='curve')
        dr.line(line, fill=col, width=5, joint='curve')
        if 'infra' in r:   # bike: cycle-infrastructure stretches in a lighter green overlay
            seg = []
            for (a, b), f in zip(pts, r['infra'] + [0]):
                if f:
                    seg.append(xy(a, b))
                elif seg:
                    seg.append(xy(a, b))
                    dr.line(seg, fill=(120, 230, 120), width=2)
                    seg = []
        for s in r.get('steps', []):
            x, y = xy(*s['at'])
            dr.ellipse([x - 4, y - 4, x + 4, y + 4], fill=(255, 255, 255), outline=(0, 0, 0))
        for (a, b), c in ((pts[0], (0, 160, 0)), (pts[-1], (210, 0, 0))):
            x, y = xy(a, b)
            dr.ellipse([x - 8, y - 8, x + 8, y + 8], fill=c, outline=(255, 255, 255), width=2)
        dr.rectangle([0, 0, W, 22], fill=(255, 255, 255))
        dr.text((6, 5), f"{r['name']}  z{z}  {r.get('summary', '')}", fill=(0, 0, 0))
        out = fn[:-5] + '.png'
        pil.save(out)
        log('preview:', out)


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('stages', nargs='*', default=['all'], help='all | parse | restrictions | car | foot | bike | preview')
    ap.add_argument('--region', default='ontario', help='a region of scripts/map_regions.py')
    ap.add_argument('--force', action='store_true', help='redo the cached parse')
    ap.add_argument('--reach-sources', type=int, default=12000,
                    help='shortest-path trees sampled for reach (0 = no reach data, plain A* on the device)')
    ap.add_argument('--no-restrictions', action='store_true', help='write version 1 packs without turn restrictions')
    ap.add_argument('--threads', type=int, default=max(1, (os.cpu_count() or 4) - 1))
    args = ap.parse_args()
    use_region(args.region)
    stages = ['parse', *MODES] if args.stages == ['all'] else args.stages
    W = R = None
    allstats = []
    for s in stages:
        if s == 'parse':
            stage_parse(args)
        elif s in MODES:
            if W is None:
                stage_parse(args)
                with open(P('work', 'route_ways.pkl'), 'rb') as f:
                    W = pickle.load(f)
                if 'wid' not in W:                      # cache from before way ids were kept
                    log('parse: cache has no way ids, parsing again')
                    stage_parse(args, again=True)
                    with open(P('work', 'route_ways.pkl'), 'rb') as f:
                        W = pickle.load(f)
            os.makedirs(P('out'), exist_ok=True)
            G = build_graph(s, W)
            G['reach_sources'], G['threads'] = args.reach_sources, args.threads
            if s in RESTR_EXCEPT and not args.no_restrictions:      # car, bike (walking has none)
                if R is None:
                    stage_restrictions(args)
                    with open(P('work', 'restrictions.pkl'), 'rb') as f:
                        R = pickle.load(f)
                G['restrictions'] = R
                G['area_ids'] = {'nodes': W['ids'], 'ways': set(W['wid'].tolist())}
            allstats.append(write_pack(G, P('out', f'{NAME}-{s}.rpk')))
            del G
        elif s == 'restrictions':
            stage_restrictions(args)
        elif s == 'preview':
            stage_preview(args)
        else:
            sys.exit(f'unknown stage {s}')
    if allstats:
        with open(P('out', 'route-stats.json'), 'w') as f:
            json.dump(allstats, f, indent=1)


if __name__ == '__main__':
    main()

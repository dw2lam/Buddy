#!/usr/bin/env python3
"""scripts/gen_map_pack.py [STAGE ...] [options]

Builds the offline map pack for the round gadget: raster tiles for a region
(scripts/map_regions.py: southern Ontario by default, --region bayarea for the
San Francisco Bay Area) in a day and a night style, each style packed into ONE
file the device reads with a single seek + read per tile.

Data: an OpenStreetMap extract from Geofabrik (ontario-latest.osm.pbf), processed
locally with osmium-tool + pyosmium. Never fetches rendered tiles from public
tile servers and never touches Overpass. Map data (c) OpenStreetMap
contributors, ODbL 1.0 - the attribution is written into every pack.

Stages (run in order by `all`; every stage is resumable / cached under WORK):
  estimate  print tile counts and raw byte estimates per zoom
  extract   osmium extract (bbox) + tags-filter      -> work/filtered.osm.pbf
  features  pyosmium -> classified geometries         -> work/features.pkl
  levels    per-zoom generalised drawables            -> work/levels/z{z}.pkl
  render    metatiles in parallel (skia, both styles) -> work/tiles/z{z}/*.pkl
  pack      one .tpk per style                         -> out/ontario-{style}.tpk
  preview   466 px round views decoded FROM the packs  -> preview/*.png
  proof     quick style check: render + encode + decode a few views, no pack

Tile codec and pack byte layout: see .mapwork/DESIGN.md (and pack_write below).

Setup (once):
  brew install osmium-tool
  python3 -m venv .mapwork/venv
  .mapwork/venv/bin/pip install osmium shapely numpy pillow skia-python
  curl -L -o .mapwork/src/ontario-latest.osm.pbf \\
      https://download.geofabrik.de/north-america/canada/ontario-latest.osm.pbf
Run:
  .mapwork/venv/bin/python scripts/gen_map_pack.py all --workers 14
  .mapwork/venv/bin/python scripts/gen_map_pack.py all --region bayarea   # needs src/norcal-latest.osm.pbf
"""
import argparse, glob, hashlib, json, math, os, pickle, struct, subprocess, sys, time
from multiprocessing import get_context

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(os.path.dirname(HERE), '.mapwork')

NAME = 'ontario'
BBOX = (42.85, -81.40, 43.95, -79.10)          # south, west, north, east
ZMIN, ZMAX = 9, 15                              # whole bbox
CORES = {                                       # extra zoom 16 over city cores
    'toronto':  (43.58, -79.64, 43.86, -79.15),
    'kitchener-waterloo': (43.38, -80.62, 43.53, -80.40),
    'london':   (42.92, -81.33, 43.05, -81.15),
    'hamilton': (43.20, -79.95, 43.29, -79.75),
}
Z16 = 16
TILE = 256
META = 8                                         # metatile = META x META tiles
ATTRIBUTION = '© OpenStreetMap contributors, ODbL 1.0 (openstreetmap.org/copyright)'
DEFAULT_VIEW = (43.6532, -79.3832, 13)           # lat, lon, zoom the app opens at
TITLE = 'Southern Ontario (London - Kitchener/Waterloo - Toronto)'
SRC = 'ontario-latest.osm.pbf'                   # in .mapwork/src
WORK_SUB = 'work'                                # this region's cache folder in .mapwork


def use_region(name):
    """Points the constants above (and VIEWS) at a region of scripts/map_regions.py."""
    sys.path.insert(0, HERE)
    from map_regions import REGIONS
    if name not in REGIONS:
        sys.exit(f'unknown region {name}: one of {", ".join(REGIONS)}')
    r = REGIONS[name]
    g = globals()
    g.update(NAME=name, BBOX=r['bbox'], CORES=r['cores'], DEFAULT_VIEW=r['view'], TITLE=r['title'],
             SRC=r['src'], WORK_SUB=r['work'], VIEWS=r['views'])

# ---------------------------------------------------------------- projection

def lon2u(lon):
    return (np.asarray(lon, dtype=np.float64) + 180.0) / 360.0


def lat2v(lat):
    r = np.radians(np.asarray(lat, dtype=np.float64))
    return (1.0 - np.log(np.tan(r) + 1.0 / np.cos(r)) / math.pi) / 2.0


def v2lat(v):
    return math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * v))))


def u2lon(u):
    return u * 360.0 - 180.0


def tile_rect(s, w, n, e, z):
    """Inclusive tile range (x0, y0, x1, y1) covering a lat/lon box."""
    k = 1 << z
    return (int(lon2u(w) * k), int(lat2v(n) * k), int(lon2u(e) * k), int(lat2v(s) * k))


def coverage():
    """[(z, x0, y0, x1, y1)] dense rectangles the pack covers."""
    rects = [(z,) + tile_rect(*BBOX, z) for z in range(ZMIN, ZMAX + 1)]
    for b in CORES.values():
        rects.append((Z16,) + tile_rect(*b, Z16))
    return rects


def coarse_bbox():
    """lat/lon box of the whole zoom-ZMIN tile coverage (what low zooms show)."""
    z, x0, y0, x1, y1 = coverage()[0]
    k = 1 << z
    return (v2lat((y1 + 1) / k) - 0.02, u2lon(x0 / k) - 0.02, v2lat(y0 / k) + 0.02, u2lon((x1 + 1) / k) + 0.02)


def fine_bbox():
    """lat/lon box of the zoom-12 coverage: detail-only classes are clipped to it."""
    x0, y0, x1, y1 = tile_rect(*BBOX, 12)
    k = 1 << 12
    return (v2lat((y1 + 1) / k) - 0.01, u2lon(x0 / k) - 0.01, v2lat(y0 / k) + 0.01, u2lon((x1 + 1) / k) + 0.01)


# ---------------------------------------------------------------- feature classes

# class -> first zoom it is drawn at. Areas first, then lines.
AREAS = {'urban': 9, 'airport': 10, 'wood': 10, 'park': 10, 'water': 9, 'building': 15}
LINES = {'river': 9, 'stream': 13, 'runway': 11, 'taxiway': 14, 'rail': 11,
         'path': 15, 'service': 14, 'minor': 12, 'tertiary': 11, 'secondary': 10,
         'primary': 9, 'hwy_link': 11, 'hwy': 9}
DETAIL_ONLY = {'building', 'path', 'service', 'minor', 'stream', 'taxiway'}
ROADS = ['path', 'service', 'minor', 'tertiary', 'secondary', 'primary', 'hwy_link', 'hwy']

# minimum polygon area (px^2 at the zoom being drawn); smaller ones are dropped
MIN_AREA = {'building': 5.0, 'water': 3.0, 'park': 6.0, 'wood': 10.0, 'urban': 24.0, 'airport': 24.0}


def area_class(t):
    b = t.get('building')
    if b and b != 'no':
        return 'building'
    nat, lu, le = t.get('natural'), t.get('landuse'), t.get('leisure')
    if nat == 'water' or lu in ('reservoir', 'basin') or t.get('waterway') in ('riverbank', 'dock'):
        return 'water'
    if nat in ('wood', 'scrub', 'wetland') or lu == 'forest':
        return 'wood'
    if le in ('park', 'garden', 'golf_course', 'recreation_ground', 'common', 'pitch', 'dog_park') or \
            lu in ('grass', 'recreation_ground', 'cemetery', 'village_green'):
        return 'park'
    if t.get('aeroway') == 'aerodrome':
        return 'airport'
    if lu in ('residential', 'commercial', 'retail', 'industrial'):
        return 'urban'
    return None


HWY = {'motorway': 'hwy', 'trunk': 'hwy', 'motorway_link': 'hwy_link', 'trunk_link': 'hwy_link',
       'primary': 'primary', 'primary_link': 'primary', 'secondary': 'secondary', 'secondary_link': 'secondary',
       'tertiary': 'tertiary', 'tertiary_link': 'tertiary', 'residential': 'minor', 'unclassified': 'minor',
       'living_street': 'minor', 'road': 'minor', 'busway': 'minor', 'service': 'service',
       'footway': 'path', 'path': 'path', 'cycleway': 'path', 'pedestrian': 'path', 'steps': 'path',
       'bridleway': 'path', 'track': 'path'}


def line_class(t):
    h = t.get('highway')
    if h:
        c = HWY.get(h)
        if not c or t.get('area') == 'yes':
            return None
        if c in ('path', 'service', 'minor') and t.get('tunnel') in ('yes', 'building_passage'):
            return None
        if c == 'service' and t.get('service') in ('parking_aisle', 'drive-through'):
            return None
        return c
    r = t.get('railway')
    if r in ('rail', 'light_rail') and not t.get('service') and t.get('tunnel') != 'yes':
        return 'rail'
    w = t.get('waterway')
    if w in ('river', 'canal'):
        return 'river'
    if w in ('stream', 'drain', 'ditch'):
        return 'stream' if t.get('tunnel') != 'culvert' else None
    a = t.get('aeroway')
    if a in ('runway', 'taxiway'):
        return a
    if t.get('natural') == 'coastline':
        return 'coast'
    return None


# ---------------------------------------------------------------- style

# Line widths in device pixels (256 px tiles), as zoom stops; interpolated
# geometrically between stops. The panel is ~265 ppi, so these are deliberately
# fat compared with web maps.
WIDTH = {
    'hwy':       {9: 1.6, 10: 2.1, 11: 2.8, 12: 3.6, 13: 4.8, 14: 6.8, 15: 9.5, 16: 14},
    'hwy_link':  {11: 1.0, 12: 1.5, 13: 2.2, 14: 3.2, 15: 4.8, 16: 7.5},
    'primary':   {9: 0.9, 10: 1.3, 11: 1.8, 12: 2.6, 13: 3.6, 14: 5.4, 15: 8.0, 16: 12},
    'secondary': {10: 0.9, 11: 1.3, 12: 2.0, 13: 3.0, 14: 4.6, 15: 7.0, 16: 10.5},
    'tertiary':  {11: 0.8, 12: 1.4, 13: 2.4, 14: 3.8, 15: 6.0, 16: 9.0},
    'minor':     {12: 0.8, 13: 1.4, 14: 2.6, 15: 4.4, 16: 7.5},
    'service':   {14: 1.0, 15: 2.2, 16: 3.8},
    'path':      {15: 1.1, 16: 1.8},
    'rail':      {11: 0.7, 12: 0.9, 13: 1.1, 14: 1.4, 15: 1.8, 16: 2.4},
    'river':     {9: 0.7, 10: 0.9, 11: 1.2, 12: 1.6, 13: 2.2, 14: 3.2, 15: 4.5, 16: 6.5},
    'stream':    {13: 0.7, 14: 1.0, 15: 1.6, 16: 2.4},
    'runway':    {11: 1.4, 12: 2.4, 13: 4.4, 14: 8.0, 15: 15, 16: 30},
    'taxiway':   {13: 1.0, 14: 2.0, 15: 3.6, 16: 7.0},
}
CASE = {12: 0.9, 13: 1.1, 14: 1.6, 15: 2.2, 16: 3.0}   # casing adds this much total width

STYLES = {
    'day': {
        'land': (246, 243, 236), 'urban': (238, 235, 229), 'airport': (233, 233, 238),
        'wood': (212, 232, 196), 'park': (196, 228, 180), 'water': (158, 204, 242),
        'building': (221, 218, 212), 'rail': (190, 186, 180), 'runway': (204, 204, 214),
        'taxiway': (204, 204, 214), 'river': (158, 204, 242), 'stream': (158, 204, 242),
        'path': (255, 255, 255), 'path_case': None,
        'service': (255, 255, 255), 'service_case': (208, 202, 192),
        'minor': (255, 255, 255), 'minor_case': (208, 202, 192),
        'tertiary': (255, 255, 255), 'tertiary_case': (208, 202, 192),
        'secondary': (255, 255, 255), 'secondary_case': (208, 202, 192),
        'primary': (255, 226, 140), 'primary_case': (228, 186, 96),
        'hwy_link': (250, 180, 76), 'hwy_link_case': (216, 138, 52),
        'hwy': (250, 180, 76), 'hwy_case': (216, 138, 52),
        'label': (84, 80, 74), 'halo': (246, 243, 236),
    },
    'night': {
        'land': (25, 29, 38), 'urban': (31, 35, 45), 'airport': (36, 39, 50),
        'wood': (26, 41, 37), 'park': (27, 48, 40), 'water': (8, 11, 20),
        'building': (45, 50, 62), 'rail': (60, 64, 76), 'runway': (66, 70, 84),
        'taxiway': (66, 70, 84), 'river': (8, 11, 20), 'stream': (8, 11, 20),
        'path': (52, 57, 68), 'path_case': None,
        'service': (62, 67, 79), 'service_case': None,
        'minor': (74, 79, 92), 'minor_case': None,
        'tertiary': (90, 95, 108), 'tertiary_case': None,
        'secondary': (100, 105, 118), 'secondary_case': None,
        'primary': (150, 128, 84), 'primary_case': None,
        'hwy_link': (214, 150, 60), 'hwy_link_case': None,
        'hwy': (214, 150, 60), 'hwy_case': (60, 44, 28),
        'label': (186, 192, 204), 'halo': (25, 29, 38),
    },
}
STYLE_IDS = {'day': 0, 'night': 1}

# place labels: (place types, font px) per zoom; only cheap low-zoom names
LABEL_ZOOMS = {9: (('city',), 19), 10: (('city',), 20), 11: (('city', 'town'), 19), 12: (('city', 'town'), 20)}
LABEL_MIN_POP = {9: 90000, 10: 40000, 11: 9000, 12: 0}
FONT = os.path.join(WORK, 'fonts', 'NotoSans-SemiBold.ttf')   # OFL, not an Apple font


def stop_interp(stops, z):
    zs = sorted(stops)
    if z < zs[0]:
        return 0.0
    if z >= zs[-1]:
        return stops[zs[-1]] * 2 ** (z - zs[-1])
    for a, b in zip(zs, zs[1:]):
        if a <= z < b:
            t = (z - a) / (b - a)
            return stops[a] * (stops[b] / stops[a]) ** t
    return 0.0


# ---------------------------------------------------------------- paths

def P(*a):
    if a and a[0] == 'work':
        a = (WORK_SUB,) + a[1:]   # each region caches apart
    return os.path.join(WORK, *a)


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


# ---------------------------------------------------------------- estimate

def stage_estimate(args):
    total = 0
    print('zoom  tiles   raw .t4 bytes')
    for z in range(ZMIN, Z16 + 1):
        n = sum((x1 - x0 + 1) * (y1 - y0 + 1) for zz, x0, y0, x1, y1 in coverage() if zz == z)
        total += n
        print(f'{z:4d} {n:7d} {n * (34 + TILE * TILE // 2) / 1e6:10.1f} MB')
    raw = total * (34 + TILE * TILE // 2)
    print(f'total {total} tiles per style; raw 4 bpp {raw / 1e9:.2f} GB/style, {2 * raw / 1e9:.2f} GB both;'
          f' RLE typically cuts this 6-10x (see pack stats).')


# ---------------------------------------------------------------- extract

def stage_extract(args):
    src = args.pbf
    if not os.path.exists(src):
        sys.exit(f'missing {src}: download {SRC} from Geofabrik first (scripts/map_regions.py has the URL)')
    os.makedirs(P('work'), exist_ok=True)
    out = P('work', 'filtered.osm.pbf')
    if os.path.exists(out) and not args.force:
        log('extract: cached', out)
        return
    s, w, n, e = coarse_bbox()
    box = P('work', 'bbox.osm.pbf')
    log('extract: bbox', (round(s, 3), round(w, 3), round(n, 3), round(e, 3)))
    subprocess.run(['osmium', 'extract', '-b', f'{w},{s},{e},{n}', '--strategy', 'smart', '-o', box,
                    '--overwrite', src], check=True)
    filters = ['w/highway', 'w/railway', 'w/waterway', 'w/aeroway', 'a/aeroway=aerodrome',
               'w/natural=coastline', 'a/natural=water,wood,scrub,wetland', 'a/waterway=riverbank,dock',
               'a/landuse=reservoir,basin,forest,grass,recreation_ground,cemetery,village_green,'
               'residential,commercial,retail,industrial',
               'a/leisure=park,garden,golf_course,recreation_ground,common,pitch,dog_park',
               'a/building', 'n/place=city,town']
    subprocess.run(['osmium', 'tags-filter', box, *filters, '-o', out + '.tmp.pbf', '--overwrite'], check=True)
    os.replace(out + '.tmp.pbf', out)
    os.remove(box)
    log('extract: wrote', out, f'{os.path.getsize(out) / 1e6:.0f} MB')


# ---------------------------------------------------------------- features

def to_world(geoms):
    import shapely
    return shapely.transform(geoms, lambda c: np.column_stack([lon2u(c[:, 0]), lat2v(c[:, 1])]))


def coast_to_water(lines_ll, box_ll):
    """Close OSM coastline (land on the left) against the box into water polygons."""
    import shapely
    from shapely import box as sbox
    s, w, n, e = box_ll
    frame = sbox(w, s, e, n)
    merged = shapely.line_merge(shapely.multilinestrings(lines_ll), directed=True)
    parts = shapely.get_parts(shapely.intersection(merged, frame))
    parts = parts[shapely.get_type_id(parts) == 1]
    if not len(parts):
        return []
    noded = shapely.union_all(np.concatenate([parts, [frame.boundary]]))
    faces = shapely.get_parts(shapely.polygonize(shapely.get_parts(noded)))
    tree = shapely.STRtree(faces)
    votes = np.zeros(len(faces))
    for ln in parts:
        c = shapely.get_coordinates(ln)
        if len(c) < 2:
            continue
        a, b = c[:-1], c[1:]
        d = b - a
        L = np.hypot(d[:, 0], d[:, 1])
        ok = L > 1e-7
        a, d, L = a[ok], d[ok], L[ok]
        mid = a + d / 2
        rn = np.column_stack([d[:, 1], -d[:, 0]]) / L[:, None] * 1e-5   # right-hand normal
        for pts, sign in ((mid + rn, 1), (mid - rn, -1)):
            pi, fi = tree.query(shapely.points(pts), predicate='within')
            np.add.at(votes, fi, sign)
    return list(faces[votes > 0])


def stage_features(args):
    import osmium, shapely
    out = P('work', 'features.pkl')
    if os.path.exists(out) and not args.force:
        log('features: cached', out)
        return
    src = P('work', 'filtered.osm.pbf')
    fab = osmium.geom.WKBFactory()
    acc = {c: [] for c in list(AREAS) + list(LINES) + ['coast']}
    places = []
    t0 = time.time()
    n_obj = 0
    fp = osmium.FileProcessor(src).with_locations().with_areas()
    for o in fp:
        n_obj += 1
        try:
            if o.is_area():
                c = area_class(o.tags)
                if c:
                    acc[c].append(fab.create_multipolygon(o))
            elif o.is_way():
                c = line_class(o.tags)
                if c:
                    acc[c].append(fab.create_linestring(o))
            elif o.is_node():
                t = o.tags
                if 'place' in t and 'name' in t:
                    try:
                        pop = int(str(t.get('population', '0')).replace(',', '').split('.')[0] or 0)
                    except ValueError:
                        pop = 0
                    places.append((t['name'], t['place'], pop, o.location.lon, o.location.lat))
        except Exception:
            pass   # broken geometry (unclosed ring, missing node) - skip it
    log(f'features: read {n_obj} objects in {time.time() - t0:.0f}s')
    fb = fine_bbox()
    fu0, fv1, fu1, fv0 = lon2u(fb[1]), lat2v(fb[0]), lon2u(fb[3]), lat2v(fb[2])
    feats = {}
    for c, wkbs in acc.items():
        if not wkbs or c == 'coast':
            continue
        g = shapely.from_wkb(np.array(wkbs, dtype=object))
        g = g[~shapely.is_empty(g) & ~shapely.is_missing(g)]
        g = to_world(g)
        if c in DETAIL_ONLY:
            b = shapely.bounds(g)
            keep = (b[:, 2] >= fu0) & (b[:, 0] <= fu1) & (b[:, 3] >= fv0) & (b[:, 1] <= fv1)
            g = g[keep]
        feats[c] = g
        log(f'features: {c:10s} {len(g):8d}')
    if acc['coast']:
        lines = shapely.from_wkb(np.array(acc['coast'], dtype=object))
        sea = coast_to_water(lines, coarse_bbox())
        log(f'features: coastline {len(lines)} ways -> {len(sea)} water faces')
        if sea:
            feats['water'] = np.concatenate([feats.get('water', np.array([], dtype=object)), to_world(np.array(sea))])
    with open(out + '.tmp', 'wb') as f:
        pickle.dump({'feats': feats, 'places': places}, f, protocol=5)
    os.replace(out + '.tmp', out)
    log('features: wrote', out, f'{os.path.getsize(out) / 1e6:.0f} MB')


# ---------------------------------------------------------------- levels (generalised drawables)

def make_drawable(geoms, is_area):
    """Ragged numpy form: bounds (N,4); coords (M,2); offsets. No shapely objects needed to draw."""
    import shapely
    if is_area:
        geoms = shapely.get_parts(geoms)
        geoms = geoms[shapely.get_type_id(geoms) == 3]
        geoms = shapely.orient_polygons(geoms, exterior_cw=False)
    else:
        geoms = shapely.get_parts(geoms)
        geoms = geoms[shapely.get_type_id(geoms) == 1]
    geoms = geoms[~shapely.is_empty(geoms)]
    if not len(geoms):
        return None
    bounds = shapely.bounds(geoms)
    typ, coords, offs = shapely.to_ragged_array(geoms)
    d = {'bounds': bounds, 'coords': coords}
    if is_area:
        d['rings'], d['polys'] = offs[0].astype(np.int64), offs[1].astype(np.int64)
    else:
        d['lines'] = offs[0].astype(np.int64)
    return d


def stage_levels(args):
    import shapely
    os.makedirs(P('work', 'levels'), exist_ok=True)
    zooms = range(ZMIN, Z16 + 1)
    todo = [z for z in zooms if args.force or not os.path.exists(P('work', 'levels', f'z{z}.pkl'))]
    if not todo:
        log('levels: cached')
        return
    with open(P('work', 'features.pkl'), 'rb') as f:
        data = pickle.load(f)
    feats, places = data['feats'], data['places']
    for z in todo:
        t0 = time.time()
        scale = TILE * (1 << z)
        lvl = {}
        for c, zmin in list(AREAS.items()) + list(LINES.items()):
            if z < zmin or c not in feats:
                continue
            g = feats[c]
            area = c in AREAS
            if area:
                g = g[shapely.area(g) * scale * scale >= MIN_AREA.get(c, 4.0)]
            if not (c == 'building' or (z >= 15 and not area)):
                tol = (0.35 if z <= 13 else 0.25) / scale
                g = shapely.simplify(g, tol, preserve_topology=area)
            lvl[c] = make_drawable(g, area)
        lvl['_labels'] = place_labels(places, z)
        with open(P('work', 'levels', f'z{z}.pkl.tmp'), 'wb') as f:
            pickle.dump(lvl, f, protocol=5)
        os.replace(P('work', 'levels', f'z{z}.pkl.tmp'), P('work', 'levels', f'z{z}.pkl'))
        log(f'levels: z{z} ' + ' '.join(f'{c}={len(d["bounds"])}' for c, d in lvl.items() if d and c[0] != '_')
            + f' labels={len(lvl["_labels"])} ({time.time() - t0:.0f}s)')


def place_labels(places, z):
    """Greedy, collision-free label set for zoom z, in world pixel coords (deterministic)."""
    if z not in LABEL_ZOOMS:
        return []
    kinds, size = LABEL_ZOOMS[z]
    import skia
    font = skia.Font(skia.Typeface.MakeFromFile(FONT), size)
    s, w, n, e = coarse_bbox()
    cand = []
    for name, kind, pop, lon, lat in places:
        if kind not in kinds or not (s < lat < n and w < lon < e):
            continue
        if pop < LABEL_MIN_POP[z] and not (kind == 'city' and pop == 0):
            continue
        cand.append(((0 if kind == 'city' else 1), -pop, name, lon, lat))
    cand.sort()
    scale = TILE * (1 << z)
    placed, boxes = [], []
    for _, _, name, lon, lat in cand:
        x, y = float(lon2u(lon)) * scale, float(lat2v(lat)) * scale
        tw = font.measureText(name)
        bx = (x - tw / 2 - 6, y - size * 0.8 - 6, x + tw / 2 + 6, y + size * 0.4 + 6)
        if any(not (bx[2] < b[0] or bx[0] > b[2] or bx[3] < b[1] or bx[1] > b[3]) for b in boxes):
            continue
        boxes.append(bx)
        placed.append((name, x, y, size, bx))
    return placed


# ---------------------------------------------------------------- render

_LV = {}
_TF = None


def level(z):
    if z not in _LV:
        with open(P('work', 'levels', f'z{z}.pkl'), 'rb') as f:
            _LV[z] = pickle.load(f)
    return _LV[z]


def select(d, x0, y0, x1, y1):
    b = d['bounds']
    return np.flatnonzero((b[:, 2] >= x0) & (b[:, 0] <= x1) & (b[:, 3] >= y0) & (b[:, 1] <= y1))


def build_path(d, idx, scale, ox, oy, is_area):
    import skia
    path = skia.Path()
    if is_area:
        rings, polys = d['rings'], d['polys']
        for i in idx:
            for r in range(polys[i], polys[i + 1]):
                c = d['coords'][rings[r]:rings[r + 1]] * scale - (ox, oy)
                path.addPoly([skia.Point(x, y) for x, y in c.tolist()], True)
        path.setFillType(skia.PathFillType.kWinding)
    else:
        lines = d['lines']
        for i in idx:
            c = d['coords'][lines[i]:lines[i + 1]] * scale - (ox, oy)
            path.addPoly([skia.Point(x, y) for x, y in c.tolist()], False)
    return path


def render_meta(z, mx, my, styles=('day', 'night')):
    """Render one META x META metatile; returns {style: RGB uint8 array (H, W, 3)}."""
    import skia
    global _TF
    lv = level(z)
    scale = float(TILE * (1 << z))
    W = META * TILE
    ox, oy = mx * W, my * W
    margin = 40.0
    q = ((ox - margin) / scale, (oy - margin) / scale, (ox + W + margin) / scale, (oy + W + margin) / scale)
    paths = {}
    for c in list(AREAS) + list(LINES):
        d = lv.get(c)
        if not d:
            continue
        idx = select(d, *q)
        if len(idx):
            paths[c] = build_path(d, idx, scale, ox, oy, c in AREAS)
    labels = [lb for lb in lv.get('_labels', []) if lb[4][2] >= ox and lb[4][0] <= ox + W and
              lb[4][3] >= oy and lb[4][1] <= oy + W]
    out = {}
    for st in styles:
        S = STYLES[st]
        surf = skia.Surface(W, W)
        cv = surf.getCanvas()
        cv.clear(skia.ColorSetRGB(*S['land']))

        def fill(c, col):
            if c in paths and col:
                cv.drawPath(paths[c], skia.Paint(AntiAlias=True, Color=skia.ColorSetRGB(*col)))

        def stroke(c, col, w):
            if c in paths and col and w > 0:
                cv.drawPath(paths[c], skia.Paint(AntiAlias=True, Color=skia.ColorSetRGB(*col),
                                                 Style=skia.Paint.kStroke_Style, StrokeWidth=w,
                                                 StrokeCap=skia.Paint.kRound_Cap,
                                                 StrokeJoin=skia.Paint.kRound_Join))
        for c in ('urban', 'airport', 'wood', 'park', 'water'):
            fill(c, S[c])
        stroke('river', S['river'], stop_interp(WIDTH['river'], z))
        stroke('stream', S['stream'], stop_interp(WIDTH['stream'], z))
        if z >= 15:
            fill('building', S['building'])
        stroke('runway', S['runway'], stop_interp(WIDTH['runway'], z))
        stroke('taxiway', S['taxiway'], stop_interp(WIDTH['taxiway'], z))
        stroke('rail', S['rail'], stop_interp(WIDTH['rail'], z))
        case = stop_interp(CASE, z) if z >= 12 else 0.0
        for c in ROADS:
            w = stop_interp(WIDTH[c], z)
            if w <= 0:
                continue
            if z < 12 and S.get(c + '_case') and S[c] == (255, 255, 255):
                stroke(c, S[c + '_case'], w + 0.3)     # white roads vanish on light land when thin
                continue
            if case and S.get(c + '_case'):
                stroke(c, S[c + '_case'], w + case)
            stroke(c, S[c], w)
        if labels:
            if _TF is None:
                _TF = skia.Typeface.MakeFromFile(FONT)
            for name, x, y, size, _ in labels:
                font = skia.Font(_TF, size)
                tw = font.measureText(name)
                tx, ty = x - ox - tw / 2, y - oy + size * 0.35
                cv.drawString(name, tx, ty, font, skia.Paint(AntiAlias=True, Color=skia.ColorSetRGB(*S['halo']),
                                                              Style=skia.Paint.kStroke_Style, StrokeWidth=3.5,
                                                              StrokeJoin=skia.Paint.kRound_Join))
                cv.drawString(name, tx, ty, font, skia.Paint(AntiAlias=True, Color=skia.ColorSetRGB(*S['label'])))
        arr = surf.makeImageSnapshot().toarray(colorType=skia.ColorType.kRGBA_8888_ColorType)
        out[st] = np.ascontiguousarray(arr[:, :, :3])
    return out


# ---------------------------------------------------------------- tile codec

def rgb565(c):
    r, g, b = int(c[0]), int(c[1]), int(c[2])
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


def style_keys(style):
    return np.array(sorted({(c[0] << 16) | (c[1] << 8) | c[2] for c in STYLES[style].values() if c}), np.uint32)


def quantise(rgb, style=None):
    """RGB tile -> (indices uint8 (256,256), palette [(r,g,b)] <= 16). Exact when the tile has <= 16 colours."""
    from PIL import Image
    flat = rgb.reshape(-1, 3)
    key = (flat[:, 0].astype(np.uint32) << 16) | (flat[:, 1].astype(np.uint32) << 8) | flat[:, 2]
    uniq, inv = np.unique(key, return_inverse=True)
    inv = inv.ravel()
    if len(uniq) <= 16:
        pal = [((u >> 16) & 255, (u >> 8) & 255, u & 255) for u in uniq.tolist()]
        return inv.reshape(TILE, TILE).astype(np.uint8), pal
    # The style's flat colours dominate the pixel counts and anti-aliasing blends are the
    # long tail, so keep the 16 most frequent exact colours (flat fills and label text stay
    # exact, the commonest blends survive) and snap every other colour to its nearest one.
    cnt = np.bincount(inv, minlength=len(uniq)).astype(np.int64)
    if style:   # the style's own colours outrank any blend, so a thin highway never turns grey
        cnt[np.isin(uniq, style_keys(style)) & (cnt >= 4)] += 1 << 40
    top = np.argsort(-cnt, kind='stable')[:16]
    U = np.stack([(uniq >> 16) & 255, (uniq >> 8) & 255, uniq & 255], 1).astype(np.int32)
    T = U[top]
    d = (((U[:, None, :] - T[None, :, :]) ** 2) * (2, 4, 3)).sum(2)
    remap = np.argmin(d, 1).astype(np.uint8)
    return remap[inv].reshape(TILE, TILE), [tuple(int(v) for v in t) for t in T]


def rle_encode(a):
    """Palette-index RLE over the 65536 px of a tile, row-major, runs may cross rows.
    byte b: colour = b & 15, n = b >> 4; n < 15 -> run n+1 (1..15); n == 15 -> run 16 + next byte (16..271)."""
    a = a.ravel()
    st = np.concatenate([[0], np.flatnonzero(a[1:] != a[:-1]) + 1])
    L = np.diff(np.concatenate([st, [a.size]])).astype(np.int64)
    c = a[st].astype(np.int64)
    k = (L - 1) // 271
    r = L - 271 * k
    short = r <= 15
    nb = 2 * k + np.where(short, 1, 2)
    out = np.empty(int(nb.sum()), np.uint8)
    pos = np.concatenate([[0], np.cumsum(nb)[:-1]])
    if k.any():
        rep = np.repeat(np.arange(len(L)), k)
        jj = np.arange(rep.size) - np.repeat(np.cumsum(k) - k, k)
        p = pos[rep] + 2 * jj
        out[p] = 0xF0 | c[rep]
        out[p + 1] = 255
    q = pos + 2 * k
    out[q[short]] = ((r[short] - 1) << 4) | c[short]
    out[q[~short]] = 0xF0 | c[~short]
    out[q[~short] + 1] = r[~short] - 16
    return out.tobytes()


CODEC_RAW, CODEC_RLE, CODEC_SOLID = 0, 1, 2


def encode_tile(rgb, style=None):
    idx, pal = quantise(rgb, style)
    head = bytes([0, len(pal)]) + b''.join(struct.pack('<H', rgb565(c)) for c in pal)
    if len(pal) == 1:
        return bytes([CODEC_SOLID]) + head[1:]
    raw = ((idx.ravel()[0::2] << 4) | idx.ravel()[1::2]).astype(np.uint8).tobytes()
    rle = rle_encode(idx)
    if len(rle) < len(raw):
        return bytes([CODEC_RLE]) + head[1:] + rle
    return bytes([CODEC_RAW]) + head[1:] + raw


def decode_tile(blob):
    """Reference decoder (mirrors what the device does). Returns RGB uint8 (256,256,3) of the 565 colours."""
    codec, n = blob[0], blob[1]
    pal565 = np.frombuffer(blob, '<u2', n, 2)
    r = ((pal565 >> 11) & 31).astype(np.uint16)
    g = ((pal565 >> 5) & 63).astype(np.uint16)
    b = (pal565 & 31).astype(np.uint16)
    pal = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], 1).astype(np.uint8)
    data = blob[2 + 2 * n:]
    if codec == CODEC_SOLID:
        idx = np.zeros(TILE * TILE, np.uint8)
    elif codec == CODEC_RAW:
        d = np.frombuffer(data, np.uint8)
        idx = np.empty(TILE * TILE, np.uint8)
        idx[0::2], idx[1::2] = d >> 4, d & 15
    elif codec == CODEC_RLE:
        idx = np.empty(TILE * TILE, np.uint8)
        o = i = 0
        while i < len(data):
            v = data[i]
            run = (v >> 4) + 1
            if run == 16:
                i += 1
                run = 16 + data[i]
            idx[o:o + run] = v & 15
            o += run
            i += 1
        assert o == TILE * TILE, (o, 'bad RLE')
    else:
        raise ValueError(f'codec {codec}')
    return pal[idx].reshape(TILE, TILE, 3)


# ---------------------------------------------------------------- render stage

def meta_jobs():
    jobs = []
    for z in range(ZMIN, Z16 + 1):
        rects = [r for r in coverage() if r[0] == z]
        seen = set()
        for _, x0, y0, x1, y1 in rects:
            for my in range(y0 // META, y1 // META + 1):
                for mx in range(x0 // META, x1 // META + 1):
                    seen.add((mx, my))
        jobs += [(z, mx, my) for mx, my in sorted(seen, key=lambda t: (t[1], t[0]))]
    return jobs


def wanted(z, x, y):
    return any(zz == z and x0 <= x <= x1 and y0 <= y <= y1 for zz, x0, y0, x1, y1 in coverage())


def job_file(z, mx, my):
    return P('work', 'tiles', f'z{z}', f'{mx}_{my}.pkl')


def run_job(job):
    z, mx, my = job
    fn = job_file(z, mx, my)
    if os.path.exists(fn):
        return job, 0, 0
    t0 = time.time()
    imgs = render_meta(z, mx, my)
    res = {st: {} for st in imgs}
    for st, im in imgs.items():
        for j in range(META):
            for i in range(META):
                x, y = mx * META + i, my * META + j
                if wanted(z, x, y):
                    res[st][(x, y)] = encode_tile(im[j * TILE:(j + 1) * TILE, i * TILE:(i + 1) * TILE], st)
    os.makedirs(os.path.dirname(fn), exist_ok=True)
    with open(fn + '.tmp', 'wb') as f:
        pickle.dump(res, f, protocol=5)
    os.replace(fn + '.tmp', fn)
    return job, len(res['day']), time.time() - t0


def stage_render(args):
    jobs = meta_jobs()
    if args.zooms:
        jobs = [j for j in jobs if j[0] in args.zooms]
    todo = [j for j in jobs if not os.path.exists(job_file(*j))]
    log(f'render: {len(jobs)} metatiles, {len(todo)} to do, {args.workers} workers')
    if not todo:
        return
    # big zooms first so the long jobs do not trail at the end
    todo.sort(key=lambda j: -j[0])
    for z in sorted({j[0] for j in todo}):
        level(z)        # load once in the parent; forked workers share the arrays copy-on-write
    t0 = time.time()
    done = tiles = 0
    ctx = get_context('fork')
    with ctx.Pool(args.workers) as pool:   # no worker recycling: re-forking a threaded parent crashes on macOS
        for job, n, dt in pool.imap_unordered(run_job, todo):
            done += 1
            tiles += n
            if done % 25 == 0 or done == len(todo):
                el = time.time() - t0
                log(f'render: {done}/{len(todo)} metatiles, {tiles} tiles, {el:.0f}s elapsed, '
                    f'~{el / done * (len(todo) - done):.0f}s left')


# ---------------------------------------------------------------- pack

MAGIC = b'BTPK'
VERSION = 1
HDR = struct.Struct('<4sHHHBBBBHIIIIIiiiiIIBBBB')   # 64 bytes, see DESIGN.md
RANGE = struct.Struct('<B3xIIHHI')                   # 20 bytes
ENTRY = struct.Struct('<II')                         # 8 bytes
assert HDR.size == 64 and RANGE.size == 20


def pack_write(style, tiles, path, src_note):
    """tiles: {(z,x,y): blob}. Writes header, meta JSON, range table, dense index, deduplicated blobs."""
    ranges = sorted(coverage())
    meta = json.dumps({
        'name': TITLE, 'region': NAME, 'style': style,
        'attribution': ATTRIBUTION, 'license': 'ODbL-1.0', 'source': src_note,
        'bbox_swne': BBOX, 'cores_z16': CORES, 'center': DEFAULT_VIEW[:2], 'default_zoom': DEFAULT_VIEW[2],
        'tile_px': TILE, 'codecs': {'0': 'raw 4bpp', '1': 'RLE4', '2': 'solid'},
        'generator': 'scripts/gen_map_pack.py', 'created': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
    }, separators=(',', ':')).encode()
    n_entries = sum((x1 - x0 + 1) * (y1 - y0 + 1) for _, x0, y0, x1, y1 in ranges)
    meta_off = HDR.size
    range_off = (meta_off + len(meta) + 3) & ~3
    index_off = range_off + RANGE.size * len(ranges)
    data_off = (index_off + ENTRY.size * n_entries + 511) & ~511
    entries, blobs, seen = [], [], {}
    pos = data_off
    rtab = b''
    first = 0
    missing = dupes = 0
    for z, x0, y0, x1, y1 in ranges:
        w, h = x1 - x0 + 1, y1 - y0 + 1
        rtab += RANGE.pack(z, x0, y0, w, h, first)
        first += w * h
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                b = tiles.get((z, x, y))
                if b is None:
                    entries.append((0, 0))
                    missing += 1
                    continue
                k = hashlib.sha1(b).digest()
                if k in seen:
                    entries.append(seen[k])
                    dupes += 1
                    continue
                seen[k] = (pos, len(b))
                entries.append(seen[k])
                blobs.append(b)
                pos += len(b)
                pad = (-pos) & 3
                if pad:
                    blobs.append(b'\0' * pad)
                    pos += pad
    size = pos
    if size >= 0xFFFFFFFF:
        raise SystemExit('pack would exceed 4 GB (FAT32 limit) - split by zoom')
    zs = [r[0] for r in ranges]
    s, w, n, e = BBOX
    hdr = HDR.pack(MAGIC, VERSION, HDR.size, TILE, 1, STYLE_IDS[style], min(zs), max(zs), len(ranges),
                   range_off, index_off, n_entries, data_off, size,
                   int(s * 1e6), int(w * 1e6), int(n * 1e6), int(e * 1e6), meta_off, len(meta),
                   DEFAULT_VIEW[2], 0, 0, 0)
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(hdr)
        f.write(meta)
        f.write(b'\0' * (range_off - meta_off - len(meta)))
        f.write(rtab)
        f.write(b''.join(ENTRY.pack(*e) for e in entries))
        f.write(b'\0' * (data_off - index_off - ENTRY.size * n_entries))
        for b in blobs:
            f.write(b)
    os.replace(tmp, path)
    return n_entries, missing, dupes, size


def stage_pack(args):
    os.makedirs(P('out'), exist_ok=True)
    files = sorted(glob.glob(P('work', 'tiles', 'z*', '*.pkl')))
    tiles = {'day': {}, 'night': {}}
    for fn in files:
        z = int(os.path.basename(os.path.dirname(fn))[1:])
        with open(fn, 'rb') as f:
            res = pickle.load(f)
        for st, d in res.items():
            for (x, y), b in d.items():
                tiles[st][(z, x, y)] = b
    src = os.path.join(os.path.dirname(args.pbf), SRC)
    note = f'Geofabrik {SRC} ({time.strftime("%Y-%m-%d", time.gmtime(os.path.getmtime(src)))})' \
        if os.path.exists(src) else f'Geofabrik {SRC}'
    for st, t in tiles.items():
        path = P('out', f'{NAME}-{st}.tpk')
        n, missing, dupes, size = pack_write(st, t, path, note)
        per_z = {}
        for (z, x, y), b in t.items():
            c = per_z.setdefault(z, [0, 0, [0, 0, 0]])
            c[0] += 1
            c[1] += len(b)
            c[2][b[0]] += 1
        log(f'pack: {path}  {size / 1e6:.1f} MB, {n} index entries, {len(t)} tiles, '
            f'{dupes} deduplicated, {missing} missing')
        for z in sorted(per_z):
            c, b, k = per_z[z]
            log(f'pack:   z{z:<2d} {c:6d} tiles {b / 1e6:8.1f} MB  avg {b / max(c, 1) / 1024:5.1f} KB  '
                f'raw/rle/solid {k[0]}/{k[1]}/{k[2]}')


# ---------------------------------------------------------------- pack reader + preview (emulates the device)

class Pack:
    def __init__(self, path):
        self.f = open(path, 'rb')
        h = HDR.unpack(self.f.read(HDR.size))
        assert h[0] == MAGIC and h[1] == VERSION, 'not a BTPK v1 pack'
        (_, _, _, self.tile_px, _, self.style, self.zmin, self.zmax, nr, roff, ioff, nent, doff, size,
         *_rest) = h
        self.f.seek(h[18])
        self.meta = json.loads(self.f.read(h[19]))
        self.f.seek(roff)
        self.ranges = [RANGE.unpack(self.f.read(RANGE.size)) for _ in range(nr)]
        self.f.seek(ioff)
        self.index = np.frombuffer(self.f.read(ENTRY.size * nent), '<u4').reshape(-1, 2)

    def lookup(self, z, x, y):
        for rz, x0, y0, w, h, first in self.ranges:
            if rz == z and x0 <= x < x0 + w and y0 <= y < y0 + h:
                off, ln = self.index[first + (y - y0) * w + (x - x0)]
                return int(off), int(ln)
        return 0, 0

    def tile(self, z, x, y):
        off, ln = self.lookup(z, x, y)
        if not ln:
            return None
        self.f.seek(off)                 # one seek + one read, as on the device
        return decode_tile(self.f.read(ln))


def compose(get_tile, lat, lon, z, size=466, round_mask=True):
    """Compose a size x size view centred on lat/lon from 256 px tiles; missing tiles fall back
    to the parent tile scaled 2x (what the device does while z16 is absent or still loading)."""
    scale = TILE * (1 << z)
    cx, cy = float(lon2u(lon)) * scale, float(lat2v(lat)) * scale
    left, top = int(math.floor(cx)) - size // 2, int(math.floor(cy)) - size // 2
    out = np.zeros((size, size, 3), np.uint8)
    for ty in range(top // TILE, (top + size - 1) // TILE + 1):
        for tx in range(left // TILE, (left + size - 1) // TILE + 1):
            im = get_tile(z, tx, ty)
            if im is None and z > ZMIN:
                par = get_tile(z - 1, tx >> 1, ty >> 1)
                if par is not None:
                    q = par[(ty & 1) * 128:(ty & 1) * 128 + 128, (tx & 1) * 128:(tx & 1) * 128 + 128]
                    im = q.repeat(2, 0).repeat(2, 1)
            if im is None:
                continue
            ox, oy = tx * TILE - left, ty * TILE - top
            sx0, sy0 = max(0, -ox), max(0, -oy)
            sx1, sy1 = min(TILE, size - ox), min(TILE, size - oy)
            out[oy + sy0:oy + sy1, ox + sx0:ox + sx1] = im[sy0:sy1, sx0:sx1]
    if round_mask:
        yy, xx = np.mgrid[0:size, 0:size]
        out[(xx - size / 2 + 0.5) ** 2 + (yy - size / 2 + 0.5) ** 2 > (size / 2) ** 2] = 0
    return out


VIEWS = [  # name, lat, lon, zoom
    ('toronto', 43.6480, -79.3850, 11), ('toronto', 43.6480, -79.3850, 13), ('toronto', 43.6480, -79.3850, 15),
    ('toronto', 43.6455, -79.3810, 16), ('waterloo', 43.4668, -80.5223, 11), ('waterloo', 43.4668, -80.5223, 15),
    ('london', 42.9849, -81.2453, 11), ('london', 42.9849, -81.2453, 15), ('region', 43.40, -80.25, 9),
    ('pearson', 43.6777, -79.6248, 13), ('hamilton', 43.2557, -79.8711, 14), ('rural', 43.30, -80.90, 14),
]


def stage_preview(args):
    from PIL import Image
    os.makedirs(P('preview'), exist_ok=True)
    for st in ('day', 'night'):
        pk = Pack(P('out', f'{NAME}-{st}.tpk'))
        cache = {}

        def get(z, x, y):
            if (z, x, y) not in cache:
                cache[(z, x, y)] = pk.tile(z, x, y)
            return cache[(z, x, y)]
        for name, lat, lon, z in VIEWS:
            fn = P('preview', f'{name}-z{z}-{st}.png')
            Image.fromarray(compose(get, lat, lon, z)).save(fn)
        log(f'preview: {st} views from {pk.meta["name"]} ({pk.meta["attribution"]})')


def stage_proof(args):
    """Style iteration without a full render: renders only the metatiles the views need."""
    from PIL import Image
    os.makedirs(P('preview', 'proof'), exist_ok=True)
    views = [v for v in VIEWS if not args.only or v[0] in args.only]
    for name, lat, lon, z in views:
        metas = {}

        def get(zz, x, y, st):
            if not wanted(zz, x, y):
                return None
            k = (zz, x // META, y // META)
            if k not in metas:
                metas[k] = render_meta(*k)
            im = metas[k][st][(y % META) * TILE:(y % META + 1) * TILE, (x % META) * TILE:(x % META + 1) * TILE]
            return decode_tile(encode_tile(np.ascontiguousarray(im), st))
        for st in ('day', 'night'):
            Image.fromarray(compose(lambda a, b, c: get(a, b, c, st), lat, lon, z)).save(
                P('preview', 'proof', f'{name}-z{z}-{st}.png'))
        log(f'proof: {name} z{z}')


# ---------------------------------------------------------------- main

STAGES = ['estimate', 'extract', 'features', 'levels', 'render', 'pack', 'preview']


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('stages', nargs='*', default=['all'], help='all | ' + ' | '.join(STAGES + ['proof']))
    ap.add_argument('--region', default='ontario', help='a region of scripts/map_regions.py')
    ap.add_argument('--pbf', help='the OSM extract (default: the region\'s, in .mapwork/src)')
    ap.add_argument('--workers', type=int, default=max(1, (os.cpu_count() or 4) - 1))
    ap.add_argument('--zooms', type=int, nargs='*', help='render only these zooms')
    ap.add_argument('--only', nargs='*', help='proof: only these view names')
    ap.add_argument('--force', action='store_true', help='redo cached extract/features/levels')
    args = ap.parse_args()
    use_region(args.region)
    if not args.pbf:
        args.pbf = P('src', SRC)
    stages = STAGES if args.stages == ['all'] else args.stages
    for s in stages:
        globals()['stage_' + s](args)


if __name__ == '__main__':
    if sys.platform == 'darwin' and os.environ.get('OBJC_DISABLE_INITIALIZE_FORK_SAFETY') != 'YES':
        # the render pool forks; macOS' Objective-C runtime otherwise aborts forked children
        os.environ['OBJC_DISABLE_INITIALIZE_FORK_SAFETY'] = 'YES'
        os.execv(sys.executable, [sys.executable] + sys.argv)
    main()

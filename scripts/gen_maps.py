#!/usr/bin/env python3
"""scripts/gen_maps.py SOUTH WEST NORTH EAST OUT_DIR [ZMIN ZMAX]

Draws offline map tiles for a small area, styled for an OLED, from OpenStreetMap
data fetched once through the Overpass API. Copy OUT_DIR to the card as /Maps.
Map data (c) OpenStreetMap contributors, ODbL. Keep areas small: a town, not a
province. Overpass is a shared service; for big areas use a Geofabrik extract.

Tile: Maps/z/x/y.t4 = a 16-colour RGB565 palette (32 bytes), then 4 bits a pixel.
"""
import json, math, os, struct, sys, urllib.parse, urllib.request
from PIL import Image, ImageDraw

TILE, SS = 256, 3      # drawn at 3x and shrunk, for smooth lines
BG = (0, 0, 0)
STYLE = {   # draw order
    'water': (18, 44, 74), 'park': (16, 44, 30), 'building': (30, 30, 34),
    'path': (66, 66, 72), 'road': (104, 104, 112), 'major': (218, 164, 76),
}


def fetch(s, w, n, e):
    q = f"""[out:json][timeout:60];(
      way["highway"]({s},{w},{n},{e});
      way["natural"="water"]({s},{w},{n},{e});way["waterway"]({s},{w},{n},{e});
      way["leisure"="park"]({s},{w},{n},{e});way["landuse"="grass"]({s},{w},{n},{e});
      way["building"]({s},{w},{n},{e}););out geom;"""
    req = urllib.request.Request('https://overpass-api.de/api/interpreter',
                                 data=urllib.parse.urlencode({'data': q}).encode(),
                                 headers={'User-Agent': 'buddy-gen-maps/1.0'})
    return json.load(urllib.request.urlopen(req, timeout=120))['elements']


def px(lat, lon, z):
    n = TILE << z
    r = math.radians(lat)
    return (lon + 180) / 360 * n, (1 - math.log(math.tan(r) + 1 / math.cos(r)) / math.pi) / 2 * n


def kind(tags):
    h = tags.get('highway')
    if h:
        if h in ('motorway', 'trunk', 'primary', 'secondary', 'motorway_link', 'trunk_link', 'primary_link'):
            return 'major'
        if h in ('footway', 'path', 'cycleway', 'steps', 'pedestrian', 'track', 'service'):
            return 'path'
        return 'road'
    if tags.get('natural') == 'water' or 'waterway' in tags:
        return 'water'
    if tags.get('leisure') == 'park' or tags.get('landuse') == 'grass':
        return 'park'
    return 'building' if 'building' in tags else None


def write_tile(img, path):
    q = img.quantize(16, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = q.getpalette()[:48] + [0] * (48 - len(q.getpalette()[:48]))
    out = bytearray()
    for i in range(16):
        r, g, b = pal[i * 3:i * 3 + 3]
        out += struct.pack('<H', (r >> 3) << 11 | (g >> 2) << 5 | b >> 3)
    d = q.tobytes()
    for i in range(0, TILE * TILE, 2):
        out.append(d[i] << 4 | d[i + 1])
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, 'wb').write(out)


def main():
    s, w, n, e = map(float, sys.argv[1:5])
    out = sys.argv[5]
    zmin, zmax = (int(sys.argv[6]), int(sys.argv[7])) if len(sys.argv) > 7 else (14, 16)
    els = fetch(s, w, n, e)
    print(len(els), 'ways')
    ways = [(kind(x.get('tags', {})), x['geometry']) for x in els if 'geometry' in x]
    ways = [wy for wy in ways if wy[0]]
    count = 0
    for z in range(zmin, zmax + 1):
        x0, y1 = px(s, w, z)
        x1, y0 = px(n, e, z)
        lw = max(1, z - 13)
        for ty in range(int(y0) // TILE, int(y1) // TILE + 1):
            for tx in range(int(x0) // TILE, int(x1) // TILE + 1):
                img = Image.new('RGB', (TILE * SS, TILE * SS), BG)
                d = ImageDraw.Draw(img)
                for k in STYLE:
                    for kd, g in ways:
                        if kd != k:
                            continue
                        pts = [((a - tx * TILE) * SS, (b - ty * TILE) * SS) for a, b in (px(p['lat'], p['lon'], z) for p in g)]
                        if k in ('water', 'park', 'building') and len(pts) > 2 and g[0] == g[-1]:
                            d.polygon(pts, fill=STYLE[k])
                        else:
                            width = {'major': 3, 'road': 2, 'path': 1, 'water': 2}.get(k, 1) * lw * SS // 2 + 1
                            d.line(pts, fill=STYLE[k], width=width, joint='curve')
                write_tile(img.resize((TILE, TILE), Image.LANCZOS), f'{out}/{z}/{tx}/{ty}.t4')
                count += 1
    with open(f'{out}/index.txt', 'w') as f:
        f.write(f'{(s + n) / 2:.6f},{(w + e) / 2:.6f},{zmax - 1}\n')
    print(count, 'tiles,', count * 32800 // 1024, 'KB')


main()

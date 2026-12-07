# Offline map pack: design notes

Generator: `scripts/gen_map_pack.py`. Packs: `.mapwork/out/<region>-{day,night}.tpk`.

Regions (`scripts/map_regions.py`, picked with `--region`; Ontario's numbers below):

| region | source | box (S, W, N, E) | z16 cores | packs |
|---|---|---|---|---|
| `ontario` | Geofabrik ontario-latest | 42.85, -81.40, 43.95, -79.10 | Toronto, K-W, London, Hamilton | day 374.5 MB, night 322.7 MB |
| `bayarea` | Geofabrik norcal-latest | 37.20, -122.62, 38.02, -121.75 | San Francisco, Oakland-Berkeley, Palo Alto, San Jose | day 139.9 MB, night 122.0 MB, 12,495 tiles |

A card can hold several. Maps opens the pack whose box holds where you are (GPS,
else the Wi-Fi fix, else the weather's place), else the nearest, and the route
packs with the same name go with it. Each region caches in its own
`.mapwork/<work>/` folder (Ontario's is `work/`, from before regions).
Map data © OpenStreetMap contributors, ODbL 1.0. The attribution is in every
pack's metadata JSON, and the app must show it somewhere (an About line is enough).

## 1. What was built

| | day | night |
|---|---|---|
| file | `ontario-day.tpk` 374.5 MB | `ontario-night.tpk` 322.7 MB |
| tiles (index entries) | 49,525 | 49,525 |
| unique blobs after dedupe | 44,118 | 44,117 |

Coverage: z9–z15 over S 42.85, W -81.40, N 43.95, E -79.10 (London, Stratford, K-W,
Cambridge, Guelph, Brantford, Hamilton, Toronto). z16 only over four city cores:
Toronto (43.58..43.86, -79.64..-79.15), Kitchener-Waterloo, London and Hamilton.

| z | tiles | day MB | day avg KB | night avg KB |
|---|---|---|---|---|
| 9 | 12 | 0.1 | 6.6 | 6.5 |
| 10 | 40 | 0.7 | 16.9 | 16.6 |
| 11 | 135 | 2.0 | 14.3 | 14.1 |
| 12 | 504 | 7.2 | 14.0 | 12.8 |
| 13 | 1,890 | 20.8 | 10.7 | 9.7 |
| 14 | 7,420 | 56.4 | 7.4 | 6.3 |
| 15 | 29,329 | 173.5 | 5.8 | 5.0 |
| 16 | 10,195 | 113.4 | 10.9 | 9.2 |

(The MB column is counted before dedupe.) Raw 4 bpp would be 1.62 GB per style. RLE
brings it down 4.3x for day and 5x for night. The largest blob is 32,802 bytes (a raw
fallback tile), so one 32 KB + 64 B read buffer covers every tile.

The pipeline is Geofabrik `ontario-latest.osm.pbf`, then `osmium extract`
(z9 coverage box, smart strategy, so Lake Ontario and Lake Erie stay whole
multipolygons), then `osmium tags-filter`, then pyosmium area assembly and shapely
generalisation per zoom. Skia renders with analytic anti-aliasing at 2048 px
metatiles (8x8 tiles) and draws both styles from one geometry query. Each tile is
then palettised to 16 colours, encoded, and written to the pack. A full render takes
about 30 s on 10 cores; extract plus features takes about 1.5 min. Every stage caches
under `.mapwork/work/` and resumes. Rendering skips any metatile whose output file
already exists.

## 2. Pack byte layout (`.tpk`, version 1, all little-endian)

```
offset size  field
0      4     magic "BTPK"
4      2     version = 1
6      2     header_size = 64
8      2     tile_px = 256
10     1     pixel_format = 1 (palettised, <=16 colours, codecs below)
11     1     style: 0 day, 1 night
12     1     zmin            13  1  zmax
14     2     range_count
16     4     range_table_offset
20     4     index_offset
24     4     index_count     (entries)
28     4     data_offset     (512-aligned)
32     4     file_size
36     16    bbox i32 x4: south, west, north, east in microdegrees
52     4     meta_offset     56  4  meta_length   (UTF-8 JSON: name, attribution,
                                                   license, source, centre, zooms...)
60     1     default_zoom    61  3  reserved (0)

range record (20 B) x range_count, one dense rectangle of tiles per record:
  u8 z, u8 pad[3], u32 x0, u32 y0, u16 w, u16 h, u32 first_entry

index entry (8 B) x index_count:
  u32 offset (absolute file offset of the blob), u32 length (0 = no tile)

entry for (z,x,y) = first_entry + (y - y0) * w + (x - x0) of the range that holds it

tile blob (4-byte aligned; identical blobs, such as open lake, are stored once):
  u8  codec   0 raw | 1 RLE4 | 2 solid
  u8  n       palette size, 1..16
  u16 pal[n]  RGB565
  payload:
    raw   : 32768 B, 2 px per byte, high nibble = left pixel (same as the old .t4)
    RLE4  : byte stream over the 65536 px, row-major, runs may cross rows
            b = next byte; c = b & 15; k = b >> 4
            k < 15  -> run = k + 1            (1..15 px of colour c)
            k == 15 -> run = 16 + next byte   (16..271 px)
    solid : no payload, the whole tile is pal[0]
```

This pack has 11 ranges: one per zoom for z9–15, plus four at z16. The whole index is
49,525 x 8 B = 396 KB. It is read once into PSRAM when the app opens, so each tile
costs exactly one `fseek` and one `fread`. A missing tile (length 0), such as z16
outside a core, falls back to its parent tile scaled 2x. `stage_preview` already
composes views this way, by reading the `.tpk` files back.

Reference device lookup (drop-in for `map_blit`'s `fopen`):

```c
typedef struct { uint8_t z, pad[3]; uint32_t x0, y0; uint16_t w, h; uint32_t first; } tpk_range_t;
static const uint32_t *idx;              /* 2 x u32 per entry, loaded into PSRAM */
static bool tpk_find(int z, uint32_t x, uint32_t y, uint32_t *off, uint32_t *len) {
    for (int i = 0; i < nranges; i++) {
        const tpk_range_t *r = &ranges[i];
        if (r->z == z && x - r->x0 < r->w && y - r->y0 < r->h) {
            uint32_t e = r->first + (y - r->y0) * r->w + (x - r->x0);
            *off = idx[2 * e]; *len = idx[2 * e + 1];
            return *len != 0;
        }
    }
    return false;
}
/* decode RLE4 straight into a 256x256 RGB565 tile */
static void tpk_rle(const uint8_t *p, const uint8_t *end, const uint16_t *pal, uint16_t *dst) {
    while (p < end) {
        uint8_t b = *p++; int run = (b >> 4) + 1;
        if (run == 16) run = 16 + *p++;
        uint16_t c = pal[b & 15];
        while (run--) *dst++ = c;
    }
}
```

**Panel byte order.** The palette is stored as plain RGB565. If the panel needs
byte-swapped 565 (`LV_COLOR_16_SWAP` style), swap the 16 palette entries once per
tile. That is 16 swaps, not 65,536.

**FAT32.** Each pack is under 4 GB, the FAT32 file-size limit. The generator refuses
to build one that is not. Enable `CONFIG_FATFS_USE_FASTSEEK`, and keep the file open
for as long as the app is open. Without fast seek, an `fseek` deep into a 375 MB file
walks the FAT cluster chain. With 32 KB clusters that is up to 11k links.

## 3. Style

The style is original. No Apple artwork or fonts are used. Labels use Noto Sans
SemiBold (OFL), copied to `.mapwork/fonts/`.

- **Day:** warm off-white land, a faint warm-grey tint on urban land use, white
  streets with a warm-grey casing, pale-yellow arterials and orange highways with
  darker casings, soft blue water, muted greens for parks and woods, and light grey
  buildings at z15 and above.
- **Night:** charcoal-navy land, near-black water, dim blue-grey streets with no
  casings, muted ochre arterials and amber highways. Most of the screen is dark, which
  suits OLED.
- **Line widths:** set per zoom in `WIDTH`. They are deliberately fat because the
  panel is about 265 ppi, so 1 px is about 0.1 mm. At z15 a residential street is
  4.4 px, a 400-series highway 9.5 px, and z16 is about 1.6x that.
- **Labels:** city and town names only, at z9–12. Placement is greedy and
  collision-free in world-pixel space, so labels run seamlessly across tiles and
  metatiles. There are no street labels in this pass.
- **Palettising:** each tile gets its own palette of the 16 most frequent exact
  colours. Colours that belong to the style always win over anti-aliasing blends, so a
  thin highway never turns grey. Everything else snaps to the nearest kept colour.
  Night tiles keep most of their anti-aliasing. Busy day tiles at z15–16 use most of
  the 16 slots for flat colours, so their edges come out close to aliased. At 265 ppi
  that is hard to see. If it bothers us on the real panel, an 8 bpp codec (codec 3,
  256 colours) is the upgrade; expect roughly 1.4–1.8x the bytes.

## 4. Device plan: smooth pan and zoom

**What is on screen.** 466x466 px, of which 170,580 px are inside the circle (79%).
With 256 px tiles a view touches 4 to 9 tiles: 7.2 on average and 9 at most. The
circle never needs more than the 3x3 block.

**Per-tile cost (estimates, not measured on the board yet):**

- **SD read:** a 5–11 KB average blob over SDMMC 4-bit is about 1–2 ms including
  FatFs overhead. A 32 KB worst case is about 3 ms.
- **RLE4 to RGB565:** this is a run-fill. 128 KB of 16-bit stores to PSRAM, mostly
  long runs, is about 2–3 ms. A raw 4 bpp tile with a palette lookup per pixel is
  about 4 ms.
- **Total:** about 3–6 ms per tile on cache miss, so a cold 3x3 view is about
  30–50 ms. That is fine for opening the app or jumping somewhere. It is not fine
  inside a drag, so decoding must stay out of the frame loop.

**Tile cache in PSRAM.**

- Decoded RGB565 tiles, 128 KB each, with LRU eviction.
- 25 slots (5x5 around the centre tile) is 3.2 MB. That plus the 434 KB framebuffer
  plus the 396 KB index fits in the 8 MB PSRAM alongside the rest of the firmware.
- If memory is tight, cache the encoded 4 bpp form (about 32 KB plus palette) and
  palette-expand while composing. That costs about 2 ms more per frame.

**Prefetch ring.**

- A low-priority task, pinned to the core that is not running LVGL, keeps the 5x5
  ring around the view decoded.
- It orders work by distance from the view centre, biased along the drag-velocity
  vector.
- It also keeps the parent tiles (z-1) of the visible set, so a zoom-out has
  something to show immediately.

**Compose instead of moving the image.**

- Today `on_map_drag` moves the `lv_image` and redraws on release, which shows black
  edges mid-drag.
- Instead, on each `PRESSING` event, at most once per display refresh, `memcpy` the
  visible row spans out of the cached tiles into `s_map_fb`, clipped to the circle.
- That is about 341 KB of PSRAM-to-PSRAM copying, roughly 4–7 ms.
- A tile that is not decoded yet is filled with its upscaled parent, or with the land
  colour, and queued for decode. A frame never waits on SD.

**Honest frame rate.**

- A full-screen frame costs about 25 ms just to push to the panel (QSPI).
- Add about 5 ms of compose and LVGL overhead. A full-screen pan therefore lands
  around 30 fps, and nearer 35–40 fps only if compose overlaps the previous frame's
  DMA flush (double buffer).
- It will not reach 60 fps.
- Panning only redraws the map image, so there is no point adding partial-refresh
  tricks: every pan frame is full-screen anyway.

**Zoom.**

- Use discrete integer zoom steps with a short animation of 3–5 frames, about 150 ms.
- The animation scales the current composed framebuffer 2x (zoom in) or 0.5x (zoom
  out) about the focus point with nearest-neighbour. A 2x scale is cheap, a pixel
  doubled into a 2x2 block, about 5 ms.
- When the animation ends, swap in the crisp tiles of the new level. Pre-decode them
  while it runs: the parents and children of the visible tiles are already in the
  ring.
- Avoid LVGL's software-transformed image for a continuous pinch. A full-screen
  rotate or scale without a GPU is about 40–80 ms per frame.
- Outside the four z16 cores, z16 shows z15 upscaled. The app should cap max zoom at
  15 there, or show the upscaled tile with a slight softening.

**Day and night.**

- Open one pack at a time, matching the UI theme or the sun.
- Both packs have identical ranges, so switching means re-reading the 396 KB index
  and flushing the tile cache, about 50 ms.
- `index.txt` goes away. The centre and default zoom come from the pack header and
  metadata.

## 5. Next: offline driving, walking and biking directions

(Built: see section 6. This section is the original plan; the shipped format differs
in the details, and the car speed-up is sampled reach instead of a contraction
hierarchy.)

Biking is a third mode, built the same way: ways a bicycle may use
(cycleway, path and track unless bicycle=no, residential to primary, service;
not motorways, trunks or anything tagged bicycle=no), weighted to prefer
cycleways and bike lanes (cycleway=lane/track, bicycle=designated) and quiet
streets over arterials. Expect a graph between the car and foot sizes below
(roughly 60-80 MB packed); A* as for walking. Hills need an elevation source
(SRTM) sampled onto the edges: later.

Data comes from the same pbf, prepared on the Mac. Graph size, measured on this extract
(ways with at least one node inside the bbox):

| mode | routable ways | way nodes | graph vertices (junctions + ends) | undirected edges | oneway ways |
|---|---|---|---|---|---|
| car (motorway..residential + service, minus parking aisles/driveways) | 318,641 | 2.05 M | 380,429 | 497,846 | 58,093 |
| foot (all walkable incl. footway/path/cycleway/track, minus motorways) | 832,229 | 5.05 M | 1,324,598 | 1,842,520 | n/a |

Size estimate, packed:
- car: about 35 MB in total.
  - 380k vertices x 12 B = 4.6 MB
  - about 0.95 M directed arcs x 12 B = 11 MB
  - shape points as delta i16 = about 8 MB
  - names about 1–2 MB
  - CH shortcuts about +11 MB
- foot: about 120 MB.
  - 1.32 M vertices = 16 MB
  - 3.7 M arcs = 44 MB
  - geometry 20 MB
  - CH about +40 MB

Both are small next to the 29 GB card. Even the car graph without its geometry, about
16 MB, is more than we want resident in 8 MB PSRAM. So the graph is paged from SD in
4 KB blocks, and the Hilbert vertex order makes that cheap.

**Graph format (one file per mode, `ontario-car.rgr` and `ontario-foot.rgr`).**

- **Vertices:** intersections and dead ends only. The intermediate shape points move
  to a separate geometry blob.
- **Vertex record:** i32 lat/lon in E6 (8 B) plus a u32 first-edge offset, in CSR
  order. Number vertices along a Hilbert curve so nearby nodes sit in the same 4 KB
  SD block.
- **Edge record (about 12 B):**
  - u32 target
  - u16 length in metres
  - u8 road class / speed bucket
  - u8 flags: oneway, toll, access, roundabout
  - u32 geometry offset (delta-coded i16 points) and name id
- **Names:** a string pool for street names, needed for turn instructions ("Turn
  left onto King St W").
- **Turn restrictions:** OSM `restriction` relations, a small side table.
- **Snapping:** a coarse grid index (for example, z14 tile to vertex range) to snap
  the GPS fix and the destination to the nearest edge.

**Search on the device.**

- Plain A* or Dijkstra on the full car graph is fine for walking distances, up to
  roughly a few thousand settled nodes in 50–200 ms.
- Across the region (London to Toronto is 190 km) A* would settle hundreds of
  thousands of vertices. Random access to PSRAM and SD makes that tens of seconds.
- So precompute a **Contraction Hierarchy** on the Mac:
  - Use RoutingKit, OSRM's CH, or a small Python/C++ contractor.
  - Ship each vertex's rank plus the shortcut edges. That adds about 1x the edge count.
  - On the device, a bidirectional upward Dijkstra settles about 1–3k vertices for
    any query: under 100 ms even with SD-paged blocks.
  - Then unpack the shortcuts to real edges to get the geometry and the instructions.
- The CH is per metric. Build car (travel time) and foot (distance) separately.
- Rerouting is the same query run again from the current snapped position. Detect
  "off route" by distance from the polyline, more than 30 m for at least 5 s.
- For memory, keep only the vertex and edge arrays for the active region in PSRAM, or
  page 4 KB blocks from SD through a small LRU. The packed graph per mode is about the
  size shown above. Like the tiles, it is a one-time read plus seeks.

**Drawing the route.** Draw the route on the device as a polyline over the composed
framebuffer. It uses the edge geometry projected with the same Web-Mercator math as
`geo_to_px`. That is a few hundred line segments a frame, cheap next to the 25 ms
panel push.

**Things the routing pass needs that this pass deliberately skipped:**

- street-name labels (for the route only, drawn by the device with an LVGL font, not
  baked into tiles)
- `maxspeed` tags for ETA
- `oneway` and `access` handling
- a turn-instruction generator that works from edge angles and name changes

## 6. Routing packs (built)

Generator: `scripts/gen_route_pack.py` (plus `scripts/route_reach.c`, which it compiles
and runs for each pack; about 25 s for car, 70 s for foot, 40 s for bike on 14 threads). Packs: `.mapwork/out/ontario-{car,foot,bike}.rpk`. Device
code: `core/buddy_route` (plain C, stdio only, host test under `test/`). Same extract and
bbox as the tile packs. Map data © OpenStreetMap contributors, ODbL 1.0; the attribution
is in each pack's metadata JSON.

```
.mapwork/venv/bin/python scripts/gen_route_pack.py     # parse (~50 s, cached) + 3 packs (~50 s)
sh core/buddy_route/test/run.sh                         # routes + checks -> preview/routes/*.json
.mapwork/venv/bin/python scripts/gen_route_pack.py preview   # -> preview/routes/*.png
```

### 6.1 What was built

| | car | foot | bike |
|---|---|---|---|
| file | 41.6 MB | 139.2 MB | 77.8 MB |
| pack version | 2 | 1 | 2 |
| turn restriction records (from arcs) | 5,823 (5,635) | none | 5,684 (5,529) |
| OSM ways used | 304,349 | 798,922 | 498,163 |
| vertices (junctions, after degree-2 contraction) | 299,023 | 1,067,800 | 626,355 |
| edges (each stored as an arc at both ends) | 411,576 | 1,557,347 | 828,904 |
| one-way edges | 56,158 | 0 | 70,748 |
| graph blocks (4 KB) | 4,130 (16.9 MB) | 15,438 (63.2 MB) | 8,385 (34.3 MB) |
| edge records + shapes | 19.6 MB | 65.6 MB | 36.4 MB |
| shape points | 2.02 M | 5.49 M | 3.31 M |
| names/refs (deduped) | 708 KB | 755 KB | 743 KB |
| snap grid (502 x ~690 cells of ~280 m) | 4.3 MB | 9.7 MB | 6.3 MB |
| vertices dropped outside the largest strongly connected component | 8,628 | 19,792 | 19,948 |

Mode rules:

- **car:** motorway..tertiary (+ links), unclassified, residential, living_street,
  service (not parking_aisle / driveway / drive-through / emergency_access), road.
  `motorcar` > `motor_vehicle` > `vehicle` > `access` decides access (no, private,
  agricultural, forestry, ... are out). Oneway: yes/1/true, -1/reverse, roundabouts,
  implied on motorway and motorway_link; reversible/alternating ways are dropped.
  Weight = travel time in 0.1 s: tagged `maxspeed` x 0.95 (motorway/trunk), 0.8
  (primary/secondary), 0.75 (tertiary), 0.7 (links), else a class default (100, 80, 60,
  55, 50, 45 unclassified, 35 residential, 15 service/living street; links 60..30 km/h).
  Toll is flagged, not penalised.
- **foot:** every walkable class including footway, path, pedestrian, steps (x1.3),
  cycleway, track, bridleway and all roads; motorway/trunk only with foot=yes; foot=no
  or access=no/private without foot=yes is out. No oneway. Weight = metres.
- **bike:** cycleway, path, track, roads primary..residential, service, living_street;
  footway/pedestrian/bridleway/steps only with bicycle=yes/designated; never
  motorway/trunk or bicycle=no. Oneway applies unless oneway:bicycle=no or
  cycleway(:left/:right/:both)=opposite*. Weight = metres x factor: cycleway or
  bicycle=designated 0.8, road with cycleway=track 0.85-0.9, cycleway=lane 0.9-1.05,
  residential 1.0, tertiary 1.15, secondary 1.5, primary 1.8 (without infrastructure),
  unpaved x1.25. Edges on cycle infrastructure carry a flag (the result reports metres on it).
- **turn restrictions (car, bike):** OSM `type=restriction` relations (stage `restrictions`:
  `osmium tags-filter` of the full extract, cached in `work/restrictions.pkl`) with
  `restriction=` no_left_turn, no_right_turn, no_straight_on, no_u_turn or only_left_turn,
  only_right_turn, only_straight_on, only_u_turn, one `from` way, one `via` node, one `to` way.
  Skipped: via ways, `*_on_red`, `restriction:conditional` / `restriction:<vehicle>` / `value @
  (time)`, and `except=` naming the mode (car: motorcar, motor_vehicle, vehicle; bike: bicycle,
  vehicle). The via node has to be a vertex of the mode's graph; the from arc is the via
  vertex's arc whose edge's segment at the node belongs to the from way (and may be driven
  into the vertex), the to arc likewise for the to way (driven out). Every edge keeps the
  OSM way of its first and last segment for this. If a way passes through the via node, the
  arc pair whose turn angle best fits the restriction is used (1 bike case). A from arc left
  with no way out at all is dropped as a trap. Car, of 9,322 relations whose via node is in
  the data: 5,841 used (3,054 no_left_turn, 1,418 no_right_turn, 965 no_u_turn, 99
  no_straight_on, 147 only_straight_on, 106 only_right_turn, 52 only_left_turn); dropped
  1,276 via-way, 1,118 conditional/on_red/other, 761 via node not a junction of the car
  graph, 211 from/to way not usable at the node (not a car way, wrong oneway), 113 not one
  from + one to, 2 except motorcar, 16 records that would trap. Bike: 5,697 used (59 skipped
  for except=bicycle). Counts per pack are in its meta JSON (`turn_restrictions`). Foot has
  none (stays version 1).

### 6.2 Byte layout (`.rpk`, version 2 with turn restrictions, else 1; little-endian, 4096-byte blocks)

Coordinates are i32 in 1e-5 degree units everywhere (about 1.1 m).

```
block 0: header (128 B, rest zero)
  0   4  magic "BRPK"            4  2  version = 2 (car, bike), 1 (foot)   6  2  header_size = 128
  8   1  mode 0 car 1 foot 2 bike                           9  1  block_shift = 12
  10  1  weight_unit: 0 = 0.1 s (car), 1 = metres x factor (foot, bike)
  11  1  reserved
  12  4  f32 h_scale: weight units per metre of straight line, a lower bound
         (car 10 / v_max = 0.345, foot 1.0, bike 0.8)
  16  4  f32 nominal speed m/s for ETA when weight_unit = 1 (foot 1.33, bike 4.4)
  20  4  graph_block0 (= 1)         24  4  graph_blocks
  28  4  vertex_count               32  4  edge_count
  36  4  edges_off                  40  4  edges_len
  44  4  strings_off                48  4  strings_len
  52  4  grid_off: u32 cell_start[rows*cols + 1]
  56  4  grid_list_off: u32 edge offsets grouped by cell
  60  4  i32 grid_lat0              64  4  i32 grid_lon0      (south-west corner)
  68  2  grid_dlat (250)            70  2  grid_dlon (350)    (cell size, 1e-5 deg)
  72  2  grid_rows                  74  2  grid_cols          (cell = r * cols + c)
  76  4  f32 reach_base (50 m)      80  4  f32 reach_growth (1.0362)   base 0 = no reach data
  84  4  meta_off                   88  4  meta_len           (UTF-8 JSON)
  92  4  file_size
  96  4  f32 reach_mul (1.15)      100  4  f32 reach_add (1000 m)
  104 4  restr_off (v2)           108 4  restr_count (v2)    (v1: reserved 0)
  112 16 reserved

graph block k (file block graph_block0 + k), 4096 B:
  u16 nverts, u16 narcs, u32 reserved
  vertex x nverts, 12 B:  i32 lat, i32 lon, u16 first_arc (index into this block's
                          arcs), u8 narcs, u8 reach code
  arc x narcs, 16 B:      u32 target  bits 0-23 = vertex id, bits 24-31 = its reach code
                          u32 edge    file offset of the edge record (4-byte aligned); v2:
                                      bit 0 = arriving at the target over this edge is a
                                      restricted from arc there (readers mask ~3)
                          u16 weight  (>= 1)
                          i16 dlat, i16 dlon   target minus this vertex
                          u8  info    bits 0-4 class, bit5 OUT (this -> target allowed),
                                      bit6 IN (target -> this allowed), bit7 roundabout
                          u8  bearing heading leaving along the edge, 256/turn,
                                      0 = north, measured ~15 m out

  vertex id = k << 8 | slot (k < 65536). Vertices are grouped by reach band
  (>= 25 km, >= 6 km, >= 1.5 km, rest), Hilbert-ordered within a band, and a band
  change starts a new block. Arcs of a vertex sit right after the vertex table of
  the same block, so expanding a vertex is one block. The target's coordinates
  (dlat/dlon) and reach code ride in the arc, so relaxing never reads the
  target's block.

edge record (4-byte aligned, Hilbert order by midpoint), 32 B + 4 B per extra point:
  u32 a, u32 b          end vertex ids; the polyline runs a -> b
  u32 name, u32 ref     string-section offsets, 0xFFFFFFFF = none
  u16 length_m, u16 weight, u8 class,
  u8  flags             bit0 a->b ok, bit1 b->a ok, bit2 roundabout, bit3 cycle
                        infrastructure, bit4 toll
  u16 npts (2..1000), i32 lat0, i32 lon0, then (i16 dlat, i16 dlon) x (npts - 1)

turn restrictions (v2), restr_count x 8 B at restr_off (after the grid list, before the meta),
sorted by via id, then from arc:
  u32 via vertex id, u8 from_arc, u8 to_arc   (arc indices at the via vertex)
  u8  kind  0 = no (this turn is banned), 1 = only (every other turn from from_arc is banned)
  u8  0

reach code k: 0 = none, 1..254 = reach <= 50 m x 1.0362^(k-1) (rounded up; 254 = 400 km),
  255 = unbounded (every vertex of a pack built with --reach-sources 0)

road classes: 0 motorway 1 trunk 2 primary 3 secondary 4 tertiary 5 unclassified
  6 residential 7 living_street 8 service 9 motorway_link 10 trunk_link 11 primary_link
  12 secondary_link 13 tertiary_link 14 track 15 path 16 footway 17 cycleway
  18 pedestrian 19 steps 20 bridleway 21 road
```

Graph build: a vertex is an OSM node shared by two routable ways or a way end. Runs of
degree-2 vertices are contracted when both sides agree on class, name, ref, roundabout,
allowed directions, cycle infrastructure and toll. Edges are cut at 5 km and 1000 points,
raw OSM steps over 1 km are pre-split (so deltas fit i16 and weights fit u16), loops are
split at their middle node. Only the largest strongly connected component (under the
mode's oneway rules) is kept, so a snapped point is never in an island or a one-way trap.

### 6.3 Device search (`core/buddy_route`)

API: `buddy_route_open(&r, path, arena, size, cache_blocks)`,
`buddy_route_snap(r, lat, lon, max_m, &pos)`, `buddy_route_find(r, &from, &to, opts, &res)`
(result: polyline in caller arrays, steps with turn type, roundabout exit, bearing,
distance, time, street name and ref; `buddy_route_step_text` formats one).

- **Snap:** ring search over the grid cells around the point, nearest point on any edge
  polyline, stopping once the best distance beats the next ring. A car snap adds 25 m
  to motorway/trunk edges, so a fix beside the 401 lands on the local street.
- **A\*:** heuristic = straight line x h_scale; a fixed-size hash table of search nodes
  (16 B each) and a binary heap with decrease-key (8 B each). If the table fills, or
  `max_expansions` (default 200k) is reached, the result is `BUDDY_ROUTE_ERR_LIMIT`.
- **Speed-up: sampled reach (all three packs).** `route_reach.c` grows 12,000
  shortest-path trees per pack (on the pack's own weight) and keeps, per vertex, the largest
  min(metres from the root, metres down to its farthest descendant). On the device a
  vertex is not entered when reach x 1.15 + 1 km is below its straight-line distance to
  both route ends. The start and end edges' vertices are never pruned, and if a pruned
  search finds nothing it reruns unpruned. Measured against plain A*: London to Toronto
  8,156 expansions instead of 115,878, and the same route. On 258 random region-wide
  pairs: 0 routes worse, average 4,081 expansions (plain A*: 66,395), at most 10,871
  search nodes and 608 block reads. With 3,000 trees, 4 of those 258 were 0.5-1.6%
  slower, which is why it uses 12,000. A first version filtered by road class (only
  secondary-and-up beyond 3 km of both ends, only primary-and-up beyond 12 km) was 21%
  slower on Stratford to Brantford and read 2,700 blocks for Hamilton to Pearson. Reach
  fixed both. Foot and bike use the same reach: a 30 km ride Scarborough to Etobicoke
  settles 11.9k vertices (673 reads), a 30 km walk 20.2k (2,600 reads). Plain A* ran out
  of the 1 MB node table on both. Random pairs up to ~30 km: bike 2 of 160 routes worse
  (+0.7%, +2.0%), foot 0 of 134. The price: a short walk downtown reads ~60% more
  blocks (125 to 199), because the reach bands split its vertices across blocks.
- **Turn restrictions (v2 packs):** the search is edge-based only where they apply. Arriving
  at a via vertex over a flagged arc gives the vertex a search state for that incoming arc
  (the hash key is the 24-bit vertex id with the incoming arc index + 1 in the top 8 bits);
  every other arrival shares the vertex's plain state. To find the incoming arc's index the
  search reads the target's block (only for flagged arcs, after reach pruning). Expanding a
  tagged state binary-searches the restriction section (through the block cache) and skips
  the banned arcs (`only`: all but its to arc). The seeds (the start edge's ends) are tagged
  when leaving the start edge there is restricted, and entering the target edge is checked as
  a turn too. A U-turn straight back to the vertex just left (which a plain node-based search
  never does, but a detour around a banned turn can) costs 60 s (car) / 100 m (foot, bike),
  so a short way around the block wins over a U-turn on the spot. Reach is computed on the same
  restricted graph (one extra state per restricted arrival in `route_reach.c`'s input), because
  detours forced by restrictions can run over small roads far from both ends: with plain-graph
  reach, 3 of 247 random region-wide car routes came out up to 1.4% slower than unpruned; with
  restricted reach 1 (+0.5%, a sampling miss the version 1 pack has too). Version 1 packs load
  and route exactly as before (checked on 150 random car routes: identical results).
- **Result:** walks the parent chain, emits each edge's polyline (partial at both
  ends), and builds maneuvers from the arcs at each junction: the turn angle comes from
  the stored bearings. Steps are emitted for real choices (another way out),
  for name changes, and for forks onto the same road class. Steps closer than 20 m are
  merged, and `continue` steps for unnamed or blip names are dropped. Roundabouts
  count exits that have a way out.

**Memory** (all in the caller's arena, PSRAM): about 10 KB fixed, plus 4,106 B per
cache block, plus 29.3 B per search node. 64 blocks is the knee for region-wide car
routes. Total reads over 10 car routes: 16 blocks 17.3k, 32 blocks 6.6k, 64 blocks
3.1k, 128 blocks 2.5k. `buddy_route_mem_size(64, 16000)` is about 740 KB. The test runs
in a 1 MB arena, which gives 26k nodes. Stack is under 1 KB, and internal RAM is not
used.

**Measured** (host test: 1 MB arena, 64-block cache, cold cache. "Reads" are 4 KB SD
reads for search plus result, snaps excluded. The device estimate assumes 1 ms per read,
including 2 snaps, plus 10x the Mac's CPU time):

| route | km | min | expansions | nodes | reads (search) | snap reads | est. device |
|---|---|---|---|---|---|---|---|
| car London -> Toronto downtown | 194.6 | 121 | 8,503 | 8,712 | 484 (311) | 9 | ~0.5 s |
| car Waterloo -> Guelph | 28.2 | 32 | 5,719 | 5,818 | 235 (171) | 19 | ~0.26 s |
| car Queen/Spadina -> Yonge/Bloor | 3.6 | 6 | 1,731 | 1,837 | 69 (55) | 17 | ~0.09 s |
| foot Union Stn -> Yorkville | 3.3 | 42 | 3,824 | 4,045 | 199 | 40 | ~0.24 s |
| foot UW -> Laurier | 1.4 | 18 | 687 | 782 | 33 | 18 | ~0.05 s |
| bike Kitchener -> UW | 5.8 | 22 | 2,267 | 2,435 | 129 | 25 | ~0.16 s |
| bike Humber Bay -> Jarvis (waterfront) | 10.0 | 38 | 320 | 378 | 50 | 15 | ~0.07 s |

The Mac's CPU time for a whole find, with every block cached, is 0.06-0.6 ms. Even at
100x slower on the S3, SD reads dominate. Every route matches plain A*'s cost. The bike
routes run 79% (Spurline and Laurel trails) and 100% (Martin Goodman / Waterfront
Trail) on cycle infrastructure. Car and bike numbers are with turn restrictions (version 2
packs; the routes are the same as before, at 10-15% more reads). Over 247 random region-wide car
routes, restrictions changed 37 (all by < 1.4%; reads per route 236 -> 266 on average, the
largest 792 -> 1,159, which is the 64-block cache thrashing: with 128 blocks 490 -> 513).

**Not done yet:**

- turn restrictions with a via way (1,276 relations in the area, often U-turn bans across a
  divided road) and conditional (time-of-day) restrictions.
- turn costs (only a U-turn penalty). In-town car routes zig-zag between parallel streets
  because a turn costs nothing.
- elevation for bike (SRTM).
- `destination`/exit-number tags on ramps. Ramps read as "Keep right" with no name.
- FAT fast-seek. Without it, a seek deep into the 139 MB foot pack walks the FAT chain
  (see 2.).

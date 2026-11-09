# Offline map pack: design notes

Generator: `scripts/gen_map_pack.py`. Packs: `.mapwork/out/ontario-{day,night}.tpk`.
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

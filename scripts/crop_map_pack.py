#!/usr/bin/env python3
"""scripts/crop_map_pack.py IN.tpk OUT.tpk SOUTH WEST NORTH EAST [ZMIN ZMAX]

Cuts a smaller .tpk (docs/MAPS.md section 2) out of a big one: the tiles of a
box, at some zooms, byte for byte. For trying a pack on the board over the
serial console, where the whole province would take days to copy.
"""
import json, math, struct, sys


def tile_xy(lat, lon, z):
    n = 1 << z
    r = math.radians(lat)
    return int((lon + 180) / 360 * n), int((1 - math.log(math.tan(r) + 1 / math.cos(r)) / math.pi) / 2 * n)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    s, w, n, e = map(float, sys.argv[3:7])
    zmin, zmax = (int(sys.argv[7]), int(sys.argv[8])) if len(sys.argv) > 8 else (0, 99)
    f = open(src, 'rb')
    h = f.read(64)
    assert h[:4] == b'BTPK'
    (ver, hsize, tile_px, fmt, style, z0, z1, nr, rt_off, ix_off, ix_n, data_off, fsize) = struct.unpack_from('<HHHBBBBHIIIII', h, 4)
    meta_off, meta_len = struct.unpack_from('<II', h, 52)
    default_zoom = h[60]
    f.seek(meta_off); meta = json.loads(f.read(meta_len))
    f.seek(rt_off); ranges = [struct.unpack('<B3xIIHHI', f.read(20)) for _ in range(nr)]
    f.seek(ix_off); index = struct.unpack('<%dI' % (2 * ix_n), f.read(8 * ix_n))
    out_ranges, entries = [], []
    for (z, x0, y0, rw, rh, first) in ranges:
        if not zmin <= z <= zmax:
            continue
        ax, ay = tile_xy(n, w, z)
        bx, by = tile_xy(s, e, z)
        ax, ay, bx, by = max(ax, x0), max(ay, y0), min(bx, x0 + rw - 1), min(by, y0 + rh - 1)
        if ax > bx or ay > by:
            continue
        out_ranges.append([z, ax, ay, bx - ax + 1, by - ay + 1, len(entries)])
        for y in range(ay, by + 1):
            for x in range(ax, bx + 1):
                ent = first + (y - y0) * rw + (x - x0)
                entries.append((index[2 * ent], index[2 * ent + 1]))
    meta['name'] = meta.get('name', '') + ' (crop)'
    meta['bbox'] = [s, w, n, e]
    mj = json.dumps(meta).encode()
    rt = 64
    mo = rt + 20 * len(out_ranges)
    io = (mo + len(mj) + 3) & ~3
    do = (io + 8 * len(entries) + 511) & ~511
    blobs, offs, pos = bytearray(), [], do
    seen = {}
    for (off, ln) in entries:
        if not ln:
            offs.append((0, 0)); continue
        if off not in seen:
            f.seek(off); b = f.read(ln)
            seen[off] = pos
            blobs += b
            pad = (-len(b)) & 3
            blobs += b'\0' * pad
            pos += len(b) + pad
        offs.append((seen[off], ln))
    zs = [r[0] for r in out_ranges]
    head = bytearray(64)
    struct.pack_into('<4sHHHBBBBHIIIII', head, 0, b'BTPK', 1, 64, tile_px, fmt, style, min(zs), max(zs),
                     len(out_ranges), rt, io, len(entries), do, do + len(blobs))
    struct.pack_into('<iiii', head, 36, *[int(v * 1e6) for v in (s, w, n, e)])
    struct.pack_into('<II', head, 52, mo, len(mj))
    head[60] = min(max(default_zoom, min(zs)), max(zs))
    with open(dst, 'wb') as o:
        o.write(head)
        for r in out_ranges:
            o.write(struct.pack('<B3xIIHHI', *r))
        o.write(mj)
        o.write(b'\0' * (io - mo - len(mj)))
        for (off, ln) in offs:
            o.write(struct.pack('<II', off, ln))
        o.write(b'\0' * (do - io - 8 * len(entries)))
        o.write(blobs)
    print('%s: %d tiles in %d ranges, %d bytes' % (dst, len(entries), len(out_ranges), do + len(blobs)))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""Renders the Weather app's artwork (original) and writes it for the SD card.

Soft, shaded sprites the app animates over a dithered sky it draws itself:
clouds, the sun and moon with their glow, stars, rain streaks, snowflakes,
fog, lightning, and the colour condition icons for the hours and days.

Each file is LVGL RGB565A8: a 12-byte header ("BIMG", width, height, colour
format 0x14, three spare bytes), the RGB565 plane, then the alpha plane.

  python3 scripts/gen_weather_art.py OUT_DIR [preview.png]
  then copy OUT_DIR to the card as /buddy/weather/ (scripts/sd_push.py)
"""
import math, os, struct, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

RNG = np.random.default_rng(7)


# ---- helpers ----

def fbm(w, h, scale, octaves=5, seed=0):
    """Value-noise fBm in 0..1, smooth (bicubic-upsampled random grids)."""
    rng = np.random.default_rng(seed)
    out = np.zeros((h, w), np.float32)
    amp, total = 1.0, 0.0
    for o in range(octaves):
        cells = max(2, int(scale * 2 ** o))
        g = rng.random((cells + 1, cells + 1)).astype(np.float32)
        im = Image.fromarray((g * 255).astype(np.uint8)).resize((w, h), Image.BICUBIC)
        out += np.asarray(im, np.float32) / 255 * amp
        total += amp
        amp *= 0.5
    return out / total


def blur(a, r):
    im = Image.fromarray(np.clip(a * 255, 0, 255).astype(np.uint8))
    return np.asarray(im.filter(ImageFilter.GaussianBlur(r)), np.float32) / 255


def smooth(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0, 1)
    return t * t * (3 - 2 * t)


def write(path, rgb, alpha):
    """rgb: h x w x 3 floats 0..1, alpha h x w 0..1 -> RGB565A8 with a header."""
    h, w = alpha.shape
    # Ordered dither before quantising, so soft gradients don't band.
    bayer = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) / 16 - 0.5
    d = np.tile(bayer, (h // 4 + 1, w // 4 + 1))[:h, :w]
    r = np.clip(rgb[..., 0] * 31 + d, 0, 31).astype(np.uint16)
    g = np.clip(rgb[..., 1] * 63 + d, 0, 63).astype(np.uint16)
    b = np.clip(rgb[..., 2] * 31 + d, 0, 31).astype(np.uint16)
    c = (r << 11) | (g << 5) | b
    a = np.clip(alpha * 255 + 0.5, 0, 255).astype(np.uint8)
    with open(path, 'wb') as f:
        f.write(b'BIMG' + struct.pack('<HHB3x', w, h, 0x14))
        f.write(c.astype('<u2').tobytes())
        f.write(a.tobytes())


def hexrgb(v):
    return np.array([(v >> 16 & 255) / 255, (v >> 8 & 255) / 255, (v & 255) / 255], np.float32)


def solid(h, w, color):
    return np.broadcast_to(hexrgb(color), (h, w, 3)).copy()


# ---- the sky's sprites ----

def cloud(w, h, seed):
    rng = np.random.default_rng(seed)
    S = 2
    W, H = w * S, h * S
    m = Image.new('L', (W, H), 0)
    d = ImageDraw.Draw(m)
    # A heap of puffs: big ones on top, smaller ones rounding off the base.
    base_y = H * 0.66
    n = int(rng.integers(5, 8))
    for i in range(n):
        t = (i + 0.5) / n
        x = W * (0.16 + 0.68 * t + rng.uniform(-0.035, 0.035))
        r = H * (0.15 + 0.2 * math.sin(math.pi * t) ** 0.8 + rng.uniform(-0.02, 0.05))
        y = base_y - r * rng.uniform(0.35, 0.7)
        d.ellipse((x - r, y - r, x + r, y + r), fill=255)
    for i in range(n + 2):
        t = i / (n + 1)
        x = W * (0.13 + 0.74 * t)
        r = H * rng.uniform(0.1, 0.15)
        d.ellipse((x - r, base_y - r * 0.6, x + r, base_y + r * 1.0), fill=255)
    mask = np.asarray(m.resize((w, h), Image.BOX), np.float32) / 255
    soft = blur(mask, 6)
    tex = fbm(w, h, 4, 5, seed)
    wisp = fbm(w, h, 9, 3, seed + 50)
    alpha = smooth(0.12, 0.6, soft + (tex - 0.5) * 0.34 + (wisp - 0.5) * 0.12)
    # Lit from above: white tops, a soft blue-grey underside where it's thick.
    above = blur(np.roll(mask, int(h * 0.14), axis=0), 12)
    yy = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    shade = np.clip((0.1 + 0.9 * yy) * above * 1.25, 0, 1) * 0.62
    rgb = hexrgb(0xffffff) * (1 - shade[..., None]) + hexrgb(0xaab8cc) * shade[..., None]
    rgb = rgb * (0.95 + 0.05 * tex[..., None])
    return rgb, alpha


def sun(size=260):
    c = size / 2
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    r = np.hypot(x - c + 0.5, y - c + 0.5)
    core = smooth(36.5, 33.5, r)
    glow = (0.62 * np.exp(-np.maximum(r - 34, 0) / 22) + 0.28 * np.exp(-r / 85)) * smooth(c, c - 30, r)
    alpha = np.clip(np.maximum(core, glow * (1 - core)), 0, 1)
    inner = hexrgb(0xfffdf2) * (1 - (r / 34)[..., None] * 0.08)
    rgb = hexrgb(0xffd25a) * (1 - core[..., None]) + inner * core[..., None]
    return rgb, alpha


def moon(size=130):
    c = size / 2
    R = 32
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    dx, dy = (x - c) / R, (y - c) / R
    rr = dx * dx + dy * dy
    disc = smooth(1.06, 0.96, np.sqrt(rr))
    z = np.sqrt(np.clip(1 - rr, 0, 1))
    light = np.clip(-0.45 * dx - 0.35 * dy + 0.82 * z, 0, 1)
    maria = smooth(0.52, 0.66, fbm(size, size, 2.5, 4, 11))
    body = hexrgb(0xf3f0e4) * (0.55 + 0.45 * light)[..., None] * (1 - 0.18 * maria)[..., None]
    halo = 0.32 * np.exp(-np.maximum(np.sqrt(rr) * R - R, 0) / 14) * smooth(c, c - 18, np.sqrt(rr) * R)
    alpha = np.clip(np.maximum(disc, halo * (1 - disc)), 0, 1)
    rgb = hexrgb(0xcdd7ff) * (1 - disc[..., None]) + body * disc[..., None]
    return rgb, alpha


def dot(size, sigma, color=0xffffff, peak=1.0):
    c = (size - 1) / 2
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    a = peak * np.exp(-((x - c) ** 2 + (y - c) ** 2) / (2 * sigma * sigma))
    return solid(size, size, color), a


def drop(w=3, h=44):
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    across = np.exp(-((x - (w - 1) / 2) ** 2) / 0.9)
    along = (y / (h - 1)) ** 1.6
    return solid(h, w, 0xdbe9ff), np.clip(across * along * 0.85, 0, 1)


def fog_band(w=560, h=120, seed=3):
    y = np.linspace(-1, 1, h, dtype=np.float32)[:, None]
    v = np.exp(-(y ** 2) / (2 * 0.32 ** 2))
    n = fbm(w, h, 4, 4, seed)
    edge = np.minimum(np.linspace(0, 1, w, dtype=np.float32) * 6, np.linspace(1, 0, w, dtype=np.float32) * 6)
    a = np.clip(v * (0.45 + 0.55 * n) * np.clip(edge, 0, 1)[None, :], 0, 1) * 0.6
    return solid(h, w, 0xffffff), a


def bolt(w=100, h=260):
    S = 4
    m = Image.new('L', (w * S, h * S), 0)
    d = ImageDraw.Draw(m)
    pts = [(0.62, 0.0), (0.4, 0.34), (0.58, 0.36), (0.32, 0.7), (0.5, 0.72), (0.24, 1.0)]
    pts = [(x * w * S, y * h * S) for x, y in pts]
    d.line(pts, fill=255, width=4 * S, joint='curve')
    core = np.asarray(m.resize((w, h), Image.BOX), np.float32) / 255
    glow = blur(core, 9) * 1.6
    alpha = np.clip(np.maximum(core, glow), 0, 1)
    rgb = hexrgb(0xb9c6ff) * (1 - core[..., None]) + hexrgb(0xfffbe8) * core[..., None]
    return rgb, alpha


# ---- condition icons: colour, SF-Symbols-like, drawn at 8x ----

IC = 40
SS = 8


def icon_canvas():
    return Image.new('RGBA', (IC * SS, IC * SS), (0, 0, 0, 0))


def u(v):
    return v * SS


def d_cloud(d, ox, oy, s, fill):
    for cx, cy, r in ((12, 20, 7.5), (20, 15, 9.5), (28, 20, 7)):
        d.ellipse((u(ox + (cx - r) * s), u(oy + (cy - r) * s), u(ox + (cx + r) * s), u(oy + (cy + r) * s)), fill=fill)
    d.rounded_rectangle((u(ox + 5 * s), u(oy + 18 * s), u(ox + 35 * s), u(oy + 27.5 * s)), radius=int(u(4.75 * s)), fill=fill)


def d_cloud_gap(d, ox, oy, s, gap):
    for cx, cy, r in ((12, 20, 7.5), (20, 15, 9.5), (28, 20, 7)):
        r2 = r + gap
        d.ellipse((u(ox + (cx - r2) * s), u(oy + (cy - r2) * s), u(ox + (cx + r2) * s), u(oy + (cy + r2) * s)), fill=(0, 0, 0, 0))
    d.rounded_rectangle((u(ox + (5 - gap) * s), u(oy + (18 - gap) * s), u(ox + (35 + gap) * s), u(oy + (27.5 + gap) * s)),
                        radius=int(u((4.75 + gap) * s)), fill=(0, 0, 0, 0))


def d_sun(d, cx, cy, r, rays=True):
    Y = (255, 204, 0, 255)
    d.ellipse((u(cx - r), u(cy - r), u(cx + r), u(cy + r)), fill=Y)
    if rays:
        for a in range(0, 360, 45):
            x1, y1 = cx + (r + 3) * math.cos(math.radians(a)), cy + (r + 3) * math.sin(math.radians(a))
            x2, y2 = cx + (r + 7) * math.cos(math.radians(a)), cy + (r + 7) * math.sin(math.radians(a))
            d.line((u(x1), u(y1), u(x2), u(y2)), fill=Y, width=int(u(2.4)))
            for x, y in ((x1, y1), (x2, y2)):
                d.ellipse((u(x - 1.2), u(y - 1.2), u(x + 1.2), u(y + 1.2)), fill=Y)


def d_moon(d, cx, cy, r, im):
    M = (245, 240, 220, 255)
    d.ellipse((u(cx - r), u(cy - r), u(cx + r), u(cy + r)), fill=M)
    d.ellipse((u(cx - r + r * 0.75), u(cy - r - r * 0.45), u(cx + r + r * 0.75), u(cy + r - r * 0.45)), fill=(0, 0, 0, 0))


def icon(kind):
    im = icon_canvas()
    d = ImageDraw.Draw(im)
    W = (255, 255, 255, 255)
    blue = (76, 195, 255, 255)
    if kind == 'sun':
        d_sun(d, 20, 20, 8.5)
    elif kind == 'moon':
        d_moon(d, 19, 21, 12, im)
    elif kind in ('partly_day', 'partly_night'):
        if kind == 'partly_day':
            d_sun(d, 14, 13, 6.5)
        else:
            d_moon(d, 14, 13, 8.5, im)
        d_cloud_gap(d, 4, 9, 0.95, 2.2)
        d_cloud(d, 4, 9, 0.95, W)
    else:
        d_cloud(d, 1, -1, 1.0, W if kind != 'storm' else (220, 224, 232, 255))
        if kind == 'fog':
            for i, (x0, x1) in enumerate(((7, 33), (11, 29))):
                y = 31 + i * 5
                d.rounded_rectangle((u(x0), u(y - 1.3), u(x1), u(y + 1.3)), radius=int(u(1.3)), fill=(200, 208, 216, 255))
        elif kind in ('drizzle', 'rain'):
            n, ln = (3, 3.5) if kind == 'drizzle' else (3, 7)
            for i in range(n):
                x = 12 + i * 8
                d.line((u(x), u(31), u(x - 1.6), u(31 + ln)), fill=blue, width=int(u(2.6)))
                for px, py in ((x, 31), (x - 1.6, 31 + ln)):
                    d.ellipse((u(px - 1.3), u(py - 1.3), u(px + 1.3), u(py + 1.3)), fill=blue)
        elif kind == 'snow':
            for i in range(3):
                x, y = 12 + i * 8, 34 if i != 1 else 37
                d.ellipse((u(x - 2.2), u(y - 2.2), u(x + 2.2), u(y + 2.2)), fill=W)
        elif kind == 'storm':
            Y = (255, 204, 0, 255)
            d.polygon([(u(22), u(28)), (u(16), u(36)), (u(20), u(36)), (u(17), u(41)), (u(25), u(33)), (u(21), u(33)), (u(24), u(28))], fill=Y)
    small = im.resize((IC, IC), Image.BOX)
    a = np.asarray(small, np.float32) / 255
    alpha = a[..., 3]
    rgb = np.where(alpha[..., None] > 0, a[..., :3] / np.maximum(alpha[..., None], 1e-6), 0)
    return np.clip(rgb, 0, 1), alpha


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'weather-art'
    os.makedirs(out, exist_ok=True)
    art = {}
    for i, (w, h) in enumerate(((320, 170), (260, 150), (360, 190), (220, 130))):
        art[f'cloud{i}'] = cloud(w, h, 100 + i)
    art['sun'] = sun()
    art['moon'] = moon()
    art['star'] = dot(9, 1.3)
    art['flake'] = dot(13, 2.4)
    art['drop'] = drop()
    art['fog'] = fog_band()
    art['bolt'] = bolt()
    for k in ('sun', 'moon', 'partly_day', 'partly_night', 'cloud', 'fog', 'drizzle', 'rain', 'snow', 'storm'):
        art['i_' + k] = icon(k)
    total = 0
    for name, (rgb, a) in art.items():
        p = os.path.join(out, name + '.bimg')
        write(p, rgb, a)
        total += os.path.getsize(p)
    print(len(art), 'files,', total // 1024, 'KB in', out)
    if len(sys.argv) > 2:
        sheet = Image.new('RGB', (1400, 820), (0, 0, 0))
        def put(bg, names, y):
            x = 10
            for name in names:
                rgb, a = art[name]
                rgba = Image.fromarray(np.dstack([np.clip(rgb * 255, 0, 255), np.clip(a * 255, 0, 255)]).astype(np.uint8), 'RGBA')
                if name.startswith('i_'):
                    rgba = rgba.resize((rgba.width * 2, rgba.height * 2), Image.LANCZOS)
                bg.paste(rgba, (x, y), rgba)
                x += rgba.width + 10
        day = Image.new('RGB', (1400, 300), (58, 116, 205))
        put(day, ['cloud0', 'cloud1', 'cloud2', 'cloud3'], 30)
        night = Image.new('RGB', (1400, 300), (12, 20, 44))
        put(night, ['sun', 'moon', 'star', 'flake', 'drop', 'bolt', 'fog'], 10)
        icons = Image.new('RGB', (1400, 200), (30, 40, 60))
        put(icons, [k for k in art if k.startswith('i_')], 50)
        sheet.paste(day, (0, 0)); sheet.paste(night, (0, 300)); sheet.paste(icons, (0, 610))
        sheet.save(sys.argv[2])


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""Draws Buddy's app glyphs (original artwork) and writes them as LVGL A8 masks.

Each glyph is drawn white-on-transparent at 8x, then box-filtered down, so edges
are properly anti-aliased. Output: core/buddy_ui/icons/bui_glyphs.c
Run: python3 scripts/gen_icons.py [preview.png]
"""
import math, os, sys
from PIL import Image, ImageDraw

PX = 48            # glyph size on the device
SS = 8             # supersampling
S = PX * SS
ON, OFF = 255, 0

def canvas():
    im = Image.new('L', (S, S), OFF)
    return im, ImageDraw.Draw(im)

def u(v):            # glyph units (0..48) to canvas pixels
    return v * SS

def line(d, pts, w, fill=ON):
    pts = [(u(x), u(y)) for x, y in pts]
    d.line(pts, fill=fill, width=int(u(w)), joint='curve')
    r = u(w) / 2
    for x, y in (pts[0], pts[-1]):
        d.ellipse((x - r, y - r, x + r, y + r), fill=fill)

def circle(d, cx, cy, r, fill=ON):
    d.ellipse((u(cx - r), u(cy - r), u(cx + r), u(cy + r)), fill=fill)

def ring(d, cx, cy, r, w, fill=ON):
    d.ellipse((u(cx - r), u(cy - r), u(cx + r), u(cy + r)), outline=fill, width=int(u(w)))

def rrect(d, x0, y0, x1, y1, r, fill=ON):
    d.rounded_rectangle((u(x0), u(y0), u(x1), u(y1)), radius=int(u(r)), fill=fill)

def poly(d, pts, fill=ON):
    d.polygon([(u(x), u(y)) for x, y in pts], fill=fill)

def arc(d, cx, cy, r, a0, a1, w, fill=ON):
    pts = [(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)))
           for a in [a0 + (a1 - a0) * i / 40 for i in range(41)]]
    line(d, pts, w, fill)

# ---- glyphs ----

def mic():
    im, d = canvas()
    rrect(d, 17, 5, 31, 30, 7)                     # capsule
    arc(d, 24, 21, 12.5, 0, 180, 3.2)              # cradle
    line(d, [(24, 34), (24, 41)], 3.2)             # stem
    line(d, [(17, 42.5), (31, 42.5)], 3.2)         # foot
    return im

def notes():
    im, d = canvas()
    rrect(d, 9, 6, 39, 43, 6)
    for y in (17, 24, 31):
        line(d, [(15, y), (33, y)], 2.6, OFF)
    line(d, [(15, 38), (25, 38)], 2.6, OFF)
    return im

def music():
    im, d = canvas()
    poly(d, [(18, 13), (40, 7), (40, 13), (18, 19)])           # beam
    line(d, [(19.2, 14), (19.2, 34)], 3)                      # stems
    line(d, [(38.8, 8.5), (38.8, 29)], 3)
    for cx, cy in ((14, 35), (33.6, 30)):                       # heads, tilted
        h = Image.new('L', (S, S), 0); hd = ImageDraw.Draw(h)
        hd.ellipse((u(cx - 6.4), u(cy - 4.6), u(cx + 6.4), u(cy + 4.6)), fill=255)
        h = h.rotate(22, center=(u(cx), u(cy)), resample=Image.BICUBIC)
        im.paste(255, mask=h)
    return im

def maps():
    im, d = canvas()
    # three folded panels, the middle one set back
    poly(d, [(5, 12), (17, 7), (17, 38), (5, 43)])
    poly(d, [(19.5, 7), (28.5, 12), (28.5, 43), (19.5, 38)])
    poly(d, [(31, 12), (43, 7), (43, 38), (31, 43)])
    # a dashed route across them
    for x, y in ((10, 33), (13.5, 27)):
        circle(d, x, y, 1.7, OFF)
    for x, y in ((22.5, 22), (25.5, 18)):
        circle(d, x, y, 1.7, OFF)
    circle(d, 37, 15, 2.6, OFF)
    return im

def chat():
    im, d = canvas()
    rrect(d, 5, 8, 43, 35, 11)
    poly(d, [(12, 31), (21, 34), (10, 43)])                   # tail
    for x in (15, 24, 33):
        circle(d, x, 21.5, 3, OFF)
    return im

def compass():
    im, d = canvas()
    ring(d, 24, 24, 19.5, 3)
    for ang in (0, 90, 180, 270):                               # cardinal ticks
        c, n = math.cos(math.radians(ang)), math.sin(math.radians(ang))
        line(d, [(24 + 13.6 * c, 24 + 13.6 * n), (24 + 15.2 * c, 24 + 15.2 * n)], 2.2)
    poly(d, [(24, 8.5), (29, 24), (19, 24)])                    # north, solid
    poly(d, [(24, 39.5), (29, 24), (19, 24)])                   # south
    poly(d, [(24, 35), (26.4, 25.6), (21.6, 25.6)], OFF)        # ... hollow
    circle(d, 24, 24, 1.7, OFF)
    return im

def backtrack():
    im, d = canvas()
    # breadcrumbs from the bottom right, back to where it started
    pts = [(39, 40), (31.5, 37.5), (26.5, 31.5), (24.5, 24.5)]
    for i, (x, y) in enumerate(pts):
        circle(d, x, y, 2.8 + 0.3 * i)
    circle(d, 15, 14, 9.5)
    circle(d, 15, 14, 3.8, OFF)
    return im

def folder():
    im, d = canvas()
    rrect(d, 5, 9, 23, 20, 4)                                  # tab
    rrect(d, 5, 13, 43, 40, 5)
    line(d, [(8, 17.2), (40, 17.2)], 1.8, OFF)                 # lip
    return im

def palette():
    im, d = canvas()
    circle(d, 24, 24, 19.5)
    circle(d, 31, 33, 6.4, OFF)                                 # thumb notch
    poly(d, [(31, 33), (44, 30), (44, 44), (34, 44)], OFF)
    for x, y in ((14, 21), (21, 13), (31, 13), (36.5, 21)):
        circle(d, x, y, 3.3, OFF)
    return im

def gear():
    im, d = canvas()
    teeth, ro, ri = 8, 20.5, 15.5
    pts = []
    for i in range(teeth * 4):
        a = 2 * math.pi * i / (teeth * 4) - math.pi / 2
        r = ro if i % 4 in (0, 1) else ri
        # soften: nudge the tooth corners in a little
        pts.append((24 + r * math.cos(a), 24 + r * math.sin(a)))
    poly(d, pts)
    circle(d, 24, 24, 16.5)
    circle(d, 24, 24, 7, OFF)
    return im

def weather():
    im, d = canvas()
    circle(d, 18, 18, 8.5)                         # the sun, peeking
    for a in range(0, 360, 45):
        if 20 < a < 160: continue                  # the cloud covers these
        x, y = 18 + 13.5 * math.cos(math.radians(a)), 18 + 13.5 * math.sin(math.radians(a))
        x2, y2 = 18 + 17.5 * math.cos(math.radians(a)), 18 + 17.5 * math.sin(math.radians(a))
        line(d, [(x, y), (x2, y2)], 2.8)
    # a gap round the cloud, then the cloud
    for cx, cy, r in ((20, 33, 9.5), (30, 27, 11.5), (38, 34, 8.5)):
        circle(d, cx, cy, r + 2.6, OFF)
    rrect(d, 11.5 - 2.6, 31 - 2.6, 46.5 + 2.6, 42.5 + 2.6, 8, OFF)
    for cx, cy, r in ((20, 33, 9.5), (30, 27, 11.5), (38, 34, 8.5)):
        circle(d, cx, cy, r)
    rrect(d, 11.5, 31, 46.5, 42.5, 6)
    return im

# ---- small line glyphs for the home screen's controls (28 px, thin) ----

def speaker_body(d, cut=False):
    poly(d, [(6, 18), (13, 18), (22, 10), (22, 38), (13, 30), (6, 30)])

def speaker():
    im, d = canvas()
    speaker_body(d)
    arc(d, 24, 24, 7.5, -45, 45, 2.6)
    arc(d, 24, 24, 13.5, -50, 50, 2.6)
    return im

def speaker_off():
    im, d = canvas()
    speaker_body(d)
    line(d, [(29, 18), (41, 30)], 2.8)
    line(d, [(41, 18), (29, 30)], 2.8)
    return im

def mic_line():
    im, d = canvas()
    rrect(d, 18, 5, 30, 28, 6)
    rrect(d, 20.6, 7.6, 27.4, 25.4, 3.6, OFF)
    arc(d, 24, 20, 11, 10, 170, 2.6)
    line(d, [(24, 31.5), (24, 41)], 2.6)
    line(d, [(18, 42), (30, 42)], 2.6)
    return im

def power():
    im, d = canvas()
    arc(d, 24, 26, 14, -55, 235, 2.8)
    line(d, [(24, 7), (24, 24)], 2.8)
    return im

def wifi():
    im, d = canvas()
    for r in (9, 17, 25):
        arc(d, 24, 38, r, 225, 315, 3.2)
    circle(d, 24, 38, 3.4)
    return im

def moon():
    im, d = canvas()
    circle(d, 24, 24, 16)
    circle(d, 32, 17, 14, OFF)
    return im

def airplay():
    im, d = canvas()
    # a screen, open at the bottom, over a triangle
    line(d, [(15, 33), (8, 33), (8, 9), (40, 9), (40, 33), (33, 33)], 2.8)
    poly(d, [(24, 27), (35, 41), (13, 41)])
    return im

def aod():
    # a screen kept half lit
    im, d = canvas()
    ring(d, 24, 24, 17, 2.8)
    d.pieslice((u(7), u(7), u(41), u(41)), 90, 270, fill=ON)
    return im

def clock():
    im, d = canvas()
    ring(d, 24, 24, 17, 2.8)
    line(d, [(24, 13), (24, 24), (31, 28)], 2.8)
    return im

def calendar():
    im, d = canvas()
    rrect(d, 7, 10, 41, 41, 6)
    rrect(d, 9.8, 18, 38.2, 38.2, 3.6, OFF)
    line(d, [(16, 6), (16, 12)], 2.8)
    line(d, [(32, 6), (32, 12)], 2.8)
    for x in (16, 24, 32):
        for y in (24, 32):
            circle(d, x, y, 2.1)
    return im

def keyboard():
    im, d = canvas()
    rrect(d, 4, 12, 44, 37, 5)
    rrect(d, 6.8, 14.8, 41.2, 34.2, 3, OFF)
    for y in (19.5, 25):
        for x in range(11, 39, 6):
            rrect(d, x - 1.8, y - 1.6, x + 1.8, y + 1.6, 0.8)
    rrect(d, 15, 29, 33, 31.6, 1.2)
    return im

def car():
    im, d = canvas()
    poly(d, [(9, 24), (14, 13), (34, 13), (39, 24)])          # roof
    poly(d, [(15.5, 15.5), (32.5, 15.5), (36, 23), (12, 23)], OFF)   # windows
    rrect(d, 5, 23, 43, 35, 4)                                 # body
    circle(d, 13, 29, 2.6, OFF); circle(d, 35, 29, 2.6, OFF)   # lights
    rrect(d, 8, 33, 15, 40, 2); rrect(d, 33, 33, 40, 40, 2)   # wheels
    return im

def walk():
    im, d = canvas()
    circle(d, 26, 7.5, 4)                                       # head
    line(d, [(25, 14), (22, 27)], 4.4)                          # body
    line(d, [(24, 17), (17, 22), (14, 27)], 3)                  # back arm
    line(d, [(24, 17), (30, 22), (34, 21)], 3)                  # front arm
    line(d, [(22, 27), (17, 35), (13, 42)], 3.4)                # back leg
    line(d, [(22, 27), (28, 34), (29, 42)], 3.4)                # front leg
    return im

def bike():
    im, d = canvas()
    ring(d, 11, 31, 8, 2.8); ring(d, 37, 31, 8, 2.8)            # wheels
    line(d, [(11, 31), (19, 18), (32, 18), (37, 31)], 2.8)      # frame
    line(d, [(11, 31), (23, 31), (32, 18)], 2.8)
    line(d, [(19, 18), (17, 13)], 2.8); line(d, [(14, 13), (21, 13)], 2.8)   # seat
    line(d, [(32, 18), (31, 11), (35, 11)], 2.8)                # bars
    return im

def search():
    im, d = canvas()
    ring(d, 20, 20, 12, 3.2)
    line(d, [(29, 29), (40, 40)], 4)
    return im

def cloud():
    im, d = canvas()
    for cx, cy, r in ((17, 28, 8), (26, 21, 10.5), (34, 28, 8)):
        circle(d, cx, cy, r)
    rrect(d, 9, 26, 42, 36, 5)
    for cx, cy, r in ((17, 28, 5.2), (26, 21, 7.7), (34, 28, 5.2)):
        circle(d, cx, cy, r, OFF)
    rrect(d, 11.8, 26, 39.2, 33.2, 3, OFF)
    return im

def torch():
    im, d = canvas()
    poly(d, [(14, 6), (34, 6), (34, 12), (29, 20), (19, 20), (14, 12)])
    rrect(d, 19, 20, 29, 43, 3)
    circle(d, 24, 28, 2.2, OFF)
    return im

def sun():
    im, d = canvas()
    circle(d, 24, 24, 7.5)
    for a in range(0, 360, 45):
        x, y = 24 + 12.5 * math.cos(math.radians(a)), 24 + 12.5 * math.sin(math.radians(a))
        x2, y2 = 24 + 17.5 * math.cos(math.radians(a)), 24 + 17.5 * math.sin(math.radians(a))
        line(d, [(x, y), (x2, y2)], 2.8)
    return im

def stream():
    # A play button with sound going out either side (generic, not any brand's mark).
    im, d = canvas()
    poly(d, [(19, 15), (19, 33), (33, 24)])
    arc(d, 24, 24, 15, 140, 220, 3.2)
    arc(d, 24, 24, 15, -40, 40, 3.2)
    arc(d, 24, 24, 21, 145, 215, 3.2)
    arc(d, 24, 24, 21, -35, 35, 3.2)
    return im

def gauge():
    im, d = canvas()
    arc(d, 24, 27, 17, 135, 405, 3.2)                           # the dial, open at the bottom
    for ang in (135, 180, 225, 270, 315, 360, 405):             # ticks
        c, n = math.cos(math.radians(ang)), math.sin(math.radians(ang))
        line(d, [(24 + 10.5 * c, 27 + 10.5 * n), (24 + 12.8 * c, 27 + 12.8 * n)], 2.2)
    a = math.radians(-35)                                       # the needle, well up the dial
    poly(d, [(24 + 15 * math.cos(a), 27 + 15 * math.sin(a)),
             (24 + 3 * math.cos(a + 1.57), 27 + 3 * math.sin(a + 1.57)),
             (24 + 3 * math.cos(a - 1.57), 27 + 3 * math.sin(a - 1.57))])
    circle(d, 24, 27, 4)
    circle(d, 24, 27, 1.6, OFF)
    return im

def drop():
    im, d = canvas()
    circle(d, 24, 30, 11)
    poly(d, [(24, 6), (13.5, 27), (34.5, 27)])
    return im

def bubbles():
    im, d = canvas()
    ring(d, 18, 28, 10, 3)
    ring(d, 33, 17, 7, 3)
    ring(d, 34, 35, 5, 2.8)
    return im

def cross():
    im, d = canvas()
    # a medical cross, the arms rounded
    rrect(d, 17, 6, 31, 42, 3.5)
    rrect(d, 6, 17, 42, 31, 3.5)
    return im

def pill():
    im, d = canvas()
    # a capsule on the slant, one half solid
    pts = [(10, 32), (32, 10)]
    line(d, pts, 13)
    line(d, [(14, 28), (21, 21)], 6.5, OFF)
    return im

def heart():
    im, d = canvas()
    circle(d, 17, 19, 9)
    circle(d, 31, 19, 9)
    poly(d, [(8.6, 22), (39.4, 22), (24, 40)])
    return im

def food():
    im, d = canvas()
    circle(d, 18, 29, 11.5)
    circle(d, 30, 29, 11.5)
    rrect(d, 12, 26, 36, 40, 7)
    circle(d, 24, 19, 3.2, OFF)   # the dip at the top
    line(d, [(24, 18), (25.5, 9)], 2.6)
    poly(d, [(27, 12), (35, 7), (33, 14)])
    return im

def ball():
    im, d = canvas()
    ring(d, 24, 24, 16, 3.2)
    arc(d, 4, 24, 16, -50, 50, 2.8)
    arc(d, 44, 24, 16, 130, 230, 2.8)
    line(d, [(8, 24), (40, 24)], 2.8)
    return im

def photos():
    im, d = canvas()
    rrect(d, 6, 9, 42, 39, 7)                                   # the picture
    rrect(d, 9.2, 12.2, 38.8, 35.8, 4.2, OFF)
    circle(d, 31, 18.5, 3.6)                                    # the sun
    poly(d, [(9.2, 35.8), (9.2, 31), (18, 21.5), (26, 30), (30, 26.5), (38.8, 34), (38.8, 35.8)])
    return im

SMALL = [('speaker', speaker), ('speaker_off', speaker_off), ('mic_line', mic_line), ('power', power),
         ('wifi', wifi), ('moon', moon), ('airplay', airplay), ('aod', aod), ('torch', torch), ('sun', sun),
         ('clock', clock), ('calendar', calendar), ('cloud', cloud), ('keyboard', keyboard),
         ('car', car), ('walk', walk), ('bike', bike), ('search', search), ('food', food), ('ball', ball), ('drop', drop), ('bubbles', bubbles), ('pill', pill), ('heart', heart), ('cross', cross)]
SMALL_PX = 28

GLYPHS = [('mic', mic), ('notes', notes), ('music', music), ('map', maps), ('chat', chat),
          ('compass', compass), ('backtrack', backtrack), ('folder', folder), ('palette', palette),
          ('gear', gear), ('weather', weather), ('stream', stream), ('gauge', gauge), ('photos', photos)]

def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = os.path.join(root, 'core', 'buddy_ui', 'icons', 'bui_glyphs.c')
    small = [(n, f().resize((PX, PX), Image.BOX)) for n, f in GLYPHS]
    small += [(n, f().resize((SMALL_PX, SMALL_PX), Image.BOX)) for n, f in SMALL]
    with open(out, 'w') as c:
        c.write('/* Generated by scripts/gen_icons.py: original Buddy glyphs, A8. Do not edit. */\n')
        c.write('#include "lvgl.h"\n\n')
        for n, im in small:
            data = im.tobytes()
            c.write('static const uint8_t %s_px[%d] = {\n' % (n, len(data)))
            for i in range(0, len(data), 24):
                c.write('    ' + ', '.join('0x%02x' % b for b in data[i:i + 24]) + ',\n')
            c.write('};\n')
            c.write('const lv_image_dsc_t bui_glyph_%s = {\n' % n)
            w = im.size[0]
            c.write('    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = %d, .h = %d, .stride = %d },\n' % (w, w, w))
            c.write('    .data_size = sizeof(%s_px), .data = %s_px,\n};\n\n' % (n, n))
    print('wrote', out)
    if len(sys.argv) > 1:
        # preview: each glyph on a coloured squircle, at 2x
        cols = [0xff453a, 0xff9f0a, 0xff375f, 0x30d158, 0x5e5ce6, 0x0a84ff, 0x40c8e0, 0x636366, 0xbf5af2, 0x636366, 0x0a84ff, 0x1ed760, 0xff2d55, 0xffd60a]
        D = 76 * 2
        sheet = Image.new('RGB', (len(small) * (D + 16) + 16, D + 32), (0, 0, 0))
        for i, (n, im) in enumerate(small[:len(GLYPHS)]):
            c = cols[i]
            plate = Image.new('RGB', (D, D), (c >> 16, c >> 8 & 255, c & 255))
            m = Image.new('L', (D, D), 0); ImageDraw.Draw(m).rounded_rectangle((0, 0, D - 1, D - 1), radius=int(D * 0.23), fill=255)
            g = im.resize((PX * 2, PX * 2), Image.NEAREST)
            plate.paste((255, 255, 255), ((D - PX * 2) // 2, (D - PX * 2) // 2), g)
            sheet.paste(plate, (16 + i * (D + 16), 16), m)
        x = 16
        for n, im in small:
            if im.size[0] != SMALL_PX: continue
            g = im.resize((SMALL_PX * 3, SMALL_PX * 3), Image.NEAREST)
            tile = Image.new('RGB', (SMALL_PX * 3, SMALL_PX * 3), (0, 0, 0))
            tile.paste((150, 150, 155), (0, 0), g)
            sheet.paste(tile, (x, 16)); x += SMALL_PX * 3 + 16
        sheet.save(sys.argv[1])

if __name__ == '__main__':
    main()

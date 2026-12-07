#!/usr/bin/env python3
"""Generates core/buddy_ui/fonts/custom from fonts installed on this machine.
Fonts are bitmapped into C once, at build time. Output is gitignored: SF and New
York may only be used on Apple platforms, so generated files are for your own
device and must not be published. Needs npx."""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'core/buddy_ui/fonts/custom')
RANGE = '0x20-0x7E,0xA0-0xFF,0x2013,0x2014,0x2018,0x2019,0x201C,0x201D,0x2022,0x2026,0x00B0'
# text style: (px, weight key, nearest Montserrat for the UI's symbols)
STYLES = [('caption', 13, 'regular', 14), ('footnote', 15, 'regular', 14), ('subheadline', 17, 'regular', 16),
          ('body', 20, 'regular', 20), ('headline', 22, 'semibold', 20), ('title', 28, 'bold', 28),
          ('large_title', 34, 'bold', 28)]
FAMILIES = [
    ('SF Pro', 'sf', {'regular': '/Library/Fonts/SF-Pro-Text-Regular.otf',
                      'semibold': '/Library/Fonts/SF-Pro-Text-Semibold.otf',
                      'bold': '/Library/Fonts/SF-Pro-Display-Bold.otf'}),
    # A variable font: (file, weight). Its default optical size is 256, the
    # hairline display cut, which all but vanishes at 13 to 20 px on a dark
    # screen, so each size is cut at its own optical size, and body text a step
    # heavier than Regular for the same reason.
    ('New York', 'ny', {'regular': ('/System/Library/Fonts/NewYork.ttf', 500),
                        'semibold': ('/System/Library/Fonts/NewYork.ttf', 620),
                        'bold': ('/System/Library/Fonts/NewYork.ttf', 720)}),
]
VERSION = 2   # bump to regenerate everything

_cache = tempfile.mkdtemp(prefix='buddy-fonts-')


def font_file(spec, px):
    """A static font for this size: the file itself, or a variable font cut at
    (opsz = px, wght) with fontTools."""
    if isinstance(spec, str):
        return spec
    path, wght = spec
    from fontTools.ttLib import TTFont
    from fontTools.varLib import instancer
    out = os.path.join(_cache, f'{os.path.basename(path)}-{px}-{wght}.ttf')
    if not os.path.exists(out):
        f = TTFont(path)
        axes = {a.axisTag: a for a in f['fvar'].axes}
        loc = {'wght': wght}
        if 'opsz' in axes:
            loc['opsz'] = max(axes['opsz'].minValue, min(float(px), axes['opsz'].maxValue))
        if 'GRAD' in axes:
            loc['GRAD'] = axes['GRAD'].defaultValue
        instancer.instantiateVariableFont(f, loc, inplace=True)
        f.save(out)
    return out

os.makedirs(OUT, exist_ok=True)
rows, decl = [], []
for name, key, files in FAMILIES:
    if not all(os.path.exists(f if isinstance(f, str) else f[0]) for f in files.values()):
        print('skipping', name)
        continue
    syms = []
    for style, px, weight, mont in STYLES:
        sym = f'buddy_font_{key}_{style}'
        out = os.path.join(OUT, sym + '.c')
        stamp = out + '.v'
        if not os.path.exists(out) or not os.path.exists(stamp) or open(stamp).read() != str(VERSION):
            subprocess.run(['npx', '-y', 'lv_font_conv@1.5.3', '--font', font_file(files[weight], px), '-r', RANGE, '--size', str(px),
                            '--bpp', '4', '--format', 'lvgl', '--no-compress', '--lv-font-name', sym,
                            '--lv-fallback', f'lv_font_montserrat_{mont}', '-o', out], check=True)
            open(stamp, 'w').write(str(VERSION))
        syms.append('&' + sym)
        decl.append(f'extern const lv_font_t {sym};')
    rows.append('    { "%s", { %s } },' % (name, ', '.join(syms)))
# Big numerals for a reading at a glance (the weather's temperature): SF Pro
# Display Light, digits and a few marks only.
NUMERALS_FONT = '/Library/Fonts/SF-Pro-Display-Light.otf'
NUMERALS_RANGE = '0x20,0x25,0x2B,0x2D,0x2E,0x30-0x39,0x3A,0xB0,0x2212'
# (symbol, macro, px, range, time colon). The XL is Standby's nightstand clock
# (muse_standby.c): only what a time needs (and '--:--' before it's set), as
# each glyph costs ~5 KB of flash at this size, and its colon raised to the
# digits' middle, as a clock sets it.
NUMERALS = [('buddy_font_numerals', 'BUDDY_FONT_NUMERALS', 92, NUMERALS_RANGE, False),
            ('buddy_font_numerals_m', 'BUDDY_FONT_NUMERALS_M', 56, NUMERALS_RANGE, False),
            ('buddy_font_numerals_xl', 'BUDDY_FONT_NUMERALS_XL', 168, '0x20,0x2D,0x30-0x3A', True)]


def time_colon(path):
    """A copy of the font whose ':' is its colon for between figures (SF's
    colon.uc, centred on the digits; the plain one sits low, for text)."""
    from fontTools.ttLib import TTFont
    out = os.path.join(_cache, 'time-colon-' + os.path.basename(path))
    if not os.path.exists(out):
        f = TTFont(path)
        if 'colon.uc' not in f.getGlyphOrder():
            return path
        for t in f['cmap'].tables:
            if 0x3A in t.cmap:
                t.cmap[0x3A] = 'colon.uc'
        f.save(out)
    return out


extra = ''
if os.path.exists(NUMERALS_FONT):
    for sym, macro, px, rng, colon in NUMERALS:
        out = os.path.join(OUT, sym + '.c')
        stamp = out + '.v'
        if not os.path.exists(out) or not os.path.exists(stamp) or open(stamp).read() != str(VERSION):
            font = time_colon(NUMERALS_FONT) if colon else NUMERALS_FONT
            subprocess.run(['npx', '-y', 'lv_font_conv@1.5.3', '--font', font, '-r', rng, '--size', str(px),
                            '--bpp', '4', '--format', 'lvgl', '--no-compress', '--lv-font-name', sym, '-o', out], check=True)
            open(stamp, 'w').write(str(VERSION))
        decl.append(f'extern const lv_font_t {sym};')
        extra += f'#define {macro} (&{sym})\n'
with open(os.path.join(OUT, 'buddy_fonts_custom.h'), 'w') as f:
    f.write('#pragma once\n' + '\n'.join(decl) + '\n#define BUDDY_FONTS_CUSTOM \\\n' + ' \\\n'.join(rows) + '\n' + extra)
print(len(rows), 'families,', sum(os.path.getsize(os.path.join(OUT, x)) for x in os.listdir(OUT) if x.endswith('.c')) // 1024, 'KB source')

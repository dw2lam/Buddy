#!/usr/bin/env python3
"""Generates core/buddy_ui/fonts/custom from fonts installed on this machine.
Fonts are bitmapped into C once, at build time. Output is gitignored: SF and New
York may only be used on Apple platforms, so generated files are for your own
device and must not be published. Needs npx."""
import os, subprocess, sys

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
    ('New York', 'ny', {'regular': '/System/Library/Fonts/NewYork.ttf',
                        'semibold': '/System/Library/Fonts/NewYork.ttf',
                        'bold': '/System/Library/Fonts/NewYork.ttf'}),
]

os.makedirs(OUT, exist_ok=True)
rows, decl = [], []
for name, key, files in FAMILIES:
    if not all(os.path.exists(f) for f in files.values()):
        print('skipping', name)
        continue
    syms = []
    for style, px, weight, mont in STYLES:
        sym = f'buddy_font_{key}_{style}'
        out = os.path.join(OUT, sym + '.c')
        if not os.path.exists(out):
            subprocess.run(['npx', '-y', 'lv_font_conv@1.5.3', '--font', files[weight], '-r', RANGE, '--size', str(px),
                            '--bpp', '4', '--format', 'lvgl', '--no-compress', '--lv-font-name', sym,
                            '--lv-fallback', f'lv_font_montserrat_{mont}', '-o', out], check=True)
        syms.append('&' + sym)
        decl.append(f'extern const lv_font_t {sym};')
    rows.append('    { "%s", { %s } },' % (name, ', '.join(syms)))
with open(os.path.join(OUT, 'buddy_fonts_custom.h'), 'w') as f:
    f.write('#pragma once\n' + '\n'.join(decl) + '\n#define BUDDY_FONTS_CUSTOM \\\n' + ' \\\n'.join(rows) + '\n')
print(len(rows), 'families,', sum(os.path.getsize(os.path.join(OUT, x)) for x in os.listdir(OUT)) // 1024, 'KB source')

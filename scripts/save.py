#!/usr/bin/env python3
"""scripts/save.py <gadget>: records edits made in .work/<gadget> back into
gadgets/<gadget>: changed base files as base.patch, new files under overlay/."""
import os, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKIP_DIRS = {'managed_components', '__pycache__', '.git'}
SKIP_PATHS = ('esp32/components/muse/fonts/custom', 'esp32/components/muse/avatar')
SKIP_FILES = {'dependencies.lock', 'sdkconfig', 'sdkconfig.old', '.DS_Store'}


def files(top):
    for d, dirs, names in os.walk(top):
        rel = os.path.relpath(d, top)
        dirs[:] = [x for x in dirs if x not in SKIP_DIRS and not x.startswith('build-') and x != 'build'
                   and not os.path.join(rel, x).startswith(SKIP_PATHS)]
        for n in names:
            if n not in SKIP_FILES:
                yield os.path.normpath(os.path.join(rel, n))


def main():
    g = sys.argv[1]
    base, work = os.path.join(ROOT, 'base'), os.path.join(ROOT, '.work', g)
    dest = os.path.join(ROOT, 'gadgets', g)
    overlay = os.path.join(dest, 'overlay')
    shutil.rmtree(overlay, ignore_errors=True)
    patch, new = [], 0
    for rel in sorted(files(work)):
        a, b = os.path.join(base, rel), os.path.join(work, rel)
        if not os.path.exists(a):
            os.makedirs(os.path.dirname(os.path.join(overlay, rel)), exist_ok=True)
            shutil.copy2(b, os.path.join(overlay, rel))
            new += 1
            continue
        d = subprocess.run(['git', 'diff', '--no-index', '--no-color', a, b], capture_output=True, text=True).stdout
        if d:
            patch.append(d.replace(a.lstrip('/'), rel).replace(b.lstrip('/'), rel))
    missing = [r for r in files(base) if not os.path.exists(os.path.join(work, r))]
    if missing:
        sys.exit('removed base files can\'t be recorded: ' + ', '.join(missing))
    open(os.path.join(dest, 'base.patch'), 'w').write(''.join(patch))
    print(f'{g}: {len(patch)} base files changed, {new} new')


main()

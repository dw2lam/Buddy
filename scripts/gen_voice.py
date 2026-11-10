#!/usr/bin/env python3
"""scripts/gen_voice.py [OUT_DIR] [--voice NAME]: records the spoken directions.

Every prompt is a whole phrase ("In 300 metres, turn left"), spoken by macOS
`say` straight into a 16 kHz mono 16-bit WAV (nothing is played aloud). Copy
OUT_DIR to the card as /buddy/voice; muse_say.c plays them. Default OUT_DIR is
.mapwork/out/voice. The clips are made from Apple's voices, so like the SF
fonts they stay out of git: run this on the Mac that builds the card.
"""
import argparse, os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

TURNS = {
    'turn_left': 'turn left', 'turn_right': 'turn right',
    'slight_left': 'keep left', 'slight_right': 'keep right',
    'sharp_left': 'turn sharp left', 'sharp_right': 'turn sharp right',
    'uturn': 'make a U-turn',
}
ORD = ['first', 'second', 'third', 'fourth', 'fifth', 'sixth']
for i, o in enumerate(ORD, 1):
    TURNS[f'rbt_{i}'] = f'at the roundabout, take the {o} exit'
# Said right at the turn ("Turn left now"): the roundabout's without its "at the roundabout".
NOW = {k: (t if not k.startswith('rbt_') else t.split(', ', 1)[1]) for k, t in TURNS.items()}

DIST = {50: '50 metres', 100: '100 metres', 150: '150 metres', 200: '200 metres', 250: '250 metres',
        300: '300 metres', 400: '400 metres', 500: '500 metres', 600: '600 metres', 700: '700 metres',
        800: '800 metres', 900: '900 metres', 1000: '1 kilometre', 1500: 'one and a half kilometres',
        2000: '2 kilometres'}

OTHER = {'start': 'Starting route.', 'arrived': 'You have arrived.', 'rerouting': 'Rerouting.'}


def phrases():
    for k, t in TURNS.items():
        yield k, t[0].upper() + t[1:] + '.'
        n = NOW[k]
        yield f'{k}_now', n[0].upper() + n[1:] + ' now.'
        for d, dt in DIST.items():
            yield f'{d}_{k}', f'In {dt}, {t}.'
    for d, dt in DIST.items():
        yield f'{d}_arrive', f'In {dt}, you will arrive.'
    yield 'arrive', 'You will arrive.'
    yield from OTHER.items()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out', nargs='?', default=os.path.join(ROOT, '.mapwork', 'out', 'voice'))
    ap.add_argument('--voice', default='Samantha')
    ap.add_argument('--missing', action='store_true', help='only the clips not made yet')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    n = size = 0
    for name, text in phrases():
        path = os.path.join(a.out, name + '.wav')
        if a.missing and os.path.exists(path):
            continue
        subprocess.run(['say', '-v', a.voice, '-o', path, '--file-format=WAVE', '--data-format=LEI16@16000', text],
                       check=True)
        n += 1
        size += os.path.getsize(path)
    print(f'{n} clips, {size / 1e6:.1f} MB in {a.out}')


if __name__ == '__main__':
    sys.exit(main())

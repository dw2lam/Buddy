# Buddy

Firmware for small ESP32 gadgets, split so the hardware layer can be reused.

```
core/       Reusable ESP-IDF components. ESP-IDF only, no Muse code.
  buddy_sd       microSD: mount, removal watch
  buddy_power    AXP2101: battery, USB, power key, rails
  buddy_gps      serial GPS: NMEA parser, baud detection, routes and the way back
  buddy_board    pin maps, one header per board
  buddy_ui       design system for LVGL: tokens, SwiftUI-style controls, themes
  buddy_avatar   smooth fuzzy avatars for OLED: 11 types, plain C
base/       Exact upstream Muse firmware, never edited (see base/BASE.md)
firmware/   Prebuilt base image
gadgets/
  tamagotchi/    This gadget: base.patch and overlay/ on top of base
scripts/    Set up, build, flash, save
```

## Build the Tamagotchi gadget

```sh
scripts/setup-idf.sh              # once: ESP-IDF v6.0.3
scripts/build.sh tamagotchi       # add "bench" for screenshots
scripts/flash.sh tamagotchi
```

`build.sh` assembles `.work/tamagotchi` from `base/`, the gadget's patch and overlay.
Edit there, then run `scripts/save.py tamagotchi` to record the changes. `.work/`
isn't committed, and `assemble.sh` overwrites it, so save before rebuilding.

## Fonts and maps

Fonts are generated from ones on your machine and never committed, because SF and
New York may only be used on Apple platforms: run `scripts/gen_fonts.py` before
building. Without it the themes fall back to Montserrat.

`scripts/gen_maps.py SOUTH WEST NORTH EAST OUT_DIR` draws dark offline tiles from
OpenStreetMap data. Copy `OUT_DIR` to the card as `/Maps`. Music goes in `/Music`.

Spoken directions: `scripts/gen_voice.py` records the prompts with macOS `say`
(16 kHz WAVs, nothing plays aloud) into `.mapwork/out/voice`. Copy that folder to
the card as `/buddy/voice`. Like the fonts, they aren't committed.

## Use core in another firmware

Point an ESP-IDF project at it, then add the components you need to `REQUIRES`:

```cmake
list(APPEND EXTRA_COMPONENT_DIRS "path/to/Buddy/core")
```

Core components build alone. Test the GPS parser on a computer with:

```sh
cd core/buddy_gps/test && cc -I../include test_gps.c ../buddy_nmea.c ../buddy_geo.c ../buddy_track.c -lm && ./a.out
cd core/buddy_avatar && cc -O2 -ffast-math -Iinclude test/test_avatar.c buddy_avatar.c -lm && ./a.out
```

## SDK token

Never commit it. Set it on the device over USB: send `>sdk_token=mgst_...` on the console.

See [ROADMAP.md](ROADMAP.md) for what's done and what's next.

# Buddy

Firmware for small ESP32 gadgets, split so the hardware layer can be reused.

```
core/       Reusable ESP-IDF components. ESP-IDF only, no Muse code.
  buddy_sd       microSD: mount, removal watch
  buddy_power    AXP2101: battery, USB, power key, rails
  buddy_gps      serial GPS: NMEA parser, distance and bearing
  buddy_board    pin maps, one header per board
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

## Use core in another firmware

Point an ESP-IDF project at it, then add the components you need to `REQUIRES`:

```cmake
list(APPEND EXTRA_COMPONENT_DIRS "path/to/Buddy/core")
```

Core components build alone. Test the GPS parser on a computer with:

```sh
cd core/buddy_gps/test && cc -I../include test_gps.c ../buddy_nmea.c ../buddy_geo.c -lm && ./a.out
```

## SDK token

Never commit it. Set it on the device over USB: send `>sdk_token=mgst_...` on the console.

See [ROADMAP.md](ROADMAP.md) for what's done and what's next.

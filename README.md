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
hardware/   Case CAD (STEP), print files and renders
simulator/  Run the gadget's firmware on a Mac, in a window drawn like the case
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

## Simulator

```sh
simulator/run.sh              # the gadget in a window on the Mac
simulator/run.sh --headless   # scripted, no window (send sim.help)
```

The real firmware, built for the Mac, in a window drawn from the case's CAD:
touch the glass with the mouse or trackpad, click or hold A, B, C, PWR and BOOT,
and type into text fields with the keyboard. A control panel sets battery, USB,
Wi-Fi, GPS and the mic. See [simulator/README.md](simulator/README.md).

## Case and CAD

![The case going together](hardware/images/assemble.gif)

The case is a clear PETG shell around the Waveshare ESP32-S3 AMOLED 1.75 board,
the battery, the speaker and the GPS. It is 66.9 x 78.2 x 32 mm and has a silver
MagSafe ring on the back. Everything is in [`hardware/`](hardware):

| | Files |
| --- | --- |
| `cad/` | STEP for every printed part: `front_shell`, `back_shell`, `frame`, `button_cradle`, `button_caps` (plus a spare), `plunger_boot`, `plunger_pwr`, `bed` and `magsafe_ring` |
| `print/` | Bambu Studio files for the X2D in PETG on Textured PEI: `buddy.gcode.3mf` (all parts, sliced), `buddy_project.3mf` (the project, with per-part supports), and `buddy_buttons` and `buddy_plungers` for reprinting the small parts |

<p align="center"><img src="hardware/images/exploded_labeled.jpg" width="560" alt="Exploded view with every part labelled"></p>

The front shell prints face up with tree supports from the build plate only.
Hardware: 6 x M2 x 10 bolts hold the board frame, and 2 x M2 x 12 screws hold the
back cover.

| | |
| --- | --- |
| ![On jeans](hardware/images/jeans.jpg) | ![Back on stone](hardware/images/back_stone.jpg) |
| ![Park table](hardware/images/park_table.jpg) | ![Standing on a ledge](hardware/images/standing_ledge.jpg) |
| ![Brutalist](hardware/images/brutalist_y2k.jpg) | |

![Lineup](hardware/images/lineup.jpg)

## Latest changes

- **Simulator:**
  - The case from its CAD, with working A/B/C, PWR and BOOT; trackpad swipes; Mac
    keyboard typing; a `simulator/` entry point.
  - It pairs from the Muse app over the Mac's Bluetooth as its own gadget and talks
    to your real Muse.
- **Media app:** plays the GIFs and shows the JPEGs in `Media/` on the card, big
  on the round screen. Swipe between them; tap to put a Glow, Black or
  Checkerboard backdrop behind them. GIF transparency is done properly (frames
  composited as a browser does), so a cut-out GIF shows the backdrop, not a box.
  Send files with `scripts/sd_send.py` (`>sd.serve=1` first; no spaces in names).
- **24-hour time** (Settings › Display, on by default): the face, Standby, always
  on, retro faces, Weather's hours and sunrise, and arrival times all follow it.
- **Simulator:** starts in San Francisco (on the `bayarea` pack) rather than
  Waterloo; `sim.pos=LAT,LON` moves it.
- **Maps, more than one region:** a card can hold several map regions; Maps opens
  the one that covers where you are (else the nearest) and routes with that
  region's packs. Outside every map it says "No map for where you are" (before, it
  showed the middle of Ontario with no dot). The generators take `--region`
  (`scripts/map_regions.py`: `ontario`, `bayarea` for San Francisco, Oakland and
  Berkeley, the Peninsula and San Jose).
- **Clock when asleep** (Settings › Display: Never / On the charger, the default /
  Always): going to sleep brings up the Standby clock, dim, to doze as. A tap
  brightens it; it dims again after the idle time. Opened by hand on the charger it
  stays bright, as before.
- **Standby clock:** one more swipe left after Care opens a full-screen bedside
  clock (168 px time, date, weather, charge). It stays on while plugged in, dozes as
  a dim clock on battery, and a tap switches to a deep-red night look. Swipe right
  to go back. Bench: `>ui.standby`, `>ui.standby=0`.
  - Frugal: the screen gets a frame only when something on it changes (two frames
    a minute, measured on the board). Three seconds after the last touch it rests:
    the UI ticks 4 times a second and reads touch 20 times, and away from a USB
    host (battery or a wall charger) the CPU drops to its low clock between them.
    A touch brings everything back at once. `>timers` lists LVGL's timers;
    `>standby.lowcpu=1` allows the low clock with the Mac attached, for testing.
- **Apps:** swiping right goes back from any app (it only worked from the back
  arrow); Weather goes back from its first place; fixed a crash saving a typed note.
- **Voice:**
  - The reply's mic records on a tap and sends on the next (or hold and let go).
  - "RECORDING 2.4s" shows in red while the mic is on.
  - One reply view: the card opens as Muse speaks and stays with Reply and Clear.
  - Muse keeps its size from holding to talk through thinking.
- **Charging:** the charge ring and percentage step aside during a voice turn; the
  status line doesn't repeat the level on USB.
- **Power:** holding PWR for a second opens a Restart / Shut down menu.
- **How to use** (Settings): a 16-page guide for new users, covering the buttons as
  they're mapped now, talking to Muse, AI use, and privacy.
- **Wi-Fi:**
  - Each saved network has its own page: Auto-Join, Configure IP (automatic or
    manual address, subnet, router, DNS), live details, Join, Forget.
  - Reset pairing keeps saved networks (the 5 s hold still wipes everything).
  - WPA3 networks that require H2E now join.
  - A network saved without its password says "No password saved".
- **Pairing:**
  - Unpaired, the voice pipeline waits until pairing, and the pairing Wi-Fi scan
    runs on PSRAM. Both free enough internal RAM for Wi-Fi, the scan the app
    asks for, and the SD card.
  - Fixed a boot loop after Reset pairing (the I2S buffers couldn't be allocated).
- **GPS:** the BE-220's time pulse is switchable (`>gps.led=0|1|PERIOD,ON`), and
  `>gps.valset=KEY,VALUE[,SIZE]` sets any u-blox key. Its blue light isn't on the
  time pulse, so it stays on.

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

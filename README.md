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
cad/        The case: STEP, print files, build guide and renders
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

## Screens

<p align="center"><img src="docs/images/screens/avatars.png" width="720" alt="The 13 avatars: Orb, Cushion, Puff, Bloom, Spark, Bean, Wisp, Kit, Bot, Hex, Drip, Muse and Dot"></p>

Pick an avatar by holding the face, or in Settings › Appearance. Each one shows
its mood and reacts when you tap it.

<p align="center"><img src="docs/images/screens/care.png" width="320" alt="Care: the buddy in the middle, ringed by lights, food, water, play, bath and medicine"></p>

**Care** is how you look after your buddy. Its status sits at the top, and the
buttons around it are lights, food, water, play, bath and medicine. A button
lights up in its colour when that need is taken care of.

## Case and CAD

![The case going together](cad/images/assemble.gif)

A clear PETG case around the Waveshare board, the battery, the speaker and the
GPS: 66.9 × 78.2 × 32 mm, with a steel MagSafe ring on the back. Everything is in
[`cad/`](cad): STEP for every part, the Bambu X2D print files, and a
[step-by-step build guide](cad/README.md).

| | |
| --- | --- |
| ![On jeans](cad/images/jeans.jpg) | ![Back on stone](cad/images/back_stone.jpg) |
| ![Park table](cad/images/park_table.jpg) | ![Standing on a ledge](cad/images/standing_ledge.jpg) |
| ![Brutalist](cad/images/brutalist_y2k.jpg) | |

![Lineup](cad/images/lineup.jpg)

## Feature flags

Compile-time switches, set for the Stratford demo (December 2026). Flip them back
for normal use.

| Flag | Where | Now | What it does |
| --- | --- | --- | --- |
| `MUSE_GPS_ON` | `components/muse/muse_app.c` | `0` | `0`: the GPS isn't started; a mock fix at the University of Waterloo Stratford campus (125 St. Patrick St, 43.36794, -80.98211) stands in, so Maps and directions start there. `1`: the real BE-220. |
| `WX_FIXED_NAME` / `_LAT` / `_LON` | `components/muse/muse_weather.c` | Stratford | Weather for a fixed place instead of the Wi-Fi location. |
| `HOLD_TO_TALK_MS` | `components/muse/muse_input.c` | `250` | How long BOOT is held before the mic opens. |
| `WAIT_QUIET_S` | `components/muse/muse_voice.c` | `8` | Seconds of waiting for Muse before a counter shows. |
| `ARENA_CAP` / `ARENA_KEEP` | `components/muse/muse_nav.c` | 360 / 192 KB | The most route memory Maps sets aside when it opens, and what it leaves for the tiles. |

## Tool calling (Muse commands)

Muse can call commands on the gadget during a conversation. When the device
connects, it lists them in `link.register` (`main/noise_control.cpp`, each one an
`add_command(commands, name, description, required, optional)` with a JSON
schema). Muse then invokes them over the control connection, and
`on_ws_command()` in `main/app.c` handles each call. A handler checks its
parameters and returns `{ok, payload}` or `command_error(code, message)`. Slow
work returns `{"_async": true}` and answers later with
`noise_ctrl_send_command_result`. Handlers run on Link's task, so anything that
touches the screen is queued for the UI task (`muse_quick_torch_request`,
`muse_nav_request`, `muse_ui_open_app_request`).

| Command | Status | What it does |
| --- | --- | --- |
| `maps.directions` | works | `destination`, optional `mode` (drive/walk/bike). It opens Maps, finds the place and routes from where the gadget is, then replies with the time and distance (async). |
| `device.flashlight` | works | `on`, optional `brightness` 1–100. |
| `apps.open` | not called yet | `app`: Music, Media (also "video" or "photos"), Maps, Weather and the rest. |
| `device.health`, `device.discover` | from base | Status and what the gadget can do. |
| `display.draw_url`, `display.draw_file`, `display.show_animation` | from base | Put a picture or animation on the screen. |
| `voice.configure`, `sensors.read`, `camera.capture`, `device.ota` | from base | Where the board supports them. |

A new command needs three things: an `add_command` entry with a clear
description (Muse chooses tools by it), a handler in `on_ws_command`, and a
console twin for testing without Muse (`>nav=DEST`, `>torch=PCT`). The device
logs `invoke request: command=…` when Muse calls one, and `said: …` with its reply.

## Work in progress

- **`apps.open`** (open an app on the gadget, such as Music or Media for "play
  video") is registered with Muse and handled on the device, but Muse doesn't
  call it yet. Asked to "open music", it opened Music on the paired Mac instead.
  It needs Muse to prefer the gadget's command.
- **Enterprise Wi-Fi** (eduroam) joins, but the server's certificate isn't checked
  yet.
- **Maps:** routes are verified from the console (`>nav=`) and through Muse's
  `maps.directions`. Opening Maps from the touchscreen after the memory changes
  hasn't been retested on the device.
- **Console logging:** the device logs the first 200 characters of each Muse reply
  (`said:`), for checking answers over USB. Take it out before a release.
- **Upstream SDK:** `muse-gadget-sdk` main is far ahead of `base/` (capability
  registry, `device.guide`, WASM apps) and isn't merged.

## Latest changes

- **Wi-Fi with a login:** WPA2/WPA3-Enterprise networks such as eduroam ask for a
  username, then the password. Each saved network's page has a Username row.
- **Fixed a crash** typing into Wi-Fi fields: an old keyboard's delete ran after
  the new one was made.
- **Talking:** holding BOOT opens the mic after 250 ms.
- **Replies:** the answer shows up as soon as it's in, rather than after a silent
  reading-pace delay. That's about 2.6 s on the device, from about 12 s. Three
  dots show while it's still coming, and the text shrinks to fit without
  scrolling. There's no "NOTE SENT" or thinking screen in between.
- **Muse commands:** `device.flashlight` (`on`, `brightness` 1–100) turns the
  torch on and off, verified end to end with Muse. Console: `>torch=PCT`.
- **Maps memory:** Maps had stopped finding room to open or route. It now reads
  the tile index from the card as it goes (about 400 KB less in memory), drops
  the home-screen pictures first, and sets route memory aside as it opens.
  Stratford to the Festival Theatre (1.8 km) and to Kitchener City Hall (46.8
  km, about 5 s) both route.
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

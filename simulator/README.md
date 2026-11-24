# Simulator

The Tamagotchi gadget's real firmware, built for the Mac. It runs the same code as
the board (UI, pet, apps, settings, Wi-Fi logic, voice loop) on top of small
stand-ins for the hardware. The window is drawn like the printed case, so you can
test the device without flashing it.

```sh
simulator/run.sh                  # build if needed, open the window
simulator/run.sh --headless       # no window; type commands on stdin (send sim.help)
simulator/run.sh --help           # every option
```

Needs Xcode's command-line tools, CMake and Ninja (`brew install cmake ninja`). The
first build takes a minute. The fonts come from `scripts/gen_fonts.py`, as for the
board.

## Where it lives

| Path | What |
| --- | --- |
| `simulator/run.sh` | The entry point. Assembles `.work/tamagotchi` if it's missing, then builds and runs "Muse Simulator.app". |
| `gadgets/tamagotchi/overlay/esp32/simulator/ws175/` | Its source: `src/` (hardware stand-ins, window, panel) and `CMakeLists.txt` (which firmware files it builds). |
| `.work/tamagotchi/esp32/simulator/build-sim/` | The build (not committed). |
| `.work/tamagotchi/esp32/simulator/build-sim-data/` | Its microSD card (`sd/`) and settings (`state/`, the stand-in for flash). |

It builds from `.work/tamagotchi`, like the board. Edit there, run
`scripts/save.py tamagotchi` to keep the changes, and the next run picks them up.

## Using it

The case is drawn from its CAD (`case_geom.py` reads `Final Project/buddy_case.py`).
The three teal buttons A, B and C sit under the screen; PWR (upper) and BOOT (lower)
stick out of the right-hand side. Hover over a button for its name.

| Do this | To |
| --- | --- |
| Click, drag or long-press the glass | Touch, as with a finger |
| Two-finger swipe on the trackpad | Swipe across the screen |
| Click or hold A, B, C, PWR or BOOT | Press or hold the real buttons (BOOT = talk, PWR held 1 s = power menu) |
| Keys A, B, C | Hold that button |
| Arrow keys | Swipe |
| Space | Hold BOOT (talk) |
| Type while a text field is open | Type into it (Return sends, Cmd-V pastes) |
| P | Save a PNG of the screen |
| 1, 2, 3 | 1x, actual size, 2x |
| Cmd-, | Control panel: battery, USB, Wi-Fi, GPS, mic, replies |

### Headless

`--headless` runs the same firmware without a window. Commands come on stdin, one
per line: `wait:ready`, `wait:MS`, `shot:PATH` (a PNG of the panel), `sim.tap=X,Y`,
`sim.swipe=X1,Y1,X2,Y2,MS`, `sim.boot=down|up`, `sim.btn=a,double`, `sim.usb=1`,
`sim.reply=TEXT`, and any `>` bench command the board takes (`>ui.settings=wifi`,
`>ui.guide`, `>btn=a.hold`...). `sim.help` lists them all. `--state DIR` points it at
another settings folder, so a test doesn't change yours.

## What's real and what's simulated

- **The firmware:** everything above the hardware is the board's own code.
- **Wi-Fi:** made-up networks ("Home", "Buddy-Guest"...) in range or not, set from
  the panel. Once joined, traffic goes through the Mac, so Weather, Maps search and
  routing reach the real services.
- **Muse:** real once it's paired, a stand-in until then.
  - **Pair it like the board:** open it from `simulator/run.sh` (with a window),
    allow Bluetooth when macOS asks, then in the Muse app go to Settings › Devices ›
    Developer mode › Add Device. Pick `MuseGadget-XXXXXX` (the simulator's own
    name, shown on its face) and hold BOOT briefly to confirm the code. Any network
    you pick works, since it uses the Mac's internet.
  - **Or with a device token:** Settings › Muse › Device token, `>hatch.token=...`,
    or `MUSE_HATCH_TOKEN` in the environment. The token stays in memory only.
  - **Unpaired, with no token:** a stand-in "hears" the note and replies with the
    panel's reply text, so the voice screens still run end to end offline.
    `--no-ble` (the default with `--headless`) keeps the stand-in ready without
    pairing.
  - **Its identity:** it is its own gadget. Its pairing is kept in
    `build-sim-data/state/link_secrets.txt` (readable only by you). `--fresh`
    forgets it, and so does Settings › Muse › Reset pairing.
- **Audio:** recorded from a simulated mic level. Replies don't play on the Mac
  unless you turn the speaker on (`sim.speaker=1`).
- **GPS, battery, charging, SD card, motion:** set from the panel or with `sim.*`
  commands.
- **Timing:** it throttles to the board's display speed (`--fast` to skip that), and
  `--free-int` and `--largest` set aside internal RAM the way the radios do, so
  out-of-memory paths behave as on the board.

# Roadmap

Status of the Tamagotchi gadget and the reusable core. Hardware: Waveshare
ESP32-S3-Touch-AMOLED-1.75, 16 MB flash, 8 MB PSRAM, round 466x466 AMOLED.

## Done, tested on the device

Tested by driving the real UI with simulated touch and GPS, on the board:

- Muse firmware, paired, chat working (fixed upstream's internal RAM failure on this board)
- microSD: mount, read and write, Files app
- Buddy UI theme library: Apple, Editorial, Muse and Terminal themes, live switching
- App drawer: swipe up, honeycomb of 10 apps
- Avatars: 11 original fuzzy characters at up to 59 fps, colour, 4 movement styles, skin, dancing
- Recorder: WAV to the card, checked by pulling the file back
- Notes: typed and voice notes, saved to the card
- Music: MP3 and WAV, playlist, avatar dances along
- Compass, Backtrack: simulated walk out and back to "Arrived"
- Maps: offline tiles with zoom, pan and position dot
- Tilt: the avatar leans with the board's QMI8658, settles back level; shake makes it dizzy (three quick shakes, a frown); Roll (queue 16) rolls it round the screen
- Home styles in the theme library: Classic, Minimal (just the avatar, controls on a tap, hold it to talk), Glow
- Voice glow: Flow and Beam looks, five palettes, round the rim while listening, thinking and speaking
- App icons: original glyph set (`scripts/gen_icons.py`), drawn into the theme's plates
- Stock Muse avatar kept as a choice, with its own preview
- Watch-style navigation: face, apps below it, Settings beside the apps; every app opens from the drawer and goes back to it
- Face editor over the live face (hold the avatar, the Style app, or Settings > Appearance): swipes follow the finger; left/right slides the category ribbon, up/down slides the avatar out and the next in over a choice wheel; Theme is a preset section of its own, the rest list real choices only
- Always on (Settings > Sleep): asleep, the face stays up, dim, with the avatar dozing; Wake on motion: picking it up wakes the screen (QMI8658 move detection)
- Subtle home controls: thin mute, mic and power glyphs with no plates
- New York legible: cut at each size's own optical size (the variable font's default is its hairline display cut)
- Face at rest: Muse animates at a steady 30 fps (was ~34, uneven), the UI core ~40% busy (was ~85%); a swipe from the face starts after a ~20 ms catch-up of Muse's area, not a 60 ms repicture; whole-screen redraws are copied into the page's picture as they go
- Swipe pictures in four strips, a PSRAM cache: kept for the page and the one being swiped to, let go under 128 KB free, none in the first 15 s
- Memory: AirPlay only while the Music app is open and switched on, its buffer 4 s (was 8 s, 1.4 MB); compact voice buffers on this board (~220 KB, was ~830 KB); charging screen off (on the charger the home just dims)
- Server outages: the link's reconnect wait no longer starts over on each credential refresh, and after two minutes of failures it rises to 60 s (was a TLS handshake every 2-8 s while the VM answered 502)

## Needs real hardware to confirm

- [ ] BE-220 on GPIO17/18: a real fix (the driver finds its baud rate itself; its specs aren't published)
- [ ] GPIO buttons on GPIO16, 43, 44: only their actions are tested, through `>btn=`
- [ ] Speaker: playback runs but no speaker has been attached
- [ ] Battery readings and sleeping on battery
- [ ] Pulling and reinserting the microSD card
- [ ] Send to Muse from a note

## Queue (in order, 2026-11-09)

1. [partly done: 80 MHz in, avatar held still while sliding; full-screen frames still ~35 ms of LVGL drawing] Smoother swipes: panel link 40 -> 80 MHz (built; check the screen for glitches), and the avatar drawn once and reused while a page slides, not re-rendered every frame (~15 ms of each ~41 ms full-screen frame)
2. [done 547562d] Clean home: the Wi-Fi and battery icons go (they blink); a Quick Actions page to the left of the face with Wi-Fi, battery, mute, mic, AirPlay, Always on, brightness, sleep and power
3. [done 5c3eefa] Swipe up from the very bottom edge to close an app, with a floating bar that shows only while dragging (built; to test)
4. [done 5c3eefa] Keyboard: full QWERTY for the circle, Done as the editor's pill at the bottom (built; to test)
5. [done 5c3eefa; stop now frees the receiver (PSRAM) and its buffers moved out of internal RAM; to test on the board] AirPlay switch in Music, off by default so it costs no RAM or power (built; to test)
6. [done 9b59184] Weather art redone: pre-rendered soft clouds, sun glow, moon, rain, snow, fog, lightning and colour icons, kept on the SD card; dithered sky
7. [done: clock + date + weather complication on the face, chosen in the editor] Clock: set from the network (SNTP, zone from the weather's offset); on the face on/off, layouts Clock and Clock + date; a weather complication on/off
8. [built: Settings > Display > Muse dozing / Clock / Weather; to test on the board] Always on styles: clock + avatar; weather background (from the Weather app) with the forecast
9. [done 291e834] Boot screen: an Apple-style spinning loader
10. [done, tested on the board with the battery 2026-11-11: battery % from the voltage (the AXP2101 gauge has no profile for it and said 5 % of a 60 % cell); the ring no longer breathes (that lagged the face); a full-screen charging view, Off / Waves / Glow bar (Settings > Battery or the face editor's Charging), drawn straight to the panel at 30 fps (~6 ms a frame), up on plugging in or 20 s idle on the face, kept awake 3 min, a touch ends it; bench chgview=, charge=] Charging: the whole display ring fills as it charges, plus a charging animation when plugged in
11. [done: tested on the board 2026-11-09 (+ City search, pick, swipe between places)] Weather: saved locations (swipe between them, as the iPhone's), pin the current place or a city (Open-Meteo geocoding to find one)
12. [done dfcf293, then superseded 0fe1800: full QWERTY back with suggestions, tap-point autocorrect and swipe typing] Keyboard keys bigger: at 466 px a QWERTY key is ~3.4 mm wide (a phone's ~6 mm); a zoomed half-keyboard, keys twice the size, swipe or tap to the other half
13. [done] Settings: a Display & Brightness page (out of Sound): brightness, Always On and its dim level, sleep timer, auto brightness. The board has no light sensor, so "auto" follows the time of day: dimmer after sunset, from the weather's sunrise and sunset
14. [done: full packs on the card over Wi-Fi, 60 fps while moving (ac86d58), Wi-Fi location (a16a2ce)] Maps: offline Ontario packs (London - Waterloo - Toronto, day and night, built: scripts/gen_map_pack.py, docs/MAPS.md); on-device viewer muse_map.c (tile cache, loader task, compose per frame, fling, zoom) written, needs testing on the board; the full packs go onto the card through a card reader
15. [done 214ade3 + 0fe1800: long-press a pin, car/walk/bike, route line, turn list, search by name, Go = live turn by turn (banner, ETA bar, step advance, reroute, arrival; tested by GPS replay), locate button; spoken prompts done: whole-phrase clips from scripts/gen_voice.py on the card in /buddy/voice, told at 1 km/300 m/at the turn driving, 100 m walking, 200 m biking, speaker button on the bar; turn restrictions: OSM via-node no_*/only_* for car and bike (pack v2, docs/MAPS.md 6), via-way ones not yet; closer prompts 2026-11-10: car 1 km/300/100 m + "now" at 30 m, walk 100/50 m + "now" at 12 m, bike 200/50 m + "now" at 15 m ({turn}_now clips, `gen_voice.py --missing`), position predicted along the route between fixes (never past the next turn), map zooms in one level near each turn; sim-tested on a Wi-Fi-only walk; next: a real GPS module for driving] Directions, offline: driving, walking and biking. A road graph per mode from the same OSM extract, built on the Mac and paged from the card; driving with a contraction hierarchy (long routes in ~100 ms), walking and biking with A*. Biking prefers cycleways, bike lanes and quiet streets, avoids highways (bicycle=no) and counts hills if elevation data is added; turn-by-turn with street names

16. [done, tested on the board 2026-11-10 (the user loves it); direction fixed (it rolled uphill: the chip reads the push against gravity); drawn offset inside a still image with a 120 px margin, so rolling repaints only where it was and is (rolling no longer costs extra) and the shader's highlight and edge coverage done in integers (no per-pixel floats or divides): 59-60 fps still and rolling, the panel's own rate (was 36 rolling, 54-57 still); held still in the face editor (no hops, shakes, knocks; dancing stays; the outline box stays put): face editor (Settings > Appearance) > Tilting = Stay still / Stay centred / Roll around (Roll the default)] Roll: the avatar rolls round the screen like a ball in a shallow bowl as the board tilts, knocks off the rim, turns as it rolls, is knocked about by a shake, and comes home as the resting tilt catches up; on the face at rest only
17. [done, tested on the board 2026-11-10: the BLE stack no longer starts at boot unless Phone setup is on (it held ~42 KB of internal RAM unused; now 45 KB free with Wi-Fi up, was 17 KB), so the VM credential refresh runs and the session connects (was HTTP 502 forever); a typed turn: ack 0.26 s, reply 7 s, done 10 s; voice notes wait longer on Muse's side] Voice replies: the Muse VM lookup and credential refresh run on one worker with its stack in RTC memory (made at the first job), not a fresh 7-8 KB internal stack each time (once Wi-Fi was up the largest block was ~5 KB, so they failed and notes waited minutes for a retry); waiting shows the stage and seconds ("Muse is thinking - 8s", "Muse is working" when the agent says busy, tap-to-stop after 12 s); the ring fills as a reply is read; "Muse is still working" between messages; a tap while reading stops there and keeps the reply on screen, a tap once the reply is coming in is ignored (it used to drop it); an ack without our message id no longer turns every reply away
18. [done, but unreliable for big files: the port now and then drops a piece; resent, yet a 40 MB pack still failed its CRC, so packs go on by card reader] Copying to the card over the USB cable: `>sd.put` 896 bytes an ack (~300 KB/s), awake throughout, gives up after 5 s of silence; `>sd.sum=PATH` gives size and CRC-32 to check a copy
19. [measured 2026-11-10, parked] Page swipes from pictures (MUSE_SCROLL_FAST): reliable now (the old "second swipe stalls" was a test swiping over the brightness slider), but 29-47 fps, as a whole frame takes 16-24 ms to send and LVGL 7-13 ms between frames; not worth its 870 KB of PSRAM, so off
20. [done, tested on the board 2026-11-10: Toronto to Waterloo by car, 113.8 km in ~20 s] Route arena sized to the PSRAM free in one piece (nodes first, then cache): with Maps open the fixed sizes fell back to 12,000 nodes and a 114 km drive failed; too-far walks and rides now say so

## Backlog

- [ ] Retro themes (built 2026-11-11, simulator-tested; check on the board): themes Field, Pocket, Blocks and Redline, each with its own home (Appearance > Home, or bench `look=4,0,0` / `look=5,0,0` / `look=6,0,0` / `look=7,0,0`). Redline: a street racer's dash at night, a rev counter round the rim (idles with fun, revs listening/thinking/speaking, red zone from 7000), Muse with neon speed trails (cyan/pink lines, longer with the revs; muse_pixel_set_streak) on a road whose dashes scroll with the speed, a city's edge either side, gear = overall needs (P asleep), FUEL = food (tap feeds), NOS = fun (tap plays and boosts to the red line). Sim perf (sim.perf, 2026-11-11): every home 58-59 fps under the board's wire/TE model, 63-160 KB sent a frame; Redline was 33 fps (404 KB a frame) until the dial's colour was only set on a change. Blocks: Muse drawn as 10 px cubes (lit top-left edge, shaded bottom-right, a grain per cube) standing on a procedural grass/dirt/stone ground with hillocks, a square sun and drifting clouds by day, square moon and stars from 19:00 to 07:00 (ground darkened), the time in unscii with a hard shadow, hearts (overall needs) and food, the bond as an XP bar, and a hotbar of the six care actions (tap to do, last one outlined). Field: a wrist computer's green tube, tabs STAT/CARE/DATA/MAP/RADIO across the top (CARE opens Care, DATA Weather, MAP Maps, RADIO Music), Muse in phosphor green with scanlines, a bar with HP (the pet's needs as 10 segments), the time and the battery. Pocket: the face is a 90s pocket pet's LCD, paper 0xb7c29a, Muse drawn as an outline sprite in 12 px ink dots with a faint shadow, care icons round the top and bottom (faint until wanted; tap to feed, lights, play, medicine, clean, water; heart and bell open Care; the bell blinks when it needs you). muse_retro.c, looks in muse_pixel_buddy.c (muse_pixel_set_look). Off while dozing (AOD stays black); no charging rim on Pocket, Blocks or Redline. Check fps and draw_us on the board with each.
- [ ] Dot home (built 2026-12-06, simulator-tested, board build compiles; check on the board): an original black-and-white dot-matrix home (Appearance > Home > Dot, or bench `look=8,0,0`; BUI_HOME_DOT, MUSE_LOOK_DOT). Muse is not a restyle here but a character of its own, drawn by muse_pixel_buddy.c (dot_step/dot_draw): a round outline of white dots with a sprout and two feet on a 10 px grid of faint unlit dots, inside a ring of 60 fine dots whose red one is the second hand. Faces are dots moved: 2-dot eyes that blink and glance, a dot mouth; ^^ and a smile (happy), a rising dot heart (love), chomping (eating), X eyes, wavy mouth and sweat (sick), a frown and a running tear (sad), wide eyes and O mouth (surprised, listening), closed eyes and a Z (asleep), a hop on a tap; thinking looks up with a dot walking over its head, speaking opens its mouth with the level. muse_retro.c draws the time over the ring and a mood word under it (OK, HAPPY, HUNGRY, THIRSTY, BORED, TIRED, SICK, ASLEEP, MESSY, CHARGING) in our own 5x7 dot face, the clock's unlit dots faintly there. Redraws only when a dot changes (bbox is a speck otherwise); no charging rim (it says CHARGING). Check fps and draw_us on the board.
- [x] Swipes at the panel's pace (2026-11-11 night, board-measured 56-61 fps, was 12-13 live / 35-48): measured per frame (bench `swipefps=N`, ESP_LOGD breakdown): the write was 15.2 ms, wire-bound only in part: (1) frames sent as 9 bands each as wide as the circle (the round panel's corners are never seen; ~83 % of the bytes); (2) each band's first piece filled before its window is set, so filling and the wire overlap across band edges (the window waits for an idle bus: the IDF spi_bus_lock hang); (3) 16-row pieces borrowed from internal RAM for the swipe (muse_lcd_bands_big_pieces; the bus max_transfer_sz raised to 24 rows; LVGL keeps 8-row pieces) -> 12.8 ms a frame; (4) the frame task shows the scroll 20 ms back, between LVGL's last two steps, so each frame moves by the time passed (no 2-or-3-step judder) and always has something new; (5) the dirty areas waiting when a swipe starts are dropped (inv_p = 0): Muse's last step was drawn and then waited ~85 ms behind the swipe's frames, stalling every swipe off the face. Tried and reverted: the send task under the UI task (writes 18-24 ms). Left: the face's picture at touch-down (~60 ms, Muse rendered afresh) delays a swipe off the face that much.
- [x] Motion off by default (2026-11-11): Tilting defaults to Stay still; with it off the pet's flip/shake/picked-up reactions are off too; the QMI8658 still wakes the screen (Settings > Sleep > Wake on motion). Face editor > Tilting turns it all back on.
- [x] Home swipes, Care over the face, charging glow (2026-11-11 night, board-checked): (1) the face tile could itself scroll (a child past its edge), so a swipe towards Care slid the face ~46 px and stuck: SCROLLABLE off on it. (2) MUSE_SCROLL_FAST on, with the frames sent from their own task (scroll_pump) back to back against the TE, the UI task only reporting the scroll: live LVGL swipes were 12-13 fps (62 ms a frame), pictures from the UI task 29 fps, now 35-48 fps (a full frame's write ~15.6 ms is barely under the 16.3 ms scan, so 60 needs tearing); the page is pictured as the finger lands (the face's ~60 ms render no longer stalls the swipe's start); hold_still skipped while sending pictures or with the face out of view (it re-rendered Muse, ~80 ms); the glow never sent direct mid-swipe; neighbours pictured 0.4 s after a swipe (was 1.5). Bench `swipefps=N`. (3) Care is no longer a page: swipe left on Muse and six buttons slide in round the rim (Feed/Water/Play right, Clean/Medicine/Lights left, each with its need as a ring; Medicine a red cross, its button red when sick), a pill at the top with a heart, the state or the reaction ("Yum!") and love as a bar; Muse live in the middle (taps still pet); swipe right or 30 s idle closes; the page swipes stay off while it's open and come back once the finger lifts; mic and charge glow step aside (muse_care.c, gesture on the face needs GESTURE_BUBBLE off). (4) Charging on the home: a soft green glow hugging the rim to the level (an A8 mask rendered once per level, tinted green: the live bui_glow drawn through LVGL covered Muse's edge and lagged, a stack of arcs cost every avatar frame), under Muse a bolt + level (HEADLINE) over "Charging · 2.1 W" / "Topping up" / "Charged" (CAPTION); hidden dozing, on retro looks and under Care.
- [ ] Redline app (built 2026-11-11; simulator- and board-tested with replayed NMEA, no GPS module fitted yet): a speedometer from the GPS alone in the Redline home's look, its own app in the drawer (gauge icon). Dial 0-200 km/h round the rim (red from 180), white tip, eased between fixes at 30 fps. Tabs: SPEED (max, avg moving, trip km; hold for a new trip), ELEV (smoothed GPS height, grade over the last >= 30 m, climb/descent with 2 m hysteresis, the board's pitch/roll from the QMI8658 against the level when opened, upright = wheel turn + face lean, flat = edge tilts; tap to level; horizon line), DRAG (Christmas-tree lights: armed after 1 s still under 0.5 m/s, launch from the first two moving fixes run back to zero; 0-60, 0-100, 1/8 and 1/4 mile with trap speed; ends at the 1/4, a 15 km/h lift, a stop or a 2.5 s GPS gap; bests in NVS "rlbest", hold to clear; runs to /sdcard/redline/runs.csv). Timing uses each RMC's own UTC stamp (fix.rmc_ms; a GGA arriving first used to shift a speed 0.2 s), core/buddy_perf (host test test_perf.c: 1, 5 and 10 Hz within 0.01 s of the truth). Open, it asks a u-blox for 10 Hz (5 under 38400 baud; UBX-CFG-VALSET to RAM: CFG-RATE-MEAS, GSV/GSA/GLL/VTG off) and puts 1 Hz back on close: unverified until the BE-220 is wired. Keeps the screen on while moving or armed.
- [x] Charging line on the retro homes (2026-11-11, board-checked): the green "23% · ~0.7 W" line sat on Redline's gear and speed; muse_charge_quiet() keeps it off on Field, Pocket, Blocks and Redline, and Redline's line under the gear reads CHG nn% in green while plugged in.
- [ ] Battery calibration (built 2026-11-11, simulator-tested; needs a real run on the board): Settings > Battery > Calibrate, or bench `bcal.start`. Full (charger done) -> unplug, run down on a steady bright screen to the cut-off (3.30 V smoothed for 30 s, then it powers off) -> plug in, charge to done. A watcher counts rises running down (25 mV), dips charging (15 mV) and jumps (150 mV). Result in NVS "bcal": capacity (CC time x 200 mA + the CV taper modelled 200 -> 25 mA), on-battery and charging tables (voltage at every 5 %), CV share and time constant; buddy_power_set_curve uses them, the percentage only moves one way (up charging, down on battery). Run state in NVS "bcalw" (survives the power-off), log /sdcard/battery/calibration.csv. Charger now full at 25 mA (was 125 mA, ~90 %), pre-charge 50 mA. Cut-off powers off on battery at 3.30 V always. Earlier partial charge log: .work/battery/charge-from-empty-2026-11-11.csv. Battery: 400 mAh (user).
- [ ] Spotify remote (built 2026-11-10, its own app; waiting on the user's Client ID to link): muse_spotify.c polls /v1/me/player every 2 s while open, album art ~300 px via the ROM TJpgDec, play/pause/next/previous/volume (Premium), refresh token rotated and saved by the UI task; linked once with scripts/spotify_auth.py (PKCE, loopback redirect, token sent over USB, never written to disk); the drawer scrolls for an 11th app
- [ ] Real compass heading while standing still (needs a magnetometer, see below)
- [ ] Editorial New and Neue Montreal, once their font files are here (`scripts/gen_fonts.py`)
- [x] Pet (2026-11-10, sim-tested; to try on the board): needs food/fun/energy/love that change with time (also while off, by the clock), saved in NVS; tap pets, double tap or Quick Actions Feed feeds, Play plays; sleeps 22:00-07:00 and naps when worn out (z's), woken by a touch; bubbles when a need runs low; handling: 6 quick shakes = sick, upside down/face down = scared then dizzy, picked up after a long rest = startled then glad, left alone = bored; expressions happy/love/surprised/scared/sad/sick/sleepy/eating/yawn/bored with hearts, z's, sweat, tears, blush (core/buddy_avatar); bench pet=, pet.skip=, pet.feed/play/tap
- [x] Care page (2026-11-11, right of the face; Feed/Play moved out of Quick Actions): as a Tamagotchi's: needs food, water, fun, energy, cleanliness, love as rings; Feed, Water, Play, Clean, Medicine, Lights; messes come 1.5-3 h after a meal (drawn beside it), it falls sick when left messy, starving or parched and needs medicine; lights off puts it to sleep; each action slides back to the face to show it (bench ui=care, pet.poop=, pet.sick=)
- [ ] Glow at a steady 60 fps: rebuilt 2026-11-10 (whole rim every frame in one batched send, 1024 steps round, thin looks Comet/Sweep/Pulse/Wave capped at 12-24 px); sim-checked, fps on the board to measure
- [ ] AirPlay 2 receiver, after [airplay-esp32](https://github.com/rbouteiller/airplay-esp32) (see Feature notes)
- [ ] Weather: now and next hours on a face or app (see Feature notes)

## Feature notes

**Compass.** The board's QMI8658 is accelerometer and gyro only, with no
magnetometer, so it can't find north by itself. Options: GPS course (only while
moving), a compass on the GPS module if it has one (some Beitian models do, not
confirmed for this one), or a small I2C magnetometer on the shared bus.

**Spotify.** A remote and now-playing screen: album art, track, play/pause, skip
and volume over the Web API, controlling a phone, speaker or computer. It needs a
Spotify developer app and OAuth, and controls need Premium. The board can't play
Spotify audio itself, because that needs Spotify's licensed streaming stack.

**Battery.** MX1.25 2-pin, single-cell 3.7 V lithium. Check polarity before plugging in.

**Speaker.** MX1.25 2-pin, driven by the board's own amp.

**GPS power.** The nearest datasheet found (BE-220i) wants 3.6 to 5.5 V, so the
header's 3V3 pin may be too low, and VBUS may be off on battery. Confirm the
module's real rating and decide how to power it before wiring.

## Pins

| Use | GPIO | Header pin |
|---|---|---|
| GPS TX to board | 17 | 6 |
| GPS RX from board | 18 | 7 |
| Button | 16 | 8 |
| More buttons (move the console off UART0 first) | 43, 44 | 5, 4 |

GPIO 1, 2 and 3 belong to the microSD slot.

**Glow speed.** The panel refreshes every 17 ms; the avatar alone takes about
13 ms of drawing. Through LVGL the lit glow ran at 24 to 30 fps: LVGL draws into
PSRAM bands and copies them out, and the rim is most of a frame's pixels. The
glow now goes straight to the panel (`bui_glow_set_direct` over
`muse_lcd_bands_frame`) whenever nothing else is on the rim: 40 fps listening,
50 thinking and speaking, 60 idle. Rectangles with Muse or a caption on them
still go through LVGL. Left to try: a cheaper listening pose for the avatar
(its 15 ms is what keeps listening at 40).

**AirPlay.** [rbouteiller/airplay-esp32](https://github.com/rbouteiller/airplay-esp32)
makes an ESP32-S3 an AirPlay 2 speaker (ALAC/AAC, PlatformIO, ESP-IDF 5.5+). Its
licence is non-commercial: fine for a personal gadget, not for one that's sold.
To fold it in: build it as a component on IDF 6, route its PCM into
`muse_media`'s audio lease (the same path Music uses, at the board's 16 kHz or
with the codec reopened at 44.1 kHz), show the track and art on a now-playing
screen, and let the avatar dance to it. Memory is the question: AirPlay 2 wants
large buffers and its own TLS/crypto alongside Muse's, so PSRAM headroom and
internal RAM (chat needs its 8 KB stack) have to be measured first.

**Weather.** Current conditions and the next few hours, from a free API that needs
no key (Open-Meteo), using the GPS fix or a city set in Settings. Fetched over
Wi-Fi every 30 minutes and cached to the card so it shows offline. An app in the
drawer, plus an optional line on the Minimal home.


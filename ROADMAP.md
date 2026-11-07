# Roadmap

Status of the Tamagotchi gadget and the reusable core. Hardware: Waveshare
ESP32-S3-Touch-AMOLED-1.75, 16 MB flash, 8 MB PSRAM, round 466x466 AMOLED.

## Done, tested on the device

- Muse firmware on the board, paired, chat working
- Fix for upstream's chat failure on this board (internal RAM)
- microSD: mount, read and write self-test
- Theme library, app drawer and Appearance page render correctly (checked by screenshot)
- Core split: the gadget builds and runs from `core/`, with the exact base in `base/`

## Built, not yet tried by hand

- [ ] Swipe up from the face to open the drawer, and tapping its icons
- [ ] Changing theme, accent and font live on the Appearance page
- [ ] Files app with files on the card
- [ ] Pulling and reinserting the microSD card
- [ ] Battery and charging readings (needs the battery connected)

## In progress

- [ ] Bot avatars: blocked. Shape tables are generated locally but the renderer isn't written, so nothing is committed yet. Goal is 60 fps on the device.
- [ ] Fonts: generator for the Appearance page. SF Pro is installed here; Editorial New and Neue Montreal need their font files.

## Next, in order

1. [ ] Voice recorder: record to microSD, list and play back
2. [ ] Note taker: voice notes saved to the Muse VM and microSD
3. [ ] GPS: wire the BE-220 and confirm a fix (driver is written and host-tested)
4. [ ] GPIO buttons
5. [ ] Backtrack: log a route, then an arrow and distance back along it
6. [ ] Compass
7. [ ] Offline maps: tiles generated on the Mac, copied to microSD
8. [ ] Spotify app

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

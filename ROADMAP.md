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

## Needs real hardware to confirm

- [ ] BE-220 on GPIO17/18: a real fix (the driver finds its baud rate itself; its specs aren't published)
- [ ] GPIO buttons on GPIO16, 43, 44: only their actions are tested, through `>btn=`
- [ ] Speaker: playback runs but no speaker has been attached
- [ ] Battery readings and sleeping on battery
- [ ] Pulling and reinserting the microSD card
- [ ] Send to Muse from a note

## Backlog

- [ ] Spotify remote: album art, track, play/pause, skip over the Web API
- [ ] Real compass heading while standing still (needs a magnetometer, see below)
- [ ] Editorial New and Neue Montreal, once their font files are here (`scripts/gen_fonts.py`)
- [ ] Pet behaviours for the gadget (original, to be designed)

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

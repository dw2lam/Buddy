# Build your Buddy

![Every part, labelled](images/exploded_labeled.jpg)

The case is clear PETG around the Waveshare ESP32-S3-Touch-AMOLED-1.75 board.
It's 66.9 × 78.2 × 32 mm, has a loop at the top for a carabiner, and a steel
ring on the back for MagSafe mounts. There's no soldering: every wire plugs in.

These files are the final design (Nov 17, 2026).

## Files

| Folder | What's in it |
| --- | --- |
| [`step/`](step) | STEP for every printed part, plus the MagSafe ring and the optional desk bed |
| [`print/`](print) | Bambu Studio files, sliced for the X2D in PETG on a Textured PEI plate |
| [`steps/`](steps) | The pictures for each assembly step below |
| [`images/`](images) | Renders |

## What you need

**Bought parts**

- Waveshare ESP32-S3-Touch-AMOLED-1.75 (the bare board)
- LiPo cell with an MX1.25 plug
- Speaker, 30.5 × 20.25 × 6.7 mm
- Beitian BE-220 GPS and its lead
- 3 tactile switches, 6 × 6 × 8 mm
- 6 male-to-female jumpers, 10 cm (buy 10)
- 6 × M2 × 10 socket-head bolts (frame)
- 2 × M2 × 12 socket-head screws (cover)
- Steel MagSafe plate, about 1 mm thick
- Alcantara vinyl, about 0.5 mm (speaker pads)

**On the bench:** 1.5 mm hex key, scissors or wire strippers, electrical tape,
foam tape, a soft cloth and a USB-C cable.

## Print

| File | What | Time |
| --- | --- | --- |
| `print/buddy.gcode.3mf` | Front shell, back shell, frame and button cradle. PETG Translucent | 2 h 46 min, 41 g |
| `print/buddy_plungers.gcode.3mf` | The two side plungers (PWR and BOOT). PETG Basic | 14 min |
| `print/buddy_buttons.gcode.3mf` | The three button caps and a spare set with a looser hole. **Print only the caps**: the PWR plungers on this plate are an older version | 11 min |

Each `.gcode.3mf` is ready to print. To change a setting, open the matching
`_project.3mf` in Bambu Studio.

- The front shell prints **face up** with tree supports inside, from the build
  plate only. Keep the support threshold at 10°.
- Support blockers keep supports out of every screw hole. If a hole has a thin
  skin, push the screw through with the hex key.
- The back shell gets supports only in its MagSafe recess.
- The PWR plunger prints standing on its tip on a small raft. BOOT prints lying
  down.

**Check the parts before you build**

- [ ] The glass pushes into the window by hand and stays.
- [ ] Your USB-C cable fits the opening on the left side.
- [ ] An M2 bolt passes through each frame hole.
- [ ] The caps push onto the switch stems, and the side plungers slide freely.
- [ ] Your carabiner fits the loop.

## Assembly

Only the board goes in from the front. Everything else stacks in from the back.

### 1. Flash and test the board

- Flash the firmware (see the [release](https://github.com/dw2lam/Buddy/releases))
  and check the screen lights up over USB.
- Take the microSD card **out**. It goes in last, from the side.

The firmware already expects this wiring: buttons on IO17, IO18 and IO16
(pressed = high), and the GPS on RXD and TXD.

### 2. Make the 3V3 splice

![The splice](steps/splice.png)

- Cut 1 jumper in half. Cut 2 more near the **male** end.
- Strip about 10 mm, twist the 4 ends together and tape them.
- Tug each end: nothing should slip.

The splice feeds 3V3 to all three buttons, which frees a header socket for the GPS.

### 3. Plungers into the front shell

![Plungers](steps/step_03.png)

- Face up. Drop them in through the window, head first.
- **Long** one (BOOT) into the **lower** hole, **short** one (PWR) into the **upper** hole.
- Turn each one until the small **pin** on its collar drops into the hole beside
  the bore, then push it home.

The pin keeps the curved head lined up with the body. Once the board is in, the
plungers can't fall out.

### 4. Board in through the window

![Board](steps/step_04.png)

- Glass up, USB-C to the **left**. The header faces the buttons.
- Press around the **edge** until it seats on the ring about 0.8 mm below the face.

The USB-C and two display tabs drop through notches, so it only fits one way.
If it won't go in by hand, stop. Don't force the glass.

### 5. Caps in from the back

![Caps](steps/step_05.png)

- Screen down on a soft cloth. Drop the 3 caps in.
- From the back, the dents read **3 · 2 · 1**, left to right.

If a cap is loose on its switch, use the spare set.

### 6. Wire the switches, then the cradle

![Switch legs](steps/switch_legs.png)
![Cradle](steps/step_06.png)

- Press the 3 switches into the cradle.
- On each switch, put a signal wire on one corner leg and a splice tail on the
  **opposite** corner. Leave the other two legs empty.
- Note which wire colour goes to which button.
- Lower the cradle onto its posts, wires toward the header.

### 7. Frame on

![Frame](steps/step_07.png)

Lower it over the posts. Keep the wires out from under it.

### 8. Six bolts

![Bolts](steps/step_08.png)

- 6 × M2 × 10 with the 1.5 mm hex key.
- Start all six by hand, two turns each, before tightening any. Do the three
  board bolts first.
- **Snug only.** The plastic posts strip.

### 9. GPS into the cover

![GPS](steps/step_09.png)

- Plug the lead into the GPS first.
- Flat patch faces the **loop** end, plug side away from USB-C.
- Stick it down with foam tape, never over the patch.

### 10. Wires into the header

![Header](steps/step_10.png)

Go by the labels printed on the board, not by counting.

| Pin | Wire |
| --- | --- |
| IO17 | Button A (1 dent) |
| IO18 | Button B (2 dents) |
| IO16 | Button C (3 dents) |
| 3V3 | The splice |
| RXD | GPS white (its TX) |
| TXD | GPS green (its RX) |
| GND | GPS black |
| **VBUS** | **GPS red only (5 V)** |

Before the red wire goes in, check that the label by the GPS plug says red is
**VCC**. If there's no position after a few minutes by a window, swap white and
green: that can't hurt anything.

### 11. Test before closing

- USB power only. Press A, B, C, BOOT, then PWR.
- By a window, the GPS shows a position within a few minutes.
- Fix any wrong wire now.

### 12. Battery and speaker

![Battery](steps/step_12a.png)
![Speaker](steps/step_12b.png)

- Battery flat in the frame's tray, lead at the top corner on the USB-C side.
- Cut two pieces of vinyl, 30.5 × 20.25 mm. Put the one with a window on the
  cover's speaker seat.
- Speaker sound side down, wire away from USB-C. Plain vinyl on top. Press until
  all 4 clips click.

Both leads are short (about 12 mm to BAT, 17 mm to SPK), so check they reach
before sticking anything down.

### 13. Plug in and close

![Cover](steps/step_13.png)
![Screws](steps/step_13b.png)

- Speaker into **SPK**. Battery into **BAT**, red wire to **+**.
- Tuck spare wire behind the frame, clear of the GPS.
- Top first: hold the cover about **1 mm toward the buttons**, slip its top edge
  in under the loop, then let it slide back so the two tabs hook.
- Swing the bottom shut.
- Two **M2 × 12** screws into the holes at the bottom of the back. Snug only.

To open it: screws out, swing the bottom out, slide the cover 1 mm toward the
buttons and lift it off the tabs.

### 14. Steel ring

![Ring](steps/step_14.png)

Stick it in the round recess on the back. It sits flush. Try it on a MagSafe mount.

### 15. microSD card, from the side

![microSD](steps/step_15.png)

- Label toward the screen, gold contacts toward the back.
- Slide it straight into the slot on the right side until it seats.
- To take it out, pull it with tweezers.

## Final checks

- [ ] All five buttons work with the cover on.
- [ ] Talking to Buddy works with the case closed (the mics hear through the USB-C opening).
- [ ] Wi-Fi still works with the steel ring on.
- [ ] The GPS gets a fix by a window with the cover on.
- [ ] A USB-C cable plugs all the way in.
- [ ] Nothing rattles.
- [ ] It holds on a MagSafe mount.

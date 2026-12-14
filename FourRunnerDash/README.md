# Hakari Gauge: setup guide

ESP32 "Cheap Yellow Display" (DIYmalls ESP32-2432S028R) + Veepeak VP11 for older Toyota trucks. Built and tested on a 1999 Toyota 4Runner automatic; other trucks are set up with a **vehicle profile** (see [Pick your truck](#pick-your-truck-vehicle-profiles)).

## What it shows

| Page  | Shows |
|-------|-------|
| MAIN  | Two big cards: trans temp and coolant temp (each with this trip's max and a gauge bar). Strip below: RPM, speed (km/h or mph), battery volts, intake air temp. On trucks with no trans temp the big cards are coolant and battery volts, and the strip shows engine load instead. GX470 / 4th-gen V8: the strip's last cell is the torque converter temp (T/C). With `HERO_LAYOUT HERO_SPEED_TRANS` in local_config.h the big cards are speed (with the tire correction) and trans temp, and coolant moves to the strip (it still alarms there) |
| FUEL  | If the truck reports airflow (MAF): two big cards with fuel economy now and this trip's average (L/100 km or mpg); strip below: long- and short-term fuel trims, both banks. Without MAF: long-term trims bank 1 and 2 in the big cards (bar grows left/right from the centre mark, full at 25 %), strip: short-term trims B1/B2, throttle %, engine load % |
| CODES | Read stored and pending check-engine codes plus the freeze frame, clear codes (two-tap confirm) |
| MAINT | Oil change reminder, trans fluid heat minutes, thermostat check, fuel trim watch |
| TRIP  | This trip next to the last one: drive time, distance, hottest engine and trans temps, warnings that went off, check-engine codes |
| INFO  | Battery check, screen brightness mode, speed correction, which readings your truck supports |

Numbers and labels use a smooth (anti-aliased) font, Barlow Condensed SemiBold (open font licence, built into the firmware as `font_smooth.h`). The bottom tabs take taps from a little above their words as well, so they're easy to hit while driving; page buttons (READ/CLEAR, the MAINT and INFO buttons) also take taps 10 px above their top edge.

Alarms (the whole card turns amber/red, on-board LED, optional buzzer; volts in the strip turn amber):
- Trans temp: warning at 105 °C (220 °F), critical at 120 °C (250 °F)
- Coolant: warning at 105 °C, critical at 110 °C
- Battery below 12.0 V with the engine running (charging problem)

The buzzer chirps once when a reading reaches warning, then stays quiet for 5 minutes (`CHIRP_COOLDOWN_MIN`) even if the reading dips and comes back, so a trans temp hovering at the limit on rolling hills doesn't chirp every few seconds. The card and LED still show the level the whole time, and critical always beeps.

°C/°F and km/h/mph are switched on the screen (INFO > **UNITS**) and remembered. All thresholds are in the **USER SETTINGS** block at the top of `FourRunnerDash.ino`; alarms always work in °C inside. To change a setting for one dash without editing the sketch, put it in `local_config.h` (see below).

---

## 1. Install the software (one time, about 15 min)

1. Install **Arduino IDE 2** from arduino.cc/en/software.
2. Add ESP32 support:
   - **File > Preferences > Additional boards manager URLs**, paste:
     `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
   - **Tools > Board > Boards Manager**, search **esp32**, install **"esp32 by Espressif Systems" version 3.3.13** (pick it in the version dropdown). Don't use 4.x: it drops the Bluetooth library this project needs.
3. Install the libraries using **Tools > Manage Libraries**. Search each one and install it:
   - **GFX Library for Arduino** (by Moon On Our Nation)
   - **XPT2046_Touchscreen** (by Paul Stoffregen)

   ELMduino (by PowerBroker2) comes with the sketch in `src/ELMduino`: version 3.4.1 with two crash fixes, under its MIT licence. You don't need to install it. If you already have it installed, that's fine: the sketch always uses its own copy.
4. **USB driver (Windows/Mac only, if the board doesn't show up):** the CYD uses a CH340 USB chip. Search "CH340 driver" and install it from the WCH (manufacturer) site.

## Pick your truck (vehicle profiles)

The sketch is set up for a '99–'02 4Runner automatic out of the box. For any other truck, create a file called `local_config.h` in the `FourRunnerDash` folder and pick a profile in it, for example:

```cpp
#include "profiles/gx470.h"
```

The profiles (`4runner_3rdgen_auto`, `4runner_3rdgen_no_trans`, `tacoma_1stgen_auto`, `tacoma_1stgen_no_trans`, `gx470`, `4runner_4thgen_v8`, `landcruiser_80`), what each one changes and ready-made `local_config.h` templates (units on first power-on, adapter address, oil interval) are in [`profiles/README.md`](profiles/README.md). `local_config.h` is never shared on GitHub, so each dash can have its own.

**Wired link (in development).** `#define OBD_LINK OBD_LINK_WIRED` in `local_config.h` builds the dash without Bluetooth: it talks to the truck itself through a K-line chip and a CAN chip on a small carrier board (pins in the USER SETTINGS block, `WIRED_*`), and picks the protocol on its own. The code is in `src/wired/` and is tested only against the simulated trucks in `tools/stress` so far, not on a truck. Bluetooth (`OBD_LINK_BT`, the VP11) stays the default.

Only the '99 4Runner automatic has been tested on a real truck. The GX470 and 4th-gen 4Runner trans temps use a different, Toyota-specific request that owners have published but that hasn't been checked on one of those trucks for this project yet.

## 2. Upload to the board

1. Plug the board in by its **micro-USB** port with a data cable. On the two-USB version of this board, the USB-C port doesn't work with USB-C-to-USB-C cables or chargers.
2. Keep the folder named `FourRunnerDash`. Arduino requires the folder and `.ino` file to have the same name.
3. Open `FourRunnerDash.ino`.
4. Under **Tools**, set:
   - **Board:** ESP32 Dev Module
   - **Partition Scheme:** **No FS 4MB (2MB APP x2)**. This is required: Bluetooth makes the program too big for the default, and the two app slots leave room for firmware updates. (Older guides said Huge APP; that still works but has no update slot.)
   - **Upload Speed:** **460800**. The default 921600 fails on this board.
   - **Port:** the board's USB port (shows as `usbserial`)
5. If it isn't a '99–'02 4Runner automatic, set up `local_config.h` first (see **Pick your truck** above).
6. Click **Upload** (→). If it stalls at "Connecting...", hold the **BOOT** button on the board until upload starts.
7. The screen should show "4RUNNER DASH / Connecting...". With the serial monitor open (115200 baud), it prints `Vehicle profile: ...` at power-on.

## 3. First test in the truck

1. Plug the VP11 into the OBD port, under the dash on the driver's side.
2. Turn the key to **ON** (or start the engine).
3. Power the display from the 12 V USB charger.
4. It should find "VEEPEAK", say "Starting OBD link", then show the MAIN page. The first readings can take 5–10 seconds because the '99's K-line connection is slow to start.
5. Header status:
   - **ECU OK** (green): working
   - **WAITING FOR ECU**: key probably off
   - **BT CONNECTING**: can't find the adapter (see troubleshooting)

### Check the trans temp is real
Toyota's trans temp code (mode 01 PID B4) is unofficial. It's the same one ScanGauge XGauge owners use, and it's reported working on '99+ automatics. Compare it against coolant temp:
- On a cold start, trans temp should lag behind coolant.
- In stop-and-go traffic or towing, it should climb independently of coolant.

If it always matches coolant, or shows **N/A**, your ECU isn't reporting it. A manual transmission will always show N/A (use a `no_trans` profile, which puts coolant and volts in the big cards instead).

**GX470 and 4th-gen 4Runner V8 (2005+, CAN):** these use Toyota's mode 21 PID D9 request to the engine computer, as published by owners using Torque Pro and ScanGauge. It's a read-only request, like the others, and it has two sensors: the pan (TRANS card) and the torque converter (**T/C** in the strip). It's **unverified** on these trucks for this project. Check both against Techstream or a ScanGauge if you can. The serial monitor prints every `21D9 reply` so the bytes can be compared. 2003–04 trucks use an older protocol: the dash spots that and asks for mode 01 PID B4 instead. The dash only sends the D9 request when the adapter reports an 11-bit CAN bus, and it sets the adapter back to the normal "all ECUs" address straight after.

**Trans byte self-check (D9 trucks):** the sources disagree on which bytes of the D9 reply hold the pan temperature, so the dash decodes both candidates. On a cold start (parked for hours: coolant at most 40 °C and within 6 °C of intake air, engine running under 2 minutes) it keeps the one that reads within 8 °C of the coolant and saves it. Until that first cold start the card says **TRANS?** and still alarms. If neither candidate matches on two cold starts in a row, the card shows **N/A** with a **TRANS CHECK** badge instead of a number that could be wrong. A later cold start that matches clears it. **SCAN TRUCK** on an already-scanned dash starts the check over (for moving it to another truck). `TOYOTA_EXT_AUTO_CHECK 0` in `local_config.h` turns the check off.

---

## Troubleshooting

| Problem | Fix |
|---|---|
| Upload fails: "sketch too big" | Set Partition Scheme to **No FS 4MB (2MB APP x2)** |
| White or blank screen | Check the board is an ESP32-2432S028R (ILI9341). Re-upload. |
| Colours look like a photo negative | Set `DISPLAY_INVERT` to `true` |
| Screen upside down | Set `DISPLAY_ROTATION` to `3` |
| Taps land in the wrong place | Adjust `TOUCH_X_MIN/MAX`, `TOUCH_Y_MIN/MAX`. Open **Tools > Serial Monitor** at 115200 to debug. |
| Stuck on "BT CONNECTING" | Pair the VP11 with an Android phone to see its exact Bluetooth name and put it in `OBD_BT_NAME`. Or set `USE_OBD_MAC` to `true` and enter its MAC address. |
| Stuck on "ADAPTER INIT" | Unplug the VP11 for 10 s and replug it. Make sure the key is ON. |
| Some fuel trim tiles say N/A | Normal if your ECU doesn't report that bank; ignore it. |
| Choppy RPM | Expected. The K-line only manages a few readings per second, shared across all tiles. |

## Trans temp trend

When trans temp is climbing or falling at least 0.5 °C a minute, a small ▲ or ▼ appears after the TRANS label. It needs about 30 seconds of readings first.

If it's climbing fast enough to reach the next alarm level (105 °C, then 120 °C) within 10 minutes, the TRANS card's top line changes to something like **105° IN ~6 MIN** in amber (the MAX is hidden while it shows). Within 5 minutes, the header shows it too. That's your cue to back off on a long climb or while towing, before the alarm goes off.

## Trip max trans temp

The TRANS card's top right shows the hottest the transmission got this trip, e.g. `MAX 98` (the COOLANT card does the same for coolant). A trip starts when the dash powers on, so it resets each time you turn the key off and on. The MAX text turns amber if the trip ever reached the warning level and red if it reached critical, so you can still see that it ran hot after it cools down. A single odd reading can't set the max: two readings in a row have to agree.

## Oil change reminder (MAINT page)

A '99 4Runner can't send its odometer reading, so the dash counts the distance itself from the speed readings. Everything on this page follows INFO > **UNITS**: with mph selected, you type and see miles.

**First-time setup (key ON, dash connected):**
1. MAINT > **SET ODOMETER**, type the reading from your instrument cluster (up to 6 digits, in km or miles to match the units), tap **OK**.
2. **SET LAST OIL**, type the odometer reading from your last oil change sticker, tap **OK**.

**At each oil change:** MAINT > **OIL CHANGED** > **CONFIRM?** within 5 s.

The header shows **OIL 300 KM** (or **OIL 186 MI**) in amber when you're within 500 km, and **OIL DUE** in red once you're past it. The interval (5,000 km unless the profile or `local_config.h` says otherwise) and warning distance are `OIL_INTERVAL_KM` and `OIL_WARN_KM`. They're always set in km: 8047 km is 5,000 miles.

It only counts km (and heat minutes) while the dash is on and connected, so it will slowly fall behind the real odometer. Every month or so, re-enter the real reading with **SET ODOMETER**. Your last oil change stays as it was.

## Thermostat check

A thermostat stuck open keeps the engine from warming up properly, which hurts heat output and fuel economy. It's a common 5VZ fault and easiest to notice in winter.

Every trip, the dash watches whether coolant reaches **80 °C** within **15 minutes of driving** above 20 km/h (idling doesn't count). The MAINT page shows:
- **drive to check**, then **warming 7/15 min**: still watching.
- **OK (88 C)**: it warmed up. The number is the highest coolant temp this trip.
- **CHECK (72 C)**: it didn't warm up in time. The header also shows **THERMOSTAT?** for the rest of the trip.

One CHECK on a -30 °C day could be a fluke. Several in a row means it's worth having the thermostat looked at. The 80 °C figure (`THERMO_OK_C`) comes from the vehicle profile: the 5VZ-FE and 2UZ-FE thermostats open at 80–84 °C per their repair manuals, and the Land Cruiser 80's 1FZ-FE at about 82 °C. Check it against your repair manual.

**Learned threshold (GX470 and 4th-gen V8 and V6 profiles):** the 2UZ-FE and 1GR-FE thermostats open at 80–84 °C (their repair manuals' cooling service data). The check starts at 80 °C. After 8 trips that pass, the dash takes the median of those trips' warm coolant level, subtracts 6 °C, and uses that as the threshold, never below 80 °C and never above 84 °C. A truck that normally runs 92 °C but only reaches 81 °C (a thermostat sticking open) then gets CHECK, which the plain 80 °C check would miss. The learned value is saved and then frozen, so a thermostat that fails slowly can't pull it down. **SCAN TRUCK** on an already-scanned dash starts it over. Another profile can turn it on by setting `THERMO_OK_MAX_C` to the top of its manual's opening range.

## Trans fluid heat minutes

Heat is what wears out transmission fluid. The dash counts the minutes the fluid spends at or above **100 °C** (`TRANS_HOT_C`) and keeps that total across trips. Towing and stop-and-go summer traffic add up fastest.

- The MAINT page shows it as **145 / 600 min**.
- Past the limit, the header shows **TRANS FLUID** and the number turns amber.
- After a fluid change, tap **ATF CHANGED** then **CONFIRM?** to reset it. (ATF = automatic transmission fluid.)

The total is saved about once a minute while you drive and each time you stop, so a power cut loses at most about a minute.

**The 600-minute limit is a placeholder, not a Toyota number.** Toyota doesn't publish one. Set `TRANS_HEAT_LIMIT_MIN` to what you and your mechanic think is right.

## Fuel trim watch

Fuel trim is how much the engine computer is correcting the fuel mix. Long-term trim is its learned correction:
- **Positive** (e.g. +12%) means it's adding fuel because the engine is running **lean**. Common causes are a vacuum leak, a dirty air-flow sensor or weak fuel pressure.
- **Negative** means it's removing fuel because the engine is running **rich**. Think leaking injectors or a bad O2 sensor.
- **Both banks off the same way** points to something shared, like the air-flow sensor, fuel pressure or the intake. **Only one bank off** points to that side of the engine.

Once the engine is warm (coolant at least 70 °C), the dash flags a bank if its long-term trim stays beyond **±10%** for 3 readings in a row. The FUEL page tile turns amber, the MAINT page shows something like **CHECK B1+12%**, and the header shows **FUEL TRIM** for the rest of the trip. Fuel trim never beeps. This usually catches a problem before the check-engine light does. ±10% (`FT_WARN_PCT`) is a common mechanic's rule of thumb, not a Toyota spec.

## Fuel economy

If the truck reports its mass air flow sensor (MAF, standard reading 10), the FUEL page shows fuel economy in its two big cards:
- **L/100 KM** (or **MPG**): right now. Shows `--` below 5 km/h.
- **TRIP AVG**: since the dash powered on, with the distance it's based on at the top right. It appears after 0.5 km.

It's worked out from the air the engine takes in: fuel used = airflow ÷ 14.7 (the air-to-fuel ratio petrol engines run at when cruising) ÷ 739.3 g per litre (6.17 lb per US gallon). That makes it an **estimate**. It reads a little low under heavy load and on cold starts, when the engine runs richer than 14.7, and E10 petrol burns slightly more than it assumes. Over a tank, compare it with a fill-up and judge for yourself. Bigger tires: set `SPEED_CORRECTION` first, or the distance (and so the economy) is off too. mpg is US gallons.

MAF is read every 2 seconds on the other pages too, so the trip average keeps counting wherever the screen is. On a truck without MAF the FUEL page shows the fuel trims as before. `FUEL_ECONOMY false` turns it off completely.

## Pending codes

A **pending code** is a fault the engine computer has seen once but hasn't confirmed yet, so the check-engine light isn't on. If it happens again, it usually becomes a stored code and the light comes on.

- The dash checks for pending and stored codes 20 seconds after connecting, then every 10 minutes. If it finds a pending code, the header shows **PENDING CODE**. What it finds also goes on the TRIP page.
- **CODES > READ** shows **STORED** codes (amber) and **PENDING** codes (blue) separately.
- **CLEAR** wipes both.

## Trip summary (TRIP page)

A quick look at how the last drive went, for whoever checks the truck later (an owner keeping an eye on a new driver, or after lending it out). It's on the screen for anyone to see, not hidden.

| Row | THIS TRIP / LAST TRIP |
|---|---|
| DRIVE TIME, DISTANCE | Time above 20 km/h, and distance (idling doesn't count toward the time) |
| ENGINE MAX, TRANS MAX | Hottest coolant and trans temps, with the same two-readings-in-a-row guard as the trip max |
| WARNINGS | How many warnings went off: **none** (green), a count in amber, or red if anything reached its critical limit. The line underneath names them: TRANS HOT, ENGINE HOT, CRIT when it reached the red limit, LOW VOLTS, FUEL TRIM |
| CODES | Stored and pending codes from the background check (each code once), e.g. **P0420+1**. **--** until the first check has run |

- A trip ends when the key goes off after driving (the dash notices within a couple of minutes, even if it stays powered), or when the dash loses power. Either way it becomes **LAST TRIP**.
- The trip is saved to the board's flash at stops (at most every 2 minutes, so stop-and-go traffic doesn't wear the flash) and the moment a new kind of warning starts, so a sudden power cut loses at most the last couple of minutes of driving.
- Sitting with the key on but not driving doesn't make a trip: it needs a minute of driving, 500 m, a warning or a code.

## Freeze frame

When the engine computer stores a check-engine code, it also saves a snapshot of what the engine was doing at that moment. After **CODES > READ**, if there's a stored code, the bottom of the page shows it, for example:

`Freeze frame for P0171 (when it set):`
`1726 rpm  88 C  96 km/h  load 45%  LTFT +18%` (in °F and mph if that's what INFO > UNITS is set to)

That tells you whether it happened cold or warm, at idle or on the highway, which is often the clue that points to the cause. Clearing codes clears the freeze frame too.

## INFO page

**Battery at key-on.** Turn the key to ON and wait about 25 seconds before starting (the startup animation adds a few seconds), so the dash can connect and read the battery at rest. It shows **OK** (12.4 V and up), **LOW** (12.2–12.4 V) or **WEAK** (below 12.2 V, also shown in the header). These are the usual resting voltages for a lead-acid battery. Right after a drive it reads high, so the first start of the day is the honest one. **Charging** shows the voltage after the engine has run 30 seconds. If the dash's voltage doesn't match a multimeter at the battery, set `BATT_V_OFFSET` to the difference.

**Screen.** **SCREEN MODE** cycles **AUTO** (follows the light sensor), **DAY** (always bright) and **NIGHT** (always dim). Your choice is remembered. In AUTO, the board's light sensor isn't very precise, so the page shows its live reading (**LIGHT**, 0 = bright). Note the number in daylight and at dusk, then set `LDR_NIGHT_ABOVE` and `LDR_DAY_BELOW` between them. A red alarm always forces full brightness, and the board's green light turns off at night.

**Units.** **UNITS** cycles °C + km/h → °F + mph → °F + km/h → °C + mph, and the choice is remembered. Temperatures, speed, distances (odometer, oil, keypad), fuel economy and the freeze frame follow it. Alarms don't change: they always work in °C inside. A new dash starts with `USE_FAHRENHEIT` / `USE_MPH` from `local_config.h`.

**Speed correction.** If you run bigger or smaller tires than stock, the truck's speed reading is off, and so are the distance count for the oil reminder, fuel economy and the thermostat check. Hold a steady speed, compare the SPEED tile with a phone GPS app, and set `SPEED_CORRECTION` to GPS ÷ dash (GPS 100, dash 95 → `1.053`).

**Truck scan.** The first time the dash connects, it asks the truck which readings it supports. **TRUCK REPORTS** shows how many of the tile readings it has, and the line below lists any that are missing. Missing ones show N/A and stop being polled, so the rest update faster. It also says whether the truck reports airflow (MAF), which fuel economy needs. Tap **SCAN TRUCK** to run it again.

## Startup animation
At power-on the dash plays a ~3.3 s intro: a chrome emblem spins in and settles face-on, "4RUNNER" wipes in underneath in slanted chrome letters, and a shine sweeps across. Then it goes to the usual "Starting..." screen. It's drawn live from maths, with no stored pictures. The emblem is a hand-drawn approximation and the letters are original shapes, for this personal dash only.
- It's **off by default**. To turn it on for your own dash, create a file `local_config.h` in the `FourRunnerDash` folder containing `#define BOOT_ANIMATION true`, then upload again. Delete the file (or set it to `false`) to turn it off.
- It never plays after a freeze restart, so the "Restarted after a freeze" message shows straight away.
- Preview it on the Mac without the board: `tools/boot_preview.sh` writes `tools/preview_out/boot_animation.gif` from the sketch's own code.
- The connection screens use the same chrome "4RUNNER" lettering as their title, with **DASH** underneath (`title_screen.png` in the same preview folder).
- With the serial monitor open, the board prints `Boot animation: N frames in M ms (X fps)` at start-up.

## Custom boot video
Instead of the startup animation, a dash can play its own short boot video (about 4.6 s). The video is rendered on a computer, not drawn live, so it can use soft light, glow, blur and smooth fonts.
- Make one with `tools/bootvideo/render.py` (Python 3 with numpy, scipy and Pillow; ffmpeg for the preview). Scenes: `skyline`, `topo`, `crawler`, `annoyed`, `chrome`. Example: `python3 tools/bootvideo/render.py crawler --name "Your name" --line1 "2.5in lift" --out preview --install`. It writes `preview/preview.mp4` and `preview/poster.png` to check first; `--install` copies `boot_video_data.h` into the `FourRunnerDash` folder.
- Upload as usual. If `boot_video_data.h` is present, the video plays instead of the startup animation; delete the file to go back. It's ignored by git, so your name stays off GitHub.
- Size: each frame stores only what changed, as small JPEGs (decoded by the ESP32's built-in decoder). Videos are 0.2–1.4 MB; the firmware leaves about 1.8 MB free.
- With the serial monitor open, the board prints `Boot video: N frames in M ms (X fps)`. It never skips frames, so if the board decodes slower than 15 fps the video just runs a little longer.
- The text uses Montserrat (SIL Open Font License 1.1, see `licenses/`), baked into the frames.

## The light on the back of the board
INFO > **LED MODE** cycles **STATUS** (green while the ECU is answering), **RAINBOW** (slow colour cycle, dimmer at night) and **OFF**. Your choice is remembered. In every mode an alarm still takes over the light (amber, or flashing red), and it shows blue while looking for the adapter. On the bench, with the board on USB, sending the line `rainbow` at 115200 baud plays one colour cycle so you can see it without the truck.

## Customizing the look
Colours, card and button corners, the header line, the header name and the title style all live in one file, `theme.h`. You don't need to edit it by hand:

1. In Finder, open the project's `tools` folder and double-click **Customize Look.command**. A Terminal window opens (leave it open) and your browser shows the customizer. The very first time it takes about 30 seconds to get ready.
2. Pick a starting look (**Original** is today's dark look; **Classic** is the first black-and-grey one; also **High contrast**, **Amber retro**, **Night**) and change anything with the colour pickers, sliders and buttons. The big preview redraws as you go. Use the buttons under it to see every screen: MAIN, MAIN with alarms, FUEL, CODES, MAINT, the keypad, INFO, the connecting screen and the pick list.
3. Watch the **Readability check**. Green is fine. Yellow is readable but below the usual guideline. Red means text or alarms would be hard to read in the truck (for example, warning amber too close to critical red), and **Save** stays off until it's fixed.
4. Press **Save look**. It writes `theme.h`; the previous look is kept in `tools/look/backups/`. **Undo changes** goes back to what's saved, and the **Original** look is always one click away.
5. Upload the sketch again (section 2) for the dash to show it. Close the Terminal window when you're done.

Notes:
- The preview runs the dash's own drawing code on the Mac, so layout and text match the board exactly. The real panel's colours shift a bit with viewing angle, so judge final colours on the dash.
- MAIN, FUEL, the header and the tabs use the smooth font; CODES, MAINT, TRIP, INFO and the connection screens' status lines still use the board's built-in blocky font. To change the smooth font or its sizes, run `tools/make_font.py` (it rebuilds `font_smooth.h`), then re-flash.
- The connection screens' title is the Hakari Gauge seal and wordmark, a pre-rendered image in `wordmark_hakari.h`. To redraw it (size, colours), run `tools/make_wordmark.py` (needs Pillow; uses Inter from `tools/fonts/`), then re-flash.
- The customizer only works on your Mac (it refuses anything that isn't this Mac's browser), and it never touches the truck or the board.

## Connecting to the adapter

Your VP11 (Android version, PIN `1234`) calls itself **OBDII**. The dash looks for that name, and also accepts `OBD2`, `VEEPEAK`, or any name starting with `OBDLINK` (for OBDLink adapters), in any mix of capitals. It never connects to other devices such as an FM transmitter. An OBDLink adapter is untested with this dash; if it uses a PIN other than 1234, set `OBD_BT_PIN` in `local_config.h`.

**Auto-remember.** Once the adapter has connected and answered, the dash saves its address. From then on it connects straight to it in a few seconds at each power-on, instead of searching for about 20 seconds. If you change adapters, the saved address stops working, so the dash searches again and remembers the new one.

**Picking a device yourself.** If the dash can't find the adapter by name, it lists everything it heard as big buttons:
- Each button shows the device's name and address. Names that look like an OBD adapter (OBDII, OBD2, VEEPEAK, OBDLINK...) are blue.
- **Tap one to connect.** If it answers as an OBD adapter, the dash remembers it for next time.
- If you tap something that isn't an adapter (an FM transmitter, say), the connection fails or the adapter setup fails three times, then the dash goes back to searching. It's never remembered.
- With no tap, the dash searches again after 15 seconds. The countdown is shown at the bottom.
- An empty screen ("Adapter not found") is normal when the adapter isn't plugged in, because phones and Macs don't answer this kind of search.
- Only the Android VP11 works with this dash (classic Bluetooth). The iPhone version uses a different kind of Bluetooth.

## Is the dash itself working?

- **Heartbeat dot** (top right, left of the status text): blinks with every fresh reading. If it stops blinking, the readings on screen are stale.
- **Status text** (top right): `ECU OK` (green), `WAITING FOR ECU` (key off), `ECU NOT RESPONDING` (red), `KEY OFF?` (grey), `BT CONNECTING` (can't find the adapter).
- **Key off with the dash still powered** (a 12 V socket that stays live): after 60 s with no answer from the truck and the battery below 13.2 V (not charging), the dash shows a grey `KEY OFF?`, dims the screen, turns the board light off and only asks the truck once every 30 s instead of several times a second. In between it reads the battery from the adapter itself (which doesn't touch the truck), so the battery reading stays on screen. Start the engine and it's back within about 15 s (it sees the alternator charging); with the key on and the engine off, within about 30 s. Tap the screen to make it ask straight away. If the engine is running (13.2 V or more) and the truck stops answering, it stays on the red `ECU NOT RESPONDING` instead. The settings are `KEYOFF_AFTER_S`, `KEYOFF_PROBE_S` and `BRIGHT_KEYOFF`.
- **Board light:** green only while the truck is answering. It turns blue while the dash looks for the adapter, the same as at power-on.
- **Freeze protection:** if the dash ever locks up for 90 seconds, it restarts itself and shows "Restarted after a freeze". Your odometer and oil settings are kept; the trip max resets.
- **Tiles** show `--` when there's no reading from the last 10 seconds, so an old number never lingers (for example after key-off). **N/A** only means the truck itself says it doesn't have that reading.
- **Junk replies are ignored.** Every reply must start with the code for the reading that was asked for. A garbled or late reply is dropped instead of shown, and a temperature beyond the normal range has to be confirmed by a second reply before it's believed. A real extreme reading still sets off the red alarm.
- **Alarms don't flicker.** An alarm starts at its threshold and only clears 2 °C (0.2 V for volts) below it.

## Checking the dash's logic (optional)

`tests/run_tests.sh` (next to the `FourRunnerDash` folder) checks the code reader (including refusals and junk replies, which must never read as "no codes"), the clear confirmation, the reply decoder for every reading, the truck-scan decoding, the freeze frame reader, the trans trend math, the one-press-one-tap touch rule, the °F/mph/miles conversions, the fuel economy maths and the GX470 / 4th-gen trans temp decoder on your Mac. You don't need the board or the truck for it.

## Clearing codes

CODES > **CLEAR**, lift your finger, then tap **CONFIRM** within 5 s. CONFIRM has to be a separate tap at least half a second later: holding your finger on the button does nothing more. The same applies to **OIL CHANGED** and **ATF CHANGED**. Do it with the engine off and key ON.
- **Codes cleared** only shows if the truck confirms it. **Truck refused** means the codes are still there (some engine computers refuse while the engine runs). **No confirmation** means no clear answer came back: tap READ to check.
- If the truck refuses a code read or the reply is garbled, the dash says **no answer** and shows the list as "not read". It only says "no stored or pending codes" when the truck actually says so. Clearing also resets the readiness monitors, which re-set after a few days of normal driving. Write the codes down first.

## Safety notes
- The code is read-only except for "clear codes".
- Don't operate the touchscreen while driving. The pages are designed for glancing.
- Unplug the VP11 if the truck will sit for more than a few days, so it doesn't drain the battery.

## Ideas for v2
- Firmware updates from a browser over USB (the No FS partition layout leaves room for it)
- SD card logging of trips (the CYD's microSD slot is on its own SPI pins: 18/19/23, CS 5)

# Build your own Hakari Gauge

A plug-in dash screen for older Toyota trucks with an OBD-II port: 1996–2002 4Runners, 1st-gen Tacomas, the '96–'97 Land Cruiser 80, and the 2003–2009 Lexus GX470 and 4th-gen 4Runner V8. About an hour start to finish, most of it waiting for software to install. No soldering.

> Tested so far on one truck: a 1999 4Runner automatic. Other years and models should work for the standard readings, but treat them as untested until you've tried yours.

## What you'll get

| On every truck with OBD-II | Only some trucks |
|---|---|
| Coolant temp, RPM, speed, battery volts, intake air temp, throttle, engine load | **Trans temp:** '99–'02 4Runner automatics (and, untested, '99–'04 Tacoma automatics). The GX470 and 4th-gen 4Runner V8 use a different request, with a second sensor for the torque converter: published by owners, **not yet checked on those trucks**. '96–'98 trucks, manuals and the Land Cruiser 80 have none: the big cards show coolant and volts instead |
| Check engine codes: read, clear, freeze frame | **Fuel economy** (now and trip average): trucks that report the airflow sensor (MAF). The dash checks this for you |
| Oil change reminder, thermostat check, battery check | **Fuel trims bank 2:** V6 and V8 only. 4-cylinder trucks show N/A |
| °C or °F, km/h or mph, switchable on the screen | |

The dash asks the truck which readings it supports. Anything the truck doesn't report shows **N/A** instead of a wrong number.

## 1. Parts (about $60–80 CAD)

| Part | Notes |
|---|---|
| **ESP32-2432S028R "Cheap Yellow Display"**, 2.8" | Buy the version that comes with an acrylic case (DIYmalls sells one). Both the one-USB and two-USB versions work; see step 3 |
| **Veepeak OBDCheck VP11, the Bluetooth version marked "Android"** | **Not** the BLE / iPhone version. The screen only talks to classic Bluetooth |
| 12 V USB car charger | Any decent one with a USB-A port. Best in a socket that switches off with the key. If yours stays live, the dash goes quiet and dim with the key off (`KEY OFF?`), but the adapter stays powered |
| Micro-USB **data** cable | Some cheap cables are charge-only and won't upload. If the computer doesn't see the board, try another cable |
| Mount (optional) | Double-sided tape, a phone vent clip, or a 3D-printed bracket |

## 2. Install the software (one time, about 15 minutes)

1. Install **Arduino IDE 2** from arduino.cc/en/software.
2. **File > Preferences > Additional boards manager URLs**, paste:
   `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
3. **Tools > Board > Boards Manager**, search **esp32**, install **"esp32 by Espressif Systems" version 3.3.13**. Don't use 4.x: it drops the Bluetooth library this needs.
4. **Tools > Manage Libraries**, install:
   - **GFX Library for Arduino** (Moon On Our Nation)
   - **XPT2046_Touchscreen** (Paul Stoffregen)

   ELMduino is already inside the sketch (`FourRunnerDash/src/ELMduino`, with two crash fixes), so skip it.
5. If your computer doesn't see the board later, install the **CH340** USB driver from the chip maker's (WCH) site.

## 3. Get the code and set it up for your truck

1. Download the project from GitHub (**Code > Download ZIP**) and unzip it. Keep the folder named `FourRunnerDash`: Arduino needs the folder and the `.ino` file to share a name.
2. **Pick your truck.** In the `FourRunnerDash` folder, create a text file called `local_config.h`. Copy the template from `FourRunnerDash/profiles/README.md` into it and change the lines marked `<-`. The most important one is the profile:

| Your truck | Profile line |
|---|---|
| 4Runner '99–'02 automatic | `#include "profiles/4runner_3rdgen_auto.h"` (also what you get with no `local_config.h`) |
| 4Runner '96–'98, or any manual | `#include "profiles/4runner_3rdgen_no_trans.h"` |
| Tacoma '99–'04 automatic | `#include "profiles/tacoma_1stgen_auto.h"` |
| Tacoma '96–'98, or any manual | `#include "profiles/tacoma_1stgen_no_trans.h"` |
| Lexus GX470 | `#include "profiles/gx470.h"` |
| 4Runner 4th gen V8 | `#include "profiles/4runner_4thgen_v8.h"` |
| 4Runner 4th gen V6 | `#include "profiles/4runner_4thgen_v6.h"` |
| Land Cruiser 80, '96–'97 | `#include "profiles/landcruiser_80.h"` |

3. The other settings in the template, all optional:

| Setting | Set it to |
|---|---|
| `USE_FAHRENHEIT`, `USE_MPH` | `true` for °F and for mph/miles. This is only what the screen starts with: INFO > **UNITS** switches any time |
| `OIL_INTERVAL_KM` | Your oil change interval, **always in km** (8047 km = 5,000 miles, 4828 km = 3,000 miles) |
| `SPEED_CORRECTION` | Leave at `1.000` for now. Set it after a GPS check (step 6) if you run bigger tires |
| `BOARD_TWO_USB` | `true` (the default) if your board has two USB ports (micro-USB and USB-C), `false` if only micro-USB |
| Alarm temps (`TRANS_WARN_C`, etc.) | The defaults are a sensible start; they're always in °C |

Put your settings **above** the `#include "profiles/..."` line. Every setting is explained in the **USER SETTINGS** block at the top of `FourRunnerDash.ino`, and any of them can go in `local_config.h`.

## 4. Upload to the board

1. Plug the board in by its **micro-USB** port. On the two-USB board, the USB-C port won't work with a USB-C-to-USB-C cable.
2. Under **Tools**, set:
   - **Board:** ESP32 Dev Module
   - **Partition Scheme:** **No FS 4MB (2MB APP x2)**. Required: Bluetooth makes the program too big for the default, and the two app slots leave room for firmware updates.
   - **Upload Speed:** **460800**. The default 921600 fails on this board.
   - **Port:** the one that shows as `usbserial` (Mac) or `COM` (Windows)
3. Click **Upload** (→). If it sits at "Connecting...", hold the **BOOT** button on the back of the board until it starts.
4. The screen should light up and say it's connecting. With **Tools > Serial Monitor** open at 115200 baud, it prints `Vehicle profile: ...` so you can check it picked the right truck.

## 5. Put the board in its case

Follow the instructions that come with the case. Peel the protective film off the acrylic first, line the cut-outs up with the USB ports, and don't over-tighten the screws: acrylic cracks.

## 6. First drive

1. Plug the VP11 into the OBD port, under the dash on the driver's side.
2. Turn the key to **ON** or start the engine.
3. Plug the screen into the USB charger.
4. It finds the adapter by its Bluetooth name and remembers it. The first readings can take 5–10 seconds on '96–'04 Toyotas, whose diagnostic link is slow to start.
5. The header tells you where it's at:
   - **ECU OK** (green): working
   - **WAITING FOR ECU**: key is probably off
   - **BT CONNECTING**: it can't find the adapter. Check the VP11's light is on, and that it's the Android version.
6. **Units:** INFO > **UNITS** cycles °C + km/h, °F + mph, °F + km/h and °C + mph. It's remembered.
7. **Bigger tires?** Drive at a steady speed with a phone GPS app open. Compare it with the speed on the screen and set `SPEED_CORRECTION` to GPS ÷ screen (e.g. GPS 100, screen 94 → `1.064`), then upload again. This also fixes the distance count and fuel economy.
8. Open **MAINT** and enter your odometer and the odometer at your last oil change (in km or miles, to match the units), so the oil reminder starts counting.
9. Open **INFO**. After the first connection the dash has scanned the truck: the line above the buttons says whether it reports **MAF**. With MAF, the **FUEL** page shows fuel economy (an estimate from the airflow sensor; compare it with a fill-up).

### Is trans temp real on my truck?
On a cold start trans temp should lag behind coolant. In traffic or towing it should climb on its own. If it always matches coolant, or shows N/A, your truck doesn't report it: switch to the `no_trans` profile for your truck so the big cards show coolant and volts.

**GX470 / 4th-gen 4Runner V8:** this request hasn't been checked on these trucks yet. If you have Techstream or a ScanGauge, compare the TRANS (pan) and **T/C** (torque converter) readings with it. The serial monitor prints each `21D9 reply` for comparison. The card reads **TRANS?** until the first cold start, when the dash checks which bytes hold the pan temp; if neither choice fits, it shows N/A and a TRANS CHECK badge rather than a wrong number. If the pan reading is still well off, the notes by `TRANS_TOYOTA_EXT` in the sketch say what to try. Please open an issue with what you found.

## Troubleshooting

| Problem | Fix |
|---|---|
| "Sketch too big" when uploading | Set Partition Scheme to **No FS 4MB (2MB APP x2)** |
| "Two vehicle profiles picked" | Keep only one `#include "profiles/..."` line in `local_config.h` |
| "... redefined" warning about a setting | Move that setting above the `#include "profiles/..."` line |
| Colours look like a photo negative | Flip `BOARD_TWO_USB` (or `DISPLAY_INVERT`) |
| Screen upside down | Set `DISPLAY_ROTATION` to `3` |
| Taps land in the wrong spot | Adjust `TOUCH_X_MIN/MAX` and `TOUCH_Y_MIN/MAX` |
| Never connects to the adapter | Make sure it's the VP11 **Android** version (PIN 1234). Unplug the adapter for 10 seconds and try again |
| Readings show N/A | Your truck doesn't report that reading. Normal for trans temp on '96–'98 trucks and manuals |
| FUEL shows trims, no fuel economy | The truck doesn't report MAF (INFO says "MAF: no") |

More detail is in `FourRunnerDash/README.md`.

## Leave it plugged in?

Unplugging the adapter is the safe bet if the truck will sit for weeks.

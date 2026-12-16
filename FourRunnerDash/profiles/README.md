# Vehicle profiles

A vehicle profile tells the dash which truck it's in: the name in the header, where trans temp comes from (if anywhere), what the two big cards on MAIN show, and default oil interval and thermostat temperature.

You pick one in `FourRunnerDash/local_config.h`. That file isn't shared on GitHub, so each dash can have its own. With no `local_config.h` (or no profile in it), the dash uses `4runner_3rdgen_auto.h`.

| Profile file | For | Header | Trans temp | Big cards on MAIN | Tested on a truck? |
|---|---|---|---|---|---|
| `4runner_3rdgen_auto.h` | 4Runner '99–'02 automatic | 4RUNNER | Mode 01 PID B4 | Trans + coolant | **Yes** (1999) |
| `4runner_3rdgen_no_trans.h` | 4Runner '96–'98, or any manual | 4RUNNER | None | Coolant + volts | No |
| `tacoma_1stgen_auto.h` | Tacoma '99–'04 automatic | TACOMA | Mode 01 PID B4 (assumed, unverified) | Trans + coolant | No |
| `tacoma_1stgen_no_trans.h` | Tacoma '96–'98, or any manual | TACOMA | None | Coolant + volts | No |
| `gx470.h` | Lexus GX470 | GX470 | Mode 21 PID D9 on 2005+ CAN, pan + torque converter (unverified); B4 on 2003–04; cold-start self-check; learned thermostat threshold (80–84 °C) | Trans + coolant, converter in the strip | No |
| `gx460.h` | Lexus GX460 (2010+) | GX460 | Mode 21 PID 82 ("2182", header 7E0), pan bytes A,B + torque converter C,D (unverified; sources in the file); cold-start self-check; thermostat 80–84 °C placeholder with learned threshold | Trans + coolant, converter in the strip | No |
| `4runner_4thgen_v8.h` | 4Runner 4th gen V8 | 4RUNNER | Same as the GX470 (including the self-check and learned thermostat threshold) | Trans + coolant, converter in the strip | No |
| `4runner_4thgen_v6.h` | 4Runner 4th gen V6 (2003–09) | 4RUNNER | Same requests as the V8 (unverified on a V6); cold-start self-check on every year; thermostat 80–84 °C (manual) with a learned threshold | Trans + coolant, converter in the strip | No |
| `landcruiser_80.h` | Land Cruiser 80, '96–'97 (1FZ-FE, OBD-II) | LC80 | None | Coolant + volts | No |

Each profile file explains its choices and where they come from. A trans temp the truck doesn't answer just shows **N/A**; it never shows a made-up number.

A profile turns "Yes" only with a real capture from that truck in `tools/stress/captures/`. The first gauge shipped for a "No" profile is the chance to get one: see `docs/continuous-improvement.md`.

## How to set up a dash

1. Copy one of the templates below into `FourRunnerDash/local_config.h`.
2. Change the values marked `<-`.
3. Upload as usual (`docs/build-guide.md`).

**Overrides go above the `#include` line.** The profile only fills in what isn't set yet. A value set below the include makes the compiler complain that it's defined twice.

Display units in the template are only the **first power-on** default. The owner can switch at any time with INFO > UNITS, and the dash remembers the choice.

### Template: any truck

```cpp
// local_config.h: settings for one dash (not shared on GitHub)

// --- Units on first power-on (INFO > UNITS changes them later) ---
#define USE_FAHRENHEIT   false      // <- true for °F
#define USE_MPH          false      // <- true for mph and miles

// --- Adapter: lock this dash to one adapter (optional but recommended) ---
#define USE_OBD_MAC      false      // <- true once the address is filled in
#define OBD_MAC_BYTES    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }   // <- the adapter's Bluetooth address

// --- Maintenance (always in km and °C, whatever the display units) ---
#define OIL_INTERVAL_KM  5000       // <- 8047 km = 5,000 miles, 4828 km = 3,000 miles
#define SPEED_CORRECTION 1.000      // <- GPS speed / dash speed, for bigger tires

// --- Startup ---
#define BOOT_ANIMATION   false      // the 4Runner emblem animation: personal use only

// --- The truck (pick exactly one) ---
#include "profiles/4runner_3rdgen_auto.h"   // <- see the table above
```

### Example: 2002 4Runner automatic, US owner

```cpp
#define USE_FAHRENHEIT   true
#define USE_MPH          true
#define OIL_INTERVAL_KM  8047       // 5,000 miles
#include "profiles/4runner_3rdgen_auto.h"
```

### Example: 2006 GX470, US owner

```cpp
#define USE_FAHRENHEIT   true
#define USE_MPH          true
#define OIL_INTERVAL_KM  8047       // 5,000 miles
#include "profiles/gx470.h"
```

A CAN truck (GX470, 4th-gen 4Runner) can't be tested in a K-line truck. Before handing it over, plan a five-minute check in the owner's truck: TRANS and T/C should fill in and move with driving. Do it from a cold start if you can: the dash's byte self-check needs one (the card reads TRANS? until then, then TRANS). The serial monitor (115200 baud) prints each `21D9 reply` so the bytes can be compared with Techstream or a ScanGauge.

### Example: '97 4Runner manual, metric

```cpp
#include "profiles/4runner_3rdgen_no_trans.h"
```

## Settings a profile sets

| Setting | What it does |
|---|---|
| `PROFILE_NAME` | Printed on the serial monitor at power-on |
| `HEADER_TITLE` | Name at the top left, up to 11 characters (capitals) |
| `TRANS_SOURCE` | `TRANS_NONE`, `TRANS_PID_B4` or `TRANS_TOYOTA_EXT` |
| `HERO_LAYOUT` | `HERO_TRANS_COOLANT`, `HERO_COOLANT_VOLTS` or `HERO_SPEED_TRANS` (speed + trans big, coolant in the strip; set per owner in local_config.h) |
| `OIL_INTERVAL_KM` | Default oil change interval |
| `THERMO_OK_C` | Coolant temp that counts as "thermostat opened" |

`TOYOTA_EXT_PAN_BYTE` and `TOYOTA_EXT_TC_BYTE` (only for `TRANS_TOYOTA_EXT`) say which bytes of the 21D9 reply hold the two temperatures. Leave them alone unless a check against Techstream shows the reading is off (see the notes by `TRANS_TOYOTA_EXT` in the sketch). The dash also tries one byte earlier by itself and keeps whichever matches the coolant on a cold start (`TOYOTA_EXT_AUTO_CHECK`, on by default).

## Adding a profile

Copy the closest profile, rename it, change the values, and say in a comment where each value came from. Don't guess a trans temp request: if there's no published source, use `TRANS_NONE`.

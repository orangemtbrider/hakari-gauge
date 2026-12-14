# Hakari Gauge

*Hakari (秤) is Japanese for a measuring scale.*

A plug-in touchscreen dash for older Toyota trucks, built from about $60 CAD of off-the-shelf parts. It shows the **transmission fluid temperature** the factory gauges never show, plus engine data, trouble codes and maintenance tracking. It turns on with the key and runs on its own, with no phone and no internet.

Built and tested on a **1999 4Runner** (3rd gen, 5VZ-FE V6, automatic). Not affiliated with or endorsed by Toyota.

![Main screen](docs/images/render_01_main.png)

## What it shows

| | |
|---|---|
| ![Main screen with alarms](docs/images/render_02_main_alarms.png) | ![Fuel trims](docs/images/render_03_fuel.png) |
| **MAIN:** trans and coolant temp with trip max, RPM, speed, battery volts, intake temp. Cards turn amber or red when something runs hot. | **FUEL:** fuel economy now and for the trip (on trucks that report airflow), plus short and long term fuel trims. |
| ![Codes](docs/images/render_04_codes.png) | ![Maintenance](docs/images/render_05_maint.png) |
| **CODES:** read and clear check-engine codes, pending codes (not confirmed yet) and the freeze frame from when a code set. Clearing needs a two-tap confirm. | **MAINT:** oil change reminder, minutes the trans has spent over 100 °C, thermostat check and fuel trim watch. |

Also: °C/°F and km/h/mph switchable on the screen, auto night dimming from the board's light sensor, a trans temp trend arrow, and a battery check. *Screens above are simulator renders with sample data.*

### In the truck

| | | |
|---|---|---|
| ![In the truck, main screen](docs/images/truck_5005.jpg) | ![In the truck, fuel trims](docs/images/truck_5009.jpg) | ![In the truck at night, maintenance page](docs/images/truck_5011.jpg) |

*Photos of an earlier version of the screen design running in a 1999 4Runner.*

## Parts

- **ESP32 "Cheap Yellow Display"**, model **ESP32-2432S028R** (2.8" touchscreen, about $15–20 USD)
- **Veepeak OBDCheck VP11**, the **Android version** (classic Bluetooth, about $16 USD). The iPhone/BLE version **won't pair** with the ESP32.
- A USB power cable from a 12 V USB adapter, and some way to mount the screen.

## Will it work on my truck?

It talks standard OBD-II, and the adapter finds the truck's protocol by itself (K-line on '96–'04 trucks, CAN on 2005+), so the engine data and codes should work on most trucks of this era. Only the 1999 4Runner has actually been tested.

Each dash is set up for its truck with a **vehicle profile**: 3rd-gen 4Runner ('99–'02 automatic, or '96–'98 / manual), 1st-gen Tacoma, Lexus GX470, 4th-gen 4Runner V8 and Land Cruiser 80. The profile sets the header name, where trans temp comes from, and what the big cards show when there's no trans temp. See [FourRunnerDash/profiles/README.md](FourRunnerDash/profiles/README.md).

**Trans temp is the catch.** It uses a Toyota-specific reading (mode 01, PID B4, the same one the ScanGauge "TFT" X-Gauge uses). From owner reports:
- It generally works on **1999+ automatics**.
- **1996–1998 trucks and manuals don't report it.** The dash shows N/A.
- Some 1999+ Tacomas don't report it either, depending on engine and transmission.
- **2005+ GX470 and 4th-gen 4Runner V8:** a different Toyota request (mode 21 PID D9) that owners have published for Torque Pro and ScanGauge, with a second sensor for the torque converter. **Not yet checked on one of these trucks.**
- **Land Cruiser 80:** no trans temp sensor the computer reports.

If you try it on another truck, please open an issue saying what it showed (year, model, engine, transmission).

## Setup

The full guide is in **[FourRunnerDash/README.md](FourRunnerDash/README.md)**: installing the Arduino software, uploading, pairing the adapter, checking the trans temp reading and every feature in detail.

Short version: Arduino IDE 2 + esp32 core 3.3.x, the libraries GFX Library for Arduino and XPT2046_Touchscreen (ELMduino comes inside the sketch), board "ESP32 Dev Module" with the "No FS 4MB (2MB APP x2)" partition scheme, pick your truck's profile in `FourRunnerDash/local_config.h`, then upload `FourRunnerDash/FourRunnerDash.ino`. Step by step for a first build: **[docs/build-guide.md](docs/build-guide.md)**.

Want a different look? `theme.h` holds the colours and styles, and on a Mac `tools/Customize Look.command` opens a live preview editor.

## Safety

- **Read-only.** It only reads data (standard modes 01, 02, 03 and 07, plus Toyota's mode 21 read for trans temp on the GX470 / 4th-gen profiles). The only thing it ever sends that changes anything is the standard "clear codes" command, and only after you confirm twice.
- Mount it so it doesn't block your view, airbags or controls, and don't fiddle with it while driving.
- The adapter draws a little power with the truck off. Unplug it if the truck will sit for more than a few days.
- Use at your own risk. See the [license](LICENSE).

## Developer notes

- `tests/run_tests.sh` runs host-side regression tests of the code parsers and dash logic on a Mac or Linux machine.
- `tools/sim/` builds a desktop simulator that runs the dash's real drawing code (used to make the renders above).

## Credits

Uses [ELMduino](https://github.com/PowerBroker2/ELMduino) (a copy of 3.4.1 with two crash fixes is in `FourRunnerDash/src/ELMduino`, MIT licence), [GFX Library for Arduino](https://github.com/moononournation/Arduino_GFX) and [XPT2046_Touchscreen](https://github.com/PaulStoffregen/XPT2046_Touchscreen). The trans temp code comes from the ScanGauge X-Gauge community. The smooth font is built from [Barlow Condensed](https://github.com/jpt/barlow) (SIL Open Font License 1.1, see `licenses/`). Boot videos use [Montserrat](https://github.com/JulietaUla/Montserrat) (same licence).

Code is MIT licensed. "Toyota", "4Runner", "Tacoma", "Land Cruiser", "Lexus" and "GX" are trademarks of Toyota Motor Corporation, used here only to say which vehicles this works with.

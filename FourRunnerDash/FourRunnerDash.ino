/*
  FourRunnerDash (Hakari Gauge): ESP32 "Cheap Yellow Display" + Veepeak VP11 dash
  for older Toyota trucks. Built and tested on a 1999 4Runner (5VZ-FE, automatic,
  ISO 9141-2 / K-line OBD-II); other trucks are set up with a vehicle profile
  (profiles/ folder, picked in local_config.h).

  Hardware
    - ESP32-2432S028R ("Cheap Yellow Display", ILI9341 + XPT2046 touch)
    - Veepeak OBDCheck VP11 (ELM327-compatible, Bluetooth Classic)

  Libraries (install via Arduino IDE > Library Manager)
    - ELMduino                     by PowerBroker2
    - GFX Library for Arduino      by Moon On Our Nation
    - XPT2046_Touchscreen          by Paul Stoffregen

  Board settings (Tools menu)
    - Board:            ESP32 Dev Module
    - Partition Scheme: No FS 4MB (2MB APP x2)   <-- required: Bluetooth is big, and two slots allow updates

  Pages (tap the bottom bar to switch)
    MAIN  : Trans temp (or volts, if the truck has none), coolant, RPM, speed, volts, intake air temp
    FUEL  : Fuel economy (if the truck reports MAF), fuel trims, throttle %, engine load %
    CODES : Stored + pending codes, freeze frame, clear codes (two-tap confirm)
    MAINT : Km/mile estimate, oil reminder, trans heat, thermostat, fuel trim
    INFO  : Battery at key-on, charging volts, screen dimming, units, truck scan

  Read-only by design: the only thing this sends that changes anything in
  the truck is "clear codes", and that needs two taps.
*/

#include <esp_arduino_version.h>
#include "src/ELMduino/ELMduino.h"   // ELMduino 3.4.1 with two crash fixes (src/ELMduino/ELMduino.cpp)
#include <Arduino_GFX_Library.h>
#include <SPI.h>
#include <XPT2046_Touchscreen.h>
#include <Preferences.h>
#include <esp_task_wdt.h>

// =====================================================================
//  USER SETTINGS — change these to suit
// =====================================================================
// Every setting below can be changed for one dash without editing this file:
// create local_config.h in this folder (it's not shared on GitHub), pick the
// vehicle profile there, and #define any setting you want different.
// profiles/README.md has ready-made local_config.h templates.

// Where trans temp comes from (a vehicle profile sets TRANS_SOURCE to one of these)
#define TRANS_NONE        0   // the truck doesn't report it ('96-'98, manuals, Land Cruiser 80)
#define TRANS_PID_B4      1   // Toyota mode 01 PID B4 ('99-'02 3rd-gen 4Runner automatics)
#define TRANS_TOYOTA_EXT  2   // Toyota mode 21 PID D9 to the engine ECU (2005+ CAN trucks), see below

// Hero cards on the MAIN page (a vehicle profile sets HERO_LAYOUT)
#define HERO_TRANS_COOLANT 0  // trans temp + coolant
#define HERO_COOLANT_VOLTS 1  // coolant + battery volts, for trucks with no trans temp
#define HERO_SPEED_TRANS   2  // speed + trans temp (owner's choice: coolant moves to the strip)

// How the dash reaches the truck (OBD_LINK). Bluetooth to an ELM327-type adapter
// (VP11) is for test units and DIY builds; wired (K-line + CAN through the
// carrier board, Bluetooth off) is for sold units. See src/wired/.
#define OBD_LINK_BT       0
#define OBD_LINK_WIRED    1

#if __has_include("local_config.h")
#include "local_config.h"
#endif

#ifndef OBD_LINK
#define OBD_LINK           OBD_LINK_BT
#endif
#if OBD_LINK == OBD_LINK_WIRED
#include "src/wired/wired_elm.h"
#ifndef HAKARI_HOST
#include "src/wired/esp32_ports.h"
#endif
#else
#include <BluetoothSerial.h>
#endif
#ifndef HAKARI_HOST
#include <esp_core_dump.h>          // the core saves a dump to the coredump partition on a crash
#endif

// Firmware version: bump it for every release (shown on INFO and sent over USB
// at power-on so the update page can tell which version a dash runs).
#define FW_VERSION "1.1.0"

// Unit ID: set per dash in local_config.h by the release script (letters and
// digits, not secret). The update page checks it before flashing so one dash's
// image can't land on another dash by mistake. "DIY" = a self-built dash.
#ifndef UNIT_ID
#define UNIT_ID "DIY"
#endif

// No profile picked: the '99-'02 3rd-gen 4Runner automatic (the truck this was built on)
#ifndef PROFILE_NAME
#include "profiles/4runner_3rdgen_auto.h"
#endif
#ifndef TRANS_SOURCE
#error "The vehicle profile must set TRANS_SOURCE"
#endif
#ifndef HERO_LAYOUT
#if TRANS_SOURCE == TRANS_NONE
#define HERO_LAYOUT HERO_COOLANT_VOLTS
#else
#define HERO_LAYOUT HERO_TRANS_COOLANT
#endif
#endif

// TRANS_TOYOTA_EXT (GX470, 4th-gen 4Runner V8; A750 automatic, 2005+ on CAN).
// UNVERIFIED: nobody has run this on one of those trucks for this project yet. The
// dash prints every 21D9 reply on the serial monitor so the bytes can be checked
// against Techstream or a ScanGauge; a reading that never arrives just shows N/A.
// What the published sources say (checked 2026-12-07):
//  - Request: header 7E0 (engine ECU), mode 21 PID D9, "21D9". 2010+ trucks (GX460)
//    use PID 82 instead ("2182"): a profile sets TOYOTA_EXT_PID "82" and its own bytes
//    (profiles/gx460.h has the sources). ScanGauge X-Gauge list (TXD 07E021D9, "CANSF
//    Pre 2010", "4-Runner 2005+"): scangauge.com/support/x-gauge-commands/toyota-lexus-scion/
//    and scangauge.com/xgauge/toyota-lexus-scion-cansf-transmission-temperature/ ;
//    GX owners: forum.ih8mud.com/threads/transmission-temps-a750f.1352756/
//  - Pan temp: Torque Pro bytes E,F, F = ((E*256+F)*7/100-400)/10, used here as
//    C = (E*256+F)*7/1800 - 40. Three owner write-ups agree, e.g.
//    4runners.com/threads/monitor-trans-temps-torque-pro-app-android-obd-jumper-method.25302/
//    (also toyota-4runner.org thread 174257, tacomaworld thread 183560).
//  - Torque converter temp: same formula on bytes G,H. One source only (an '09 V8
//    owner), and one 4th-gen owner could only get the pan temp.
//  - Not settled: one ScanGauge variant (RXF 046105D90000, RXD 4008) reads, by our
//    reading of ScanGauge's bit numbering, a single byte one place earlier. The dash
//    checks this itself (trans_check.h): it decodes both layouts and, on the first
//    cold start, keeps the one that reads like the coolant. Until then the tile says
//    TRANS?; if neither matches, N/A and a TRANS CHECK badge instead of a wrong number.
//    TOYOTA_EXT_AUTO_CHECK 0 turns this off and always uses the bytes below.
//  - 2003-04 trucks are ISO/KWP, not CAN; the dash then asks mode 01 PID B4 instead,
//    reported working on 2003-04 GX470s (same ih8mud thread). The same cold-start check
//    confirms or rejects the B4 reading there (one candidate instead of two).
#ifndef TOYOTA_EXT_PAN_BYTE
#define TOYOTA_EXT_PAN_BYTE 4      // E: data bytes counted from 0 after "61D9"
#endif
#ifndef TOYOTA_EXT_TC_BYTE
#define TOYOTA_EXT_TC_BYTE  6      // G
#endif
#ifndef TOYOTA_EXT_AUTO_CHECK
#define TOYOTA_EXT_AUTO_CHECK 1    // cold-start check of the byte layout (see above)
#endif
#ifndef TOYOTA_EXT_PID
#define TOYOTA_EXT_PID "D9"        // mode 21 PID: "D9" for 2005-09 CAN trucks, "82" for 2010+
#endif
#define TOYOTA_EXT_REQ  "21" TOYOTA_EXT_PID   // request sent to the engine ECU
#define TOYOTA_EXT_ECHO "61" TOYOTA_EXT_PID   // start of its reply
#ifndef TOYOTA_EXT_ALT_SHIFT
#define TOYOTA_EXT_ALT_SHIFT -1    // the self-check's second guess: this many bytes from the first
#endif
#if TOYOTA_EXT_AUTO_CHECK && (TOYOTA_EXT_PAN_BYTE + TOYOTA_EXT_ALT_SHIFT < 0 || TOYOTA_EXT_TC_BYTE + TOYOTA_EXT_ALT_SHIFT < 0)
#error "TOYOTA_EXT_AUTO_CHECK also tries TOYOTA_EXT_ALT_SHIFT bytes away: that byte must exist (0 or more)"
#endif
#include "trans_check.h"
#include "saved_block.h"    // checked records in flash, with a last-good copy
#include "power_guard.h"    // flash writes wait for steady power; reset log
#include "obd_capture.h"    // "capture on": record truck traffic for replay (listens only)
#ifndef HAKARI_HOST
// power_guard.h maps reset reasons by number so it can run on the Mac: hold it to the real enum
static_assert(ESP_RST_POWERON == RST_POWERON && ESP_RST_SW == RST_SW && ESP_RST_PANIC == RST_PANIC &&
              ESP_RST_INT_WDT == RST_INT_WDT && ESP_RST_TASK_WDT == RST_TASK_WDT && ESP_RST_WDT == RST_WDT &&
              ESP_RST_BROWNOUT == RST_BROWNOUT && ESP_RST_PWR_GLITCH == RST_PWR_GLITCH && ESP_RST_CPU_LOCKUP == RST_CPU_LOCKUP,
              "reset reason numbers changed in this ESP32 core: update power_guard.h");
#endif

// Bluetooth name of the OBD adapter. Alex's VP11 (Android version) shows up as
// "OBDII" (seen by the dash's own scan, 2026-12-06). If the exact name doesn't
// connect, the dash also accepts any nearby device whose name matches one of
// OBD_NAMES ignoring capitals, connects by its address, and remembers it.
// A name ending in * matches any name that starts with it ("OBDLINK*" also
// matches "OBDLink LX").
#ifndef OBD_BT_NAME
#define OBD_BT_NAME        "OBDII"
#endif
const char *OBD_NAMES[] = { "OBDII", "OBD2", "VEEPEAK", "OBDLINK*" };
#ifndef OBD_BT_PIN
#define OBD_BT_PIN         "1234"      // VP11 PIN for the Android version (Veepeak)
#endif

// Optional: connect by MAC address instead of name (more reliable).
// Set USE_OBD_MAC to true and fill in the address shown on your phone,
// e.g. #define OBD_MAC_BYTES { 0x00, 0x1D, 0xA5, 0x12, 0x34, 0x56 }
#ifndef USE_OBD_MAC
#define USE_OBD_MAC        false
#endif
#ifndef OBD_MAC_BYTES
#define OBD_MAC_BYTES      { 0x00, 0x1D, 0xA5, 0x00, 0x00, 0x00 }
#endif
uint8_t OBD_MAC[6] = OBD_MAC_BYTES;

// Wired link pins (OBD_LINK_WIRED). CYD defaults: GPIO 22 and 27 are free outputs,
// 35 is input-only. One RX pin serves both transceivers (wired-AND through
// Schottky diodes with a pull-up); only one protocol is ever active at a time.
#ifndef WIRED_KLINE_TX_PIN
#define WIRED_KLINE_TX_PIN 22
#endif
#ifndef WIRED_CAN_TX_PIN
#define WIRED_CAN_TX_PIN   27
#endif
#ifndef WIRED_RX_PIN
#define WIRED_RX_PIN       35
#endif
// Battery volts at the OBD port through a divider (-1 = no divider on this board).
// WIRED_VBAT_RATIO = (R1 + R2) / R2.
#ifndef WIRED_VBAT_PIN
#define WIRED_VBAT_PIN     -1
#endif
#ifndef WIRED_VBAT_RATIO
#define WIRED_VBAT_RATIO   5.7
#endif
// Does the link report battery volts (ATRV)? An ELM327 adapter does.
#if OBD_LINK == OBD_LINK_WIRED && WIRED_VBAT_PIN < 0
#define LINK_HAS_VBAT      0
#else
#define LINK_HAS_VBAT      1
#endif

// Units shown on the very first power-on. After that, INFO > UNITS switches them
// and the choice is remembered. Alarms and saved values always work in °C and km.
#ifndef USE_FAHRENHEIT
#define USE_FAHRENHEIT     false       // false = °C, true = °F
#endif
#ifndef USE_MPH
#define USE_MPH            false       // false = km/h and km, true = mph and miles
#endif

// Alarm thresholds (always in °C / volts)
#ifndef TRANS_WARN_C
#define TRANS_WARN_C       105         // ~220 °F  — fluid starting to cook
#endif
#ifndef TRANS_CRIT_C
#define TRANS_CRIT_C       120         // ~250 °F  — back off now
#endif
#ifndef COOLANT_WARN_C
#define COOLANT_WARN_C     105
#endif
#ifndef COOLANT_CRIT_C
#define COOLANT_CRIT_C     110
#endif
#ifndef VOLTS_LOW
#define VOLTS_LOW          12.0        // below this with engine running = charging problem
#endif
// After a warning chirp, stay quiet this long before chirping again (the tile
// and LED keep showing the warning). 5 min: a trans temp swinging around the
// limit on rolling hills otherwise chirps every few seconds, while a second
// climb a few minutes later still gets its own chirp. Critical always beeps.
#ifndef CHIRP_COOLDOWN_MIN
#define CHIRP_COOLDOWN_MIN 5
#endif

// Display quirks — some CYD batches need one of these flipped
// Board version. Alex's board has two USB ports (micro-USB + USB-C): the "CYD2USB"
// version, whose screen shows inverted colours unless told otherwise, and looks
// better with a gamma tweak (both per the witnessmenow CYD notes). Set false for
// the original board with only a micro-USB port.
#ifndef BOARD_TWO_USB
#define BOARD_TWO_USB      true
#endif
#ifndef DISPLAY_INVERT
#define DISPLAY_INVERT     BOARD_TWO_USB   // flip this if colours look like a photo negative
#endif
#ifndef DISPLAY_ROTATION
#define DISPLAY_ROTATION   1           // 1 = landscape, USB port on the right; 3 = flipped
#endif

// Startup animation: chrome emblem + "4RUNNER" (~3.3 s) at power-on.
// Off by default: the emblem is a personal touch modelled on a car maker's badge.
// To turn it on for your own dash, put this in local_config.h:
//   #define BOOT_ANIMATION true
// Never runs after a freeze restart.
//
// Custom boot video instead: render one on a Mac with tools/bootvideo/render.py
// (--install puts boot_video_data.h in this folder, not shared). When that file
// is here, the video plays at power-on in place of the emblem.
#ifndef BOOT_ANIMATION
#define BOOT_ANIMATION     false
#endif

// Touch calibration (raw XPT2046 readings at screen edges)
#ifndef TOUCH_X_MIN
#define TOUCH_X_MIN        200
#endif
#ifndef TOUCH_X_MAX
#define TOUCH_X_MAX        3700
#endif
#ifndef TOUCH_Y_MIN
#define TOUCH_Y_MIN        240
#endif
#ifndef TOUCH_Y_MAX
#define TOUCH_Y_MAX        3800
#endif

// Oil change reminder (older trucks can't report the odometer, so the dash counts
// the distance itself). Always set in km, whatever the display units: the vehicle
// profile sets the default interval; 8047 km = 5,000 miles.
#ifndef OIL_INTERVAL_KM
#define OIL_INTERVAL_KM    5000        // km between oil changes
#endif
#ifndef OIL_WARN_KM
#define OIL_WARN_KM        500         // header goes amber this many km before due
#endif

// Thermostat check (each trip): coolant should reach THERMO_OK_C within
// THERMO_DRIVE_MIN minutes of driving above 20 km/h. The vehicle profile sets
// THERMO_OK_C; check it against your repair manual's thermostat opening temperature.
#ifndef THERMO_OK_C
#define THERMO_OK_C        80
#endif
#ifndef THERMO_DRIVE_MIN
#define THERMO_DRIVE_MIN   15
#endif
// Learned threshold (thermo_learn.h): a profile that sets THERMO_OK_MAX_C to the top of
// the manual's opening range lets the dash raise the threshold, up to that, to suit
// this truck's normal warm level. Not set = the plain THERMO_OK_C check.
#ifndef THERMO_OK_MAX_C
#define THERMO_OK_MAX_C    THERMO_OK_C
#endif
#include "thermo_learn.h"

// Trans fluid heat: minutes at or above TRANS_HOT_C since the last fluid change.
// TRANS_HEAT_LIMIT_MIN is a starting point, NOT a Toyota figure: set your own.
#ifndef TRANS_HOT_C
#define TRANS_HOT_C        100
#endif
#ifndef TRANS_HEAT_LIMIT_MIN
#define TRANS_HEAT_LIMIT_MIN 600
#endif

// Fuel trim watch: long-term trim beyond +/- FT_WARN_PCT on 3 readings in a row,
// judged only once coolant is at least FT_WARM_C. 10% is a common rule of thumb
// for "worth investigating", not a Toyota spec.
#ifndef FT_WARN_PCT
#define FT_WARN_PCT        10
#endif
#ifndef FT_WARM_C
#define FT_WARM_C          70
#endif

// Fuel economy from the mass air flow sensor (PID 10) and speed, shown on FUEL.
// Only on trucks that report MAF (INFO > SCAN TRUCK shows "MAF: yes"). It's an
// estimate: see the constants by fuelRateLph(). false = never ask for MAF.
#ifndef FUEL_ECONOMY
#define FUEL_ECONOMY       true
#endif

// Pending codes (mode 07, read-only): checked this long after connecting, then every
#ifndef PENDING_FIRST_S
#define PENDING_FIRST_S    20
#endif
#ifndef PENDING_EVERY_MIN
#define PENDING_EVERY_MIN  10
#endif

// Screen dimming. The CYD's light sensor reads 0 in bright light and higher
// numbers in the dark, and it isn't very precise. The INFO page shows the live
// reading: note it at dusk and set these two. INFO > SCREEN also forces DAY/NIGHT.
#ifndef BRIGHT_DAY
#define BRIGHT_DAY         255         // backlight, 0-255
#endif
#ifndef BRIGHT_NIGHT
#define BRIGHT_NIGHT       40
#endif

// Key off, dash still powered (a 12 V socket that stays live): after this long
// with no answer from the engine computer, the dash stops polling, asks once
// every KEYOFF_PROBE_S instead (a tap asks at once), reads the battery from the
// adapter in between (ATRV, which never touches the truck's bus, so the battery
// tile stays live and a started engine is noticed), shows "KEY OFF?", dims to
// BRIGHT_KEYOFF and turns the LED off. Full polling returns with the first
// answer. Without this it sends ~1,500 (K-line) to ~33,000 (CAN) requests an
// hour all night, which can keep a CAN truck's modules awake.
#ifndef KEYOFF_AFTER_S
#define KEYOFF_AFTER_S     60
#endif
#ifndef KEYOFF_PROBE_S
#define KEYOFF_PROBE_S     30
#endif
#ifndef BRIGHT_KEYOFF
#define BRIGHT_KEYOFF      15
#endif
#ifndef LDR_NIGHT_ABOVE
#define LDR_NIGHT_ABOVE    600         // switch to night brightness above this reading
#endif
#ifndef LDR_DAY_BELOW
#define LDR_DAY_BELOW      300         // back to day brightness below this
#endif

// Light on the back of the board. INFO > LED MODE cycles STATUS (green = ECU
// answering), RAINBOW and OFF; the choice is remembered. In every mode an alarm
// still takes over the light (amber, or flashing red) and it's blue while
// searching for the adapter.
#ifndef RAINBOW_CYCLE_MS
#define RAINBOW_CYCLE_MS   6000        // one trip round the colour wheel
#endif
#ifndef RAINBOW_DAY
#define RAINBOW_DAY        255         // rainbow brightness, 0-255
#endif
#ifndef RAINBOW_NIGHT
#define RAINBOW_NIGHT      40          // dimmer at night so it doesn't glare
#endif

// Speed correction for non-stock tire sizes. Drive at a steady speed, compare the
// SPEED tile with a phone GPS app, and set this to GPS / dash
// (e.g. GPS 100, dash 95 -> 1.053). Applies to speed, distance counted, fuel
// economy and the thermostat check.
#ifndef SPEED_CORRECTION
#define SPEED_CORRECTION   1.000
#endif

// Trans trend: arrow on the TRANS tile when it's rising/falling at least this fast,
// and "105C in ~6 min" when the next threshold is this close at the current rate
#ifndef TREND_MIN_RATE
#define TREND_MIN_RATE     0.5         // C per minute
#endif
#ifndef TREND_SHOW_MIN
#define TREND_SHOW_MIN     10
#endif

// Battery check at key-on (engine off). Typical lead-acid resting voltages are about
// 12.6 V full, 12.4 V ~75%, 12.2 V ~50%. Right after a drive it reads high.
#ifndef BATT_OK_V
#define BATT_OK_V          12.4
#endif
#ifndef BATT_WEAK_V
#define BATT_WEAK_V        12.2
#endif
#ifndef BATT_V_OFFSET
#define BATT_V_OFFSET      0.0         // added to the adapter's reading; set from a multimeter check
#endif

// Freeze protection: restart the dash if the program stops running this long
#ifndef WATCHDOG_S
#define WATCHDOG_S         90          // adapter init can block ~60 s worst case
#endif

#ifndef BUZZER_ENABLED
#define BUZZER_ENABLED     true        // speaker/buzzer on the CYD "SPEAK" connector (GPIO 26)
#endif

// =====================================================================
//  CYD pin map (ESP32-2432S028R) — don't change unless your board differs
// =====================================================================
#define TFT_DC   2
#define TFT_CS   15
#define TFT_SCK  14
#define TFT_MOSI 13
#define TFT_MISO 12
#define TFT_BL   21

#define TOUCH_CLK  25
#define TOUCH_MISO 39
#define TOUCH_MOSI 32
#define TOUCH_CS   33
#define TOUCH_IRQ  36

#define LED_R 4        // on-board RGB LED, active LOW
#define LED_G 16
#define LED_B 17
#define BUZZER_PIN 26
#define LDR_PIN    34   // light sensor

// =====================================================================
//  Look: colours, sizes, tile style and titles live in theme.h
//  (change them with tools/Customize Look.command, then re-flash)
// =====================================================================
#include "theme.h"
#include "font_smooth.h"   // smooth number/label font (tools/make_font.py)
#include "wordmark_hakari.h" // connection-screen title (tools/make_wordmark.py)
static_assert(sizeof(HEADER_TITLE) <= 12, "HEADER_TITLE is longer than 11 characters");
#if __has_include("boot_video_data.h")
#include "boot_video_data.h"     // this dash's boot video (tools/bootvideo/render.py)
#include "boot_player.h"
#define HAVE_BOOT_VIDEO    1
#else
#define HAVE_BOOT_VIDEO    0
#endif

// =====================================================================
//  Globals
// =====================================================================
#if OBD_LINK == OBD_LINK_WIRED
float wiredVbat();   // below, with the other link helpers
#ifndef HAKARI_HOST
wired::Esp32KLinePort kPort(Serial2, WIRED_RX_PIN, WIRED_KLINE_TX_PIN);
wired::Esp32CanPort   cPort(WIRED_CAN_TX_PIN, WIRED_RX_PIN);
#else
extern wired::KLinePort &kPort;   // the stress harness's fake trucks
extern wired::CanPort   &cPort;
#endif
wired::WiredElm obdLink(kPort, cPort, wiredVbat);
#else
BluetoothSerial SerialBT;
#endif
ELM327 elm;
CaptureStream obdCap;              // between the ELM code and the link: passes everything through

Arduino_DataBus *bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, TFT_MISO, HSPI);
Arduino_GFX *gfx = new Arduino_ILI9341(bus, GFX_NOT_DEFINED, DISPLAY_ROTATION, DISPLAY_INVERT);

SPIClass touchSPI(VSPI);
XPT2046_Touchscreen ts(TOUCH_CS, TOUCH_IRQ);

const int SCREEN_W = 320;
const int SCREEN_H = 240;
const int HEADER_H = 22;
const int NAV_H    = 30;
const int BTN_TOUCH_PAD = 10;   // page buttons also take taps this far above their top edge

// ---------------------------------------------------------------------
//  Readings
// ---------------------------------------------------------------------
enum PidId {
  P_TRANS, P_COOLANT, P_RPM, P_SPEED, P_VOLTS, P_IAT,
  P_STFT1, P_LTFT1, P_STFT2, P_LTFT2, P_TPS, P_LOAD,
  P_MAF,                     // mass air flow, for fuel economy
  P_TRANS2,                  // torque converter temp (TRANS_TOYOTA_EXT only; arrives with P_TRANS)
  P_ECON, P_TRIPECON,        // fuel economy now / this trip: worked out here, never asked for
  P_COUNT
};

struct Reading {
  float    value;
  bool     valid;        // a fresh, checked value (expires after STALE_MS)
  bool     unsupported;  // the truck keeps saying NO DATA for it: shown as N/A
  uint8_t  noData;       // NO DATA replies in a row
  uint8_t  oddCount;     // out-of-range replies in a row (2 in a row are believed)
  uint32_t lastTryMs;
  uint32_t lastGoodMs;
  uint16_t gapMs;        // usual time between good readings (smoothed), for showing "--" early
  int8_t   alarmLatch;   // alarm level with hysteresis
  String   shownText;    // what's currently drawn, to avoid flicker
  int      shownLevel;   // alarm level currently drawn
};
Reading rd[P_COUNT];

// How each reading is asked for and checked. A reply only counts if it carries
// the expected header ("41 0C" for RPM) followed by the right number of bytes;
// anything else (junk, "?", a late reply to an earlier question) is ignored.
// A value outside lo..hi is believed only when two replies in a row agree.
// The trailing "1" in each command tells the adapter to expect one reply,
// which is faster on the K-line (same as ELMduino sent before).
enum ReplyFmt { F_TEMP, F_TRANS, F_RPM, F_RAW, F_TRIM, F_PCT, F_VOLTS, F_MAF, F_NONE };
struct PidSpec { const char *cmd; const char *hdr; uint8_t nBytes; ReplyFmt fmt; float lo, hi; };
const PidSpec SPEC[P_COUNT] = {
  { "01B41", "41B4", 1, F_TRANS, -39, 150 },  // TRANS (Toyota): A - 40; raw 0 = no data
  { "01051", "4105", 1, F_TEMP,  -40, 130 },  // COOLANT: A - 40
  { "010C1", "410C", 2, F_RPM,     0, 7000 }, // RPM: (256A + B) / 4
  { "010D1", "410D", 1, F_RAW,     0, 200 },  // SPEED: A km/h
  { "ATRV",  "",     0, F_VOLTS,   6, 18 },   // VOLTS: adapter's own reading, e.g. "12.6V"
  { "010F1", "410F", 1, F_TEMP,  -40, 80 },   // INTAKE: A - 40
  { "01061", "4106", 1, F_TRIM, -100, 100 },  // STFT B1: (A - 128) * 100 / 128
  { "01071", "4107", 1, F_TRIM, -100, 100 },  // LTFT B1
  { "01081", "4108", 1, F_TRIM, -100, 100 },  // STFT B2
  { "01091", "4109", 1, F_TRIM, -100, 100 },  // LTFT B2
  { "01111", "4111", 1, F_PCT,     0, 100 },  // THROTTLE: A * 100 / 255
  { "01041", "4104", 1, F_PCT,     0, 100 },  // LOAD: A * 100 / 255
  { "01101", "4110", 2, F_MAF,     0, 655.35f }, // MAF: (256A + B) / 100 g/s
  { "",      "",     0, F_NONE,  -39, 150 },  // T/C: comes in the P_TRANS reply (TRANS_TOYOTA_EXT)
  { "",      "",     0, F_NONE,    0, 0 },    // ECON: worked out from MAF and speed
  { "",      "",     0, F_NONE,    0, 0 },    // TRIP ECON
};
const uint32_t STALE_MS = 10000;      // a value older than this shows "--"
const uint8_t  NO_DATA_LIMIT = 8;     // NO DATA replies in a row before N/A

const char *LABELS[P_COUNT] = {
  "TRANS", "COOLANT", "RPM", "SPEED", "VOLTS", "INTAKE",
  "STFT B1", "LTFT B1", "STFT B2", "LTFT B2", "THROTTLE", "LOAD",
  "MAF", "T/C", "ECON", "TRIP AVG"
};

// Standard mode 01 PID for each reading, for the "what does my truck support" scan.
// 0 = not covered by the scan: volts come from the adapter, trans temp is
// Toyota-specific (always tried if the profile has it), and fuel economy is
// worked out here.
const uint8_t PID_CODE[P_COUNT] = { 0, 0x05, 0x0C, 0x0D, 0, 0x0F, 0x06, 0x07, 0x08, 0x09, 0x11, 0x04,
                                    0x10, 0, 0, 0 };

// Pages
enum Page { PAGE_MAIN, PAGE_FUEL, PAGE_CODES, PAGE_MAINT, PAGE_TRIP, PAGE_INFO, PAGE_COUNT };
const char *PAGE_NAMES[PAGE_COUNT] = { "MAIN", "FUEL", "CODES", "MAINT", "TRIP", "INFO" };
Page page = PAGE_MAIN;


// Polling order per page. Trans + coolant are always in the rotation so
// alarms keep working on every page. RPM appears twice on MAIN so it feels livelier.
// Speed is in every list so the km count for the oil reminder keeps running.
// Readings the truck or profile doesn't have (trans on a '97, MAF) are skipped.
#if HERO_LAYOUT == HERO_COOLANT_VOLTS
const PidId POLL_MAIN[]  = { P_RPM, P_COOLANT, P_SPEED, P_RPM, P_VOLTS, P_IAT, P_RPM, P_LOAD };
#elif HERO_LAYOUT == HERO_SPEED_TRANS
const PidId POLL_MAIN[]  = { P_SPEED, P_TRANS, P_RPM, P_SPEED, P_COOLANT, P_VOLTS, P_SPEED, P_IAT };   // speed is a big card: read it more often
#else
const PidId POLL_MAIN[]  = { P_RPM, P_TRANS, P_SPEED, P_RPM, P_COOLANT, P_VOLTS, P_RPM, P_IAT };
#endif
const PidId POLL_FUEL[]  = { P_STFT1, P_STFT2, P_TRANS, P_LTFT1, P_SPEED, P_MAF, P_LTFT2, P_COOLANT, P_TPS, P_LOAD, P_MAF, P_VOLTS };   // volts: key-off check
const PidId POLL_CODES[] = { P_TRANS, P_SPEED, P_COOLANT, P_RPM, P_SPEED, P_VOLTS };   // also MAINT

uint8_t pollIndex = 0;
PidId   curPid    = P_RPM;
bool    queryInFlight = false;
bool    elmStarted = false;      // ELM327::begin() done once; reconnects only re-initialise

// Connection state
enum ConnState { CS_BT_CONNECTING, CS_ELM_INIT, CS_RUNNING };
ConnState conn = CS_BT_CONNECTING;
bool     ecuSeen = false;          // at least one successful ECU reply since connect
uint8_t  consecutiveFails = 0;
// The adapter itself, not the truck: replies that never came (timeout, STOPPED, too
// long) and replies that came but read as nothing, each counted in a row. A long run
// of either, or a reply that shows the adapter restarted (its command echoed back,
// or its "ELM327" banner), sets the adapter up again. NO DATA and bus errors are
// answers: the adapter is fine, the truck is quiet.
uint8_t  adapterQuietRun = 0, adapterJunkRun = 0;
const uint8_t ADAPTER_QUIET_LIMIT = 3;   // 3 timeouts in a row (~12 s on Bluetooth)
const uint8_t ADAPTER_JUNK_LIMIT  = 8;   // 8 unreadable replies in a row
uint16_t adapterRestarts = 0;            // since power-on (diag)
bool     adapterChecked = false;         // the adapter answered its own command since the ECU last failed
bool     adapterProbe = false;           // ask the adapter (ATRV) next: is it the adapter or the ECU that's quiet?
const char *sentCmd = "";                // the command in flight, to spot an echo
uint32_t loopMaxUs = 0, loopLastUs = 0;  // longest time between two running loop passes (diag)
bool     quietReinit = false;            // setting the adapter up again mid-drive: no splash, no beep
uint32_t lastBlockEndMs = 0, lastBlockLenMs = 0;   // the last blocking code job (speed/RPM "--" ignores it)
uint32_t lastEcuOkMs = 0;          // last good ECU reading
uint32_t lastConnAttempt = 0;

// Codes page
#define MAX_CODES 16
String   dtcCodes[MAX_CODES];
int      dtcCount = -1;            // stored codes (mode 03), -1 = not read yet
String   pendCodes[MAX_CODES];
int      pendCount = -1;           // pending codes (mode 07), -1 = not read yet
uint32_t nextPendingCheckMs = 0;
String   codesMsg = "Tap READ with the key ON.";
bool     clearArmed = false;
uint32_t clearArmedAt = 0;
enum PendingAction { PA_NONE, PA_READ, PA_CLEAR, PA_AUTO_PENDING, PA_SCAN, PA_PROTO };
PendingAction pending = PA_NONE;

// Alarms
int      worstLevel = 0;           // 0 ok, 1 warn, 2 crit
uint32_t lastBeep = 0;
uint32_t lastChirpMs = 0;          // last warning chirp (see CHIRP_COOLDOWN_MIN)
bool     chirpedYet = false;

// Touch: a tap counts once per press. A press ends after 60 ms with no touch.
uint32_t lastTouchSeenMs = 0;
bool     fingerDown = false;
const uint32_t CONFIRM_GAP_MS = 500;  // CONFIRM must be a separate press this long after arming

// Trip max trans temp. Trip = since the dash powered on (not reset by BT reconnects).
const float NO_TEMP = -999;
float    tripMaxTrans = NO_TEMP;
float    prevTrans    = NO_TEMP;   // last good trans reading, for the spike guard

// Trip summary (TRIP page): this trip and the one before, so whoever checks the truck
// later sees the hottest engine and trans temps, any warnings and any codes. It's on
// the screen for anyone to see, not hidden. The trip in progress is saved at stops and
// when a warning starts; it becomes "last trip" when the key goes off after driving,
// or at the next power-on if the dash lost power first.
struct TripSum {
  uint8_t  ver;                    // TRIP_SUM_VER: anything else is ignored
  uint8_t  warnMask;               // TW_* bits: which warnings went off
  uint8_t  warnCount;              // warnings that went off (each start counts once)
  uint8_t  codeCount;              // stored + pending codes seen (most at once)
  uint32_t driveSec;               // time above 20 km/h
  uint32_t distM;
  float    maxCoolant, maxTrans;   // C, NO_TEMP if none
  char     firstCode[8];
};
const uint8_t TRIP_SUM_VER = 1;
enum { TW_TRANS = 1, TW_TRANS_CRIT = 2, TW_COOLANT = 4, TW_COOLANT_CRIT = 8,
       TW_VOLTS = 16, TW_TRIM = 32, TW_CODES_READ = 64 };
TripSum  tripCur, tripLast;
bool     tripLastValid = false;
bool     tripDirty = false;        // tripCur changed since it was last saved
int      tripLvl[3] = { 0, 0, 0 }; // last alarm level seen: trans, coolant, volts
uint32_t tripDriveBaseMs = 0;      // driveMs when this trip started
double   tripDistM = 0;
bool     tripWasQuiet = false;
uint32_t tripSavedMs = 0;         // last routine save (see tripSave)
bool     tripTrimBase = false;     // fuel trim was already flagged when this trip started
String   shownTripSig;

// Heartbeat: header dot flips on every fresh ECU reading, so a frozen screen is obvious
bool     heartbeatOn = false;
bool     shownHeartbeat = true;
bool     recoveredFromFreeze = false;

// Odometer estimate + oil reminder (saved in flash, survives power-off)
Preferences prefs;
// Multi-byte records are saved as checked records (saved_block.h): two slots each.
// 1.0.0 saved them under the old keys (trL, trC, pidMask, thS), still read once if
// no checked record exists yet. Single numbers stay plain NVS entries (NVS checks those).
SavedBlock sbTripLast = SAVED_BLOCK("tLA", "tLB", 1);
SavedBlock sbTripCur  = SAVED_BLOCK("tCA", "tCB", 1);
SavedBlock sbPidMask  = SAVED_BLOCK("pmA", "pmB", 1);
SavedBlock sbThermo   = SAVED_BLOCK("thA", "thB", 1);
SavedBlock sbResets   = SAVED_BLOCK("rlA", "rlB", 1);
SupplyGuard supply;                // truck battery readings: is it safe to write flash?
bool     supplyHeld = false;       // routine saves are waiting for steady power
uint16_t supplyHolds = 0;          // times they had to wait (since power-on)
ResetLog resetLog;                 // why the board has restarted (saved)
ResetKind bootKind = RK_POWERON;
String   crashSummary;             // saved core dump at power-on ("" = none)
bool     tripSaveWaiting = false;  // a trip save is waiting for steady power
const uint32_t UNSET = 0xFFFFFFFF;
double   odoM      = 0;          // estimated odometer, metres
bool     odoKnown  = false;
uint32_t savedOdoM = 0;
uint32_t oilAtM    = UNSET;      // odometer at the last oil change, metres
uint32_t lastSpeedMs  = 0;
float    lastSpeedKph = 0;
String   shownBadge = "";

// MAINT page
enum KeypadTarget { KP_NONE, KP_ODO, KP_OIL };
KeypadTarget keypad = KP_NONE;
String   kpEntry = "";
int      armed = -1;             // MAINT button waiting for its CONFIRM tap, -1 = none
uint32_t armedAt = 0;

// Trans heat minutes (saved) and thermostat check (this trip only)
uint32_t heatSec = 0, savedHeatSec = 0, heatMsPending = 0;
uint32_t lastTransMs = 0;
float    lastTransC = 0;
float    prevCoolant = NO_TEMP, tripMaxCoolant = NO_TEMP;
uint32_t driveMs = 0;           // this trip's time above 20 km/h
enum ThermoVerdict { TH_PENDING, TH_OK, TH_CHECK };
ThermoVerdict thermo = TH_PENDING;
// Learned thermostat threshold (thermo_learn.h). Samples are saved; frozen once full.
uint8_t  thSamples[THERMO_LEARN_TRIPS];
uint8_t  thCount   = 0;
bool     thSampled = false;     // this trip's sample has been taken (or skipped)
float    thOkC     = THERMO_OK_C;

// Fuel trim watch (this trip only). Index 0 = bank 1, 1 = bank 2.
int      ftOut[2]  = { 0, 0 };          // consecutive readings out of range
bool     ftFlag[2] = { false, false };  // latched for the trip once flagged
bool     ftSeen[2] = { false, false };  // a warm reading arrived this trip
float    ftFlagVal[2] = { 0, 0 };
uint32_t lastSlowPollMs = 0;
uint32_t lastSendMs = 0;           // last request sent to the truck (key-off probing)
bool     probeVoltsNext = false;   // key-off: alternate ECU probe and adapter volts
bool     probeNow = false;         // key-off: a tap asks the truck straight away
uint8_t  slowIdx = 0;

// Screen brightness
enum DimMode { DIM_AUTO, DIM_DAY, DIM_NIGHT };
DimMode  dimMode = DIM_AUTO;
enum LedMode { LED_STATUS, LED_RAINBOW, LED_OFF };
LedMode  ledMode = LED_STATUS;
const char *LED_MODE_NAMES[3] = { "STATUS", "RAINBOW", "OFF" };
bool     ldrNight = false;           // what the light sensor says (with hysteresis)
float    ldrAvg = 0;
uint32_t lastLdrMs = 0, lastFadeMs = 0;
int      curBright = BRIGHT_DAY;

// Trans trend: recent readings for a straight-line fit (results cached per reading)
const int TR_N = 48;
uint32_t trT[TR_N];
float    trV[TR_N];
int      trCount = 0, trHead = 0;
int      trendDir = 0;               // -1 falling, 0 steady/unknown, 1 rising
float    minsToHot = -1, hotTarget = 0;

// Display units (INFO > UNITS, saved). Everything inside stays in C, km/h and metres.
bool unitF  = USE_FAHRENHEIT;
bool unitMi = USE_MPH;

// Toyota extended trans temp (TRANS_TOYOTA_EXT): asked for only once the adapter
// reports an 11-bit CAN protocol; other protocols get mode 01 PID B4 instead.
bool    protoKnown = false;        // ATDPN asked since this connection
bool    extTrans   = false;        // use the 21D9 request for trans temp
uint32_t protoRetryAt = 0;          // ATDPN didn't name a protocol: ask again after this
bool    canProto   = false;        // adapter is on CAN (ISO 15765): code replies carry a count byte
uint8_t extStep    = 0;            // 0 idle, 1 header set, 2 request sent, 3 header restored
int     extGot     = 0;            // result of the 21D9 reply, held until the header is back
float   extPan = 0, extTc = 0;
// Byte-layout self-check (trans_check.h). extLay is saved; one verdict per cold start.
uint8_t extLay      = EXT_UNCHECKED;
uint8_t extMisses   = 0;           // cold starts in a row where neither layout matched (saved)
bool    extColdDone = false;       // this cold start has been judged (re-armed once warm)
int     extG[2] = { 0, 0 };        // each layout's decode of the last reply (decodeToyotaExt result)
float   extP[2] = { 0, 0 }, extT[2] = { 0, 0 };
uint8_t extVotes[4] = { 0, 0, 0, 0 };   // cold replies this cold start: L0, L1, neither, both
const uint8_t EXT_VOTES_NEEDED = 3;      // cold replies judged before a verdict
const uint8_t EXT_VOTES_MAX = 10;         // cold replies before giving up on this cold start
// Which ECU answers the mode 21 trans request: 7E0 (engine ECU, the usual one) or
// 7E1 (a separate transmission ECU on some trucks). After NO_DATA_LIMIT no-answers
// the other one is tried; the one that answers is saved. N/A only once both failed.
const char *const EXT_HDR_CMD[2] = { "ATSH7E0", "ATSH7E1" };
uint8_t extHdr       = 0;          // index into EXT_HDR_CMD (saved as "extHdr")
uint8_t extHdrSaved  = 0;
uint8_t extHdrMisses = 0;          // ECUs in a row that gave no answer
uint8_t extNoAnsRun  = 0;          // no-answer replies in a row from the current ECU
bool    extNoAns     = false;      // last mode 21 reply was a no-answer (NO DATA, refusal, unreadable)
bool    extRestorePending = false; // ATSH7DF got no OK: send it again before anything else
// The byte check is per ECU: a layout confirmed on 7E0 says nothing about 7E1's record.
// extLay/extMisses are the current ECU's; the slots hold both (saved per ECU).
uint8_t extLaySlot[2]  = { EXT_UNCHECKED, EXT_UNCHECKED };
uint8_t extMissSlot[2] = { 0, 0 };
uint8_t coldLaneIdx    = 0;

// The cold-start check runs on every TRANS_TOYOTA_EXT truck once its protocol is known:
// 2005+ CAN (21D9, two byte layouts) and 2003-04 KWP/ISO (mode 01 PID B4, one layout,
// so there it simply checks that B4 reads like a real trans temp).
bool extCheckActive() {
  return TOYOTA_EXT_AUTO_CHECK && TRANS_SOURCE == TRANS_TOYOTA_EXT && protoKnown;
}
// Trans temp shown with a "?" because it hasn't been checked on this truck yet
bool extUnconfirmed() { return extCheckActive() && extLay == EXT_UNCHECKED; }

// Fuel economy (this trip = since power-on, like the trip max temps)
double   tripFuelL = 0;            // litres used while MAF and speed were both being read
double   tripEconM = 0;            // metres driven over the same stretches
uint32_t lastMafMs = 0;
float    lastMafGs = 0;
uint32_t lastMafPollMs = 0;

// Freeze frame (mode 02): what the engine was doing when the stored code set
struct FreezeFrame { bool valid; String dtc; int rpm, coolant, speed, load; float ltft; };
FreezeFrame ff = { false, "", -1, -999, -1, -1, -999 };

// Battery check
float    keyOnV = NO_TEMP;           // resting voltage, captured once per power-on
float    lastRestV = NO_TEMP;        // previous engine-off reading (two-in-a-row guard)
float    chargeV = NO_TEMP;          // latest reading after 30 s of engine running
uint32_t engineRunSince = 0;

// Supported-PID scan (saved)
uint32_t pidMask[3] = { 0, 0, 0 };   // PIDs 01-20, 21-40, 41-60; MSB = lowest PID
bool     scanned = false;
bool     scanByUser = false;         // the next scan was asked for with SCAN TRUCK
bool     scanTried = false;          // scanned since this connection (the saved mask
                                    // is used until then, so a unit moved from another
                                    // truck or the bench simulator can't keep hiding
                                    // readings, e.g. bank 2 fuel trims, forever)
String   infoMsg = "";
String   shownInfoSig = "";
uint32_t lastInfoDraw = 0;
String   maintMsg = "";
String   shownMaintSig = "";
String   shownStatus = "";

// =====================================================================
//  Helpers
// =====================================================================
float cToDisplay(float c) { return unitF ? cToF(c) : c; }
const char *tempUnit()    { return unitF ? "F" : "C"; }
const char *distUnit()    { return unitMi ? "mi" : "km"; }

const char *unitFor(PidId id) {
  switch (id) {
    case P_TRANS: case P_COOLANT: case P_IAT: case P_TRANS2: return tempUnit();
    case P_RPM:   return "rpm";
    case P_SPEED: return unitMi ? "mph" : "km/h";
    case P_MAF:   return "g/s";
    case P_ECON: case P_TRIPECON: return unitMi ? "mpg" : "L/100km";
    case P_VOLTS: return "V";
    default:      return "%";
  }
}

// Alarm level for a value. `ease` loosens every threshold toward "keep alarming"
// (0 = the normal thresholds, 1 = the exit thresholds used for hysteresis).
int levelFor(PidId id, float v, int ease) {
  float t = ease * 2.0f;                 // temperatures: 2 C
  switch (id) {
    case P_TRANS:
      // TRANS? = the bytes aren't confirmed on this truck yet: shown, but never an alarm
      // (a believable-looking wrong byte must not warn). Coolant still alarms meanwhile.
      if (extUnconfirmed()) return 0;
      if (v >= TRANS_CRIT_C - t) return 2;
      if (v >= TRANS_WARN_C - t) return 1;
      return 0;
    case P_COOLANT:
      if (v >= COOLANT_CRIT_C - t) return 2;
      if (v >= COOLANT_WARN_C - t) return 1;
      return 0;
    case P_VOLTS:
      // only meaningful with the engine running (alternator charging)
      if (rd[P_RPM].valid && rd[P_RPM].value > 500 && v < VOLTS_LOW + ease * 0.2f) return 1;
      return 0;
    case P_LTFT1: case P_LTFT2:
      // amber tile only; fuel trims never beep or flash the LED
      if (engineWarm() && fabsf(v) >= FT_WARN_PCT - ease * 1.0f) return 1;
      return 0;
    default:
      return 0;
  }
}

// 0 = normal, 1 = warning, 2 = critical. Hysteresis: an alarm starts at the
// threshold but only ends 2 C (0.2 V, 1 %) back from it, so a reading hovering
// right at 105 C doesn't flicker and chirp on every crossing.
int alarmLevel(PidId id) {
  Reading &r = rd[id];
  if (!r.valid) { r.alarmLatch = 0; return 0; }
  int up = levelFor(id, r.value, 0), hold = levelFor(id, r.value, 1);
  int lvl = r.alarmLatch;
  if (up > lvl) lvl = up;
  else if (hold < lvl) lvl = hold;
  r.alarmLatch = lvl;
  return lvl;
}

// Speed and RPM change fast, so an old one misleads sooner: "--" once one is overdue
// by 3 of its usual gaps (at least FAST_STALE_MS), not STALE_MS. Display only: the
// reading stays valid for everything else until expireReadings drops it.
const uint32_t FAST_STALE_MS = 3000;
bool overdue(PidId id) {
  if (id != P_SPEED && id != P_RPM) return false;
  uint32_t limit = 3UL * rd[id].gapMs;
  if (limit < FAST_STALE_MS) limit = FAST_STALE_MS;
  uint32_t age = millis() - rd[id].lastGoodMs;
  // A blocking code job since that reading (no polling meanwhile) doesn't make it overdue
  if ((int32_t)(lastBlockEndMs - rd[id].lastGoodMs) > 0) age = age > lastBlockLenMs ? age - lastBlockLenMs : 0;
  return age > limit;
}

String formatValue(PidId id) {
  if (rd[id].unsupported || !onTruck(id)) return "N/A";
  if (!rd[id].valid || overdue(id)) return "--";
  float v = rd[id].value;
  char buf[16];
  switch (id) {
    case P_TRANS: case P_COOLANT: case P_IAT: case P_TRANS2:
      snprintf(buf, sizeof(buf), "%d", (int)roundf(cToDisplay(v))); break;
    case P_SPEED:
      snprintf(buf, sizeof(buf), "%d", (int)roundf(unitMi ? kmToMi(v) : v)); break;
    case P_ECON: case P_TRIPECON:                  // stored as L/100 km
      snprintf(buf, sizeof(buf), "%.1f", min(99.9f, unitMi ? l100ToMpg(v) : v)); break;
    case P_VOLTS:
      snprintf(buf, sizeof(buf), "%.1f", v); break;
    case P_STFT1: case P_LTFT1: case P_STFT2: case P_LTFT2:   // -100 shown whole so it fits the card
      snprintf(buf, sizeof(buf), fabsf(v) >= 99.95f ? "%+.0f" : "%+.1f", v); break;
    default:
      snprintf(buf, sizeof(buf), "%d", (int)roundf(v)); break;
  }
  return String(buf);
}

// The LED pins run on PWM so the light can show any colour. It's wired
// active LOW: 0 V is fully on, so the duty is inverted.
void ledRGB(uint8_t r, uint8_t g, uint8_t b) {
  ledcWrite(LED_R, 255 - r);
  ledcWrite(LED_G, 255 - g);
  ledcWrite(LED_B, 255 - b);
}

void setLed(bool r, bool g, bool b) { ledRGB(r ? 255 : 0, g ? 255 : 0, b ? 255 : 0); }

// Colour wheel: red -> yellow -> green -> cyan -> blue -> magenta -> red over
// cycleMs, at brightness `level` (0-255). Pure, so the Mac tests check it.
void rainbowRGB(uint32_t ms, uint32_t cycleMs, uint8_t level, uint8_t &r, uint8_t &g, uint8_t &b) {
  uint32_t pos = (uint32_t)(((uint64_t)(ms % cycleMs) * 1536) / cycleMs);   // 6 segments x 256
  uint8_t seg = pos / 256, f = pos % 256;
  uint8_t up = f, down = 255 - f;
  uint8_t R, G, B;
  switch (seg) {
    case 0:  R = 255;  G = up;   B = 0;    break;
    case 1:  R = down; G = 255;  B = 0;    break;
    case 2:  R = 0;    G = 255;  B = up;   break;
    case 3:  R = 0;    G = down; B = 255;  break;
    case 4:  R = up;   G = 0;    B = 255;  break;
    default: R = 255;  G = 0;    B = down; break;
  }
  r = (uint16_t)R * level / 255;
  g = (uint16_t)G * level / 255;
  b = (uint16_t)B * level / 255;
}

void beep(int freq, int ms) {
  if (BUZZER_ENABLED) tone(BUZZER_PIN, freq, ms);
}

// Approximate width of default 6x8 font text at a given size
int textW(const String &s, int size) { return s.length() * 6 * size; }

void drawCentered(const String &s, int cx, int y, int size, uint16_t fg, uint16_t bg) {
  gfx->setTextSize(size);
  gfx->setTextColor(fg, bg);
  gfx->setCursor(cx - textW(s, size) / 2, y);
  gfx->print(s);
}

// =====================================================================
//  Smooth text (anti-aliased Barlow Condensed, made by tools/make_font.py)
// =====================================================================
// Text is drawn into a small off-screen canvas, then sent to the screen in
// one go, so a changing number never flickers. Each glyph pixel holds 16
// levels of coverage, blended between the text colour and what's under it.
const int CV_MAX = 130 * 58;
uint16_t cvBuf[CV_MAX];
int cvX = 0, cvY = 0, cvW = 0, cvH = 0;

bool cvBegin(int x, int y, int w, int h, uint16_t bg) {
  if (w <= 0 || h <= 0 || w * h > CV_MAX) return false;
  cvX = x; cvY = y; cvW = w; cvH = h;
  for (int i = 0; i < w * h; i++) cvBuf[i] = bg;
  return true;
}

void cvPush() { gfx->draw16bitRGBBitmap(cvX, cvY, cvBuf, cvW, cvH); }

void cvFill(int x, int y, int w, int h, uint16_t c) {
  for (int j = max(y, cvY); j < min(y + h, cvY + cvH); j++)
    for (int i = max(x, cvX); i < min(x + w, cvX + cvW); i++) cvBuf[(j - cvY) * cvW + (i - cvX)] = c;
}

// Mix two RGB565 colours: a = 0 gives bg, 15 gives fg
uint16_t blend565(uint16_t bg, uint16_t fg, int a) {
  if (a <= 0) return bg;
  if (a >= 15) return fg;
  int r = (bg >> 11) + (((fg >> 11) - (bg >> 11)) * a) / 15;
  int g = ((bg >> 5) & 63) + ((((fg >> 5) & 63) - ((bg >> 5) & 63)) * a) / 15;
  int b = (bg & 31) + (((fg & 31) - (bg & 31)) * a) / 15;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

// The glyph for a character (lower case drawn as capitals), or nullptr
const SGlyph *glyphFor(const SFont &f, char c) {
  if (c >= 'a' && c <= 'z') c -= 32;
  if (c == 0) return nullptr;
  const char *p = strchr(f.chars, c);
  return p ? &f.g[p - f.chars] : nullptr;
}

// Width in pixels; `track` adds space between letters
int smoothWidth(const SFont &f, const char *s, int track) {
  int w = 0, n = 0;
  for (; *s; s++, n++) {
    const SGlyph *g = glyphFor(f, *s);
    w += (g ? g->adv : f.ascent / 3) + track;
  }
  return n ? w - track : 0;
}

// Draw into the canvas; x is the pen start, base the baseline. Returns the end x.
int cvText(const SFont &f, const char *s, int x, int base, uint16_t fg, int track) {
  for (; *s; s++) {
    const SGlyph *g = glyphFor(f, *s);
    if (!g) { x += f.ascent / 3 + track; continue; }
    int gx = x + g->dx - cvX, gy = base + g->dy - cvY, rowBytes = (g->w + 1) / 2;
    const uint8_t *p = f.bits + g->off;
    for (int j = 0; j < g->h; j++) {
      int yy = gy + j;
      if (yy < 0 || yy >= cvH) continue;
      for (int i = 0; i < g->w; i++) {
        int xx = gx + i;
        if (xx < 0 || xx >= cvW) continue;
        uint8_t b = p[j * rowBytes + i / 2];
        int a = (i & 1) ? (b & 15) : (b >> 4);
        if (a) { uint16_t &d = cvBuf[yy * cvW + xx]; d = blend565(d, fg, a); }
      }
    }
    x += g->adv + track;
  }
  return x;
}

// One line of smooth text on a plain background. align: 0 left, 1 centre, 2 right.
void smoothText(const SFont &f, const String &s, int x, int base, uint16_t fg, uint16_t bg, int track, int align) {
  int w = smoothWidth(f, s.c_str(), track);
  if (w <= 0) return;
  if (align == 1) x -= w / 2;
  else if (align == 2) x -= w;
  if (!cvBegin(x - 1, base - f.ascent - 1, w + 3, f.ascent + 5, bg)) return;
  cvText(f, s.c_str(), x, base, fg, track);
  cvPush();
}

// =====================================================================
//  Drawing
// =====================================================================
const int HEADER_BASE = 17;      // header text baseline
int hbX = 250;                   // heartbeat dot x: just left of the status text
int badgeX = 84;                 // header badge starts here

void drawHeader(const String &status, uint16_t statusColor) {
  gfx->fillRect(0, 0, SCREEN_W, HEADER_H, C_BG);
  smoothText(FONT_SMALL, HEADER_TITLE, 12, HEADER_BASE, C_DIM, C_BG, 2, 0);
  badgeX = 12 + smoothWidth(FONT_SMALL, HEADER_TITLE, 2) + 14;
  int w = smoothWidth(FONT_SMALL, status.c_str(), 1);
  smoothText(FONT_SMALL, status, SCREEN_W - 12, HEADER_BASE, statusColor, C_BG, 1, 2);
  hbX = SCREEN_W - 12 - w - 10;
  if (HEADER_LINE) gfx->drawFastHLine(0, HEADER_H - 1, SCREEN_W, C_EDGE);
  shownHeartbeat = !heartbeatOn;   // header was cleared: redraw dot and badge
  shownBadge = "-";
}

// Bottom tabs: words only, the selected one bright with a blue line under it.
// Taps are taken from above the words too (navTouchTop), so they're easy to hit.
const int NAV_BASE = 226;
void drawNav() {
  int y = SCREEN_H - NAV_H;
  int w = SCREEN_W / PAGE_COUNT;
  gfx->fillRect(0, y, SCREEN_W, NAV_H, C_BG);
  for (int i = 0; i < PAGE_COUNT; i++) {
    bool on = (i == page);
    int cx = i * w + w / 2;
    smoothText(FONT_SMALL, PAGE_NAMES[i], cx, NAV_BASE, on ? C_TEXT : C_NAV_TEXT, C_BG, 2, 1);
    if (on) gfx->fillRoundRect(cx - 14, NAV_BASE + 5, 28, 2, 1, C_TAB_LINE);
  }
}

// ---------------------------------------------------------------------
//  MAIN and FUEL: two big "hero" cards on top, a strip of four below
// ---------------------------------------------------------------------
const int HERO_Y = 28, HERO_W = 144, HERO_H = 118;
const int HERO_X[2] = { 12, 164 };
const int STRIP_X = 12, STRIP_Y = 154, STRIP_W = 296, STRIP_H = 50, STRIP_CELL = 74;
#if HERO_LAYOUT == HERO_COOLANT_VOLTS
const PidId MAIN_HERO[2]  = { P_COOLANT, P_VOLTS };              // no trans temp on this truck
const PidId MAIN_STRIP[4] = { P_RPM, P_SPEED, P_IAT, P_LOAD };
#elif HERO_LAYOUT == HERO_SPEED_TRANS
const PidId MAIN_HERO[2]  = { P_SPEED, P_TRANS };
const PidId MAIN_STRIP[4] = { P_RPM, P_COOLANT, P_VOLTS, P_IAT };   // coolant still alarms here
#elif TRANS_SOURCE == TRANS_TOYOTA_EXT
const PidId MAIN_HERO[2]  = { P_TRANS, P_COOLANT };
const PidId MAIN_STRIP[4] = { P_RPM, P_SPEED, P_VOLTS, P_TRANS2 };   // T/C = torque converter
#else
const PidId MAIN_HERO[2]  = { P_TRANS, P_COOLANT };
const PidId MAIN_STRIP[4] = { P_RPM, P_SPEED, P_VOLTS, P_IAT };
#endif
const PidId FUEL_HERO[2]  = { P_LTFT1, P_LTFT2 };
const PidId FUEL_STRIP[4] = { P_STFT1, P_STFT2, P_TPS, P_LOAD };
// With fuel economy (truck reports MAF): economy in the big cards, trims in the strip
const PidId ECON_HERO[2]  = { P_ECON, P_TRIPECON };
const PidId ECON_STRIP[4] = { P_LTFT1, P_LTFT2, P_STFT1, P_STFT2 };
bool fuelEconShown = false;      // which FUEL layout is on screen
String heroTopShown[2];          // what each hero's top line shows, to skip redraws

bool isTemp(PidId id) { return id == P_TRANS || id == P_COOLANT || id == P_IAT || id == P_TRANS2; }
bool isPct(PidId id)  { return id >= P_STFT1 && id <= P_LOAD; }
bool isEcon(PidId id) { return id == P_ECON || id == P_TRIPECON; }

// Labels that depend on the units
const char *label(PidId id) {
  if (id == P_ECON) return unitMi ? "MPG" : "L/100 KM";
  if (extUnconfirmed()) {                          // byte layout not checked yet: say so
    if (id == P_TRANS)  return "TRANS?";
    if (id == P_TRANS2) return "T/C?";
  }
  return LABELS[id];
}

// "MAX 98" for a trip max temperature
String maxText(float c) {
  return "MAX " + ((c == NO_TEMP) ? String("--") : String((int)roundf(cToDisplay(c))));
}

// Max text turns amber/red if the trip ever reached warning/critical
uint16_t tripMaxColor(float c, float warnC, float critC) {
  if (c == NO_TEMP) return C_DIM;
  if (c >= critC) return C_CRIT;
  if (c >= warnC) return C_WARN;
  return C_DIM;
}

// Count a temperature toward the trip max only once two back-to-back good
// readings agree it was at least that hot, so a single misread can't stick.
void updateTripMax(float v) {
  if (prevTrans != NO_TEMP) {
    float confirmed = min(v, prevTrans);
    if (confirmed > tripMaxTrans) {
      tripMaxTrans = confirmed;
      Serial.printf("New trip max trans temp: %.0f C\n", tripMaxTrans);
    }
    if (confirmed > tripCur.maxTrans) { tripCur.maxTrans = confirmed; tripDirty = true; }
  }
  prevTrans = v;
}

// Gauge bar under a hero number. Temperatures fill from 40 C to the critical
// limit; fuel trims grow left or right from a centre mark (full = 25 %).
void drawHeroBar(int x, int y, PidId id, int level, uint16_t bg) {
  const int W = 116, H = 4;
  uint16_t track = level ? blend565(bg, C_ALARM_TEXT, 4) : C_TRACK;
  uint16_t fill  = level ? C_ALARM_TEXT : C_OK;
  if (isEcon(id)) return;                    // no gauge bar for fuel economy
  gfx->fillRect(x, y, W, H, track);
  Reading &r = rd[id];
  bool show = r.valid && !r.unsupported;
  if (id == P_LTFT1 || id == P_LTFT2) {
    int mid = x + W / 2;
    if (show) {
      int len = (int)roundf(constrain(r.value / 25.0f, -1.0f, 1.0f) * (W / 2));
      if (len > 0) gfx->fillRect(mid, y, len, H, fill);
      if (len < 0) gfx->fillRect(mid + len, y, -len, H, fill);
    }
    gfx->fillRect(mid, y - 2, 1, H + 4, level ? C_ALARM_TEXT : C_DIM);
  } else if (show && id == P_SPEED) {
    // Display scale only: 0 to 130 km/h (about 80 mph) full
    int len = (int)roundf(constrain(r.value / 130.0f, 0.0f, 1.0f) * W);
    if (len > 0) gfx->fillRect(x, y, len, H, fill);
  } else if (show && id == P_VOLTS) {
    // Display scale only: 10 V empty to 16 V full (charging sits around 14 V)
    int len = (int)roundf(constrain((r.value - 10.0f) / 6.0f, 0.0f, 1.0f) * W);
    if (len > 0) gfx->fillRect(x, y, len, H, fill);
  } else if (show) {
    float crit = (id == P_TRANS) ? TRANS_CRIT_C : COOLANT_CRIT_C;
    int len = (int)roundf(constrain((r.value - 40.0f) / (crit - 40.0f), 0.0f, 1.0f) * W);
    if (len > 0) gfx->fillRect(x, y, len, H, fill);
  }
}

void drawHero(int slot, PidId id, bool force) {
  Reading &r = rd[id];
  int level = alarmLevel(id);
  String v = formatValue(id);

  // Top line: label (or TRANS's "105C IN ~6 MIN" warning) left, trip max right
  String left = id == P_SPEED ? String(unitMi ? "SPEED  MPH" : "SPEED  KM/H") : String(label(id)), right = "";
  uint16_t lc = level ? C_ALARM_TEXT : C_DIM, rc = lc;
  int arrow = 0;
  if (id == P_TRANS) {
    right = maxText(tripMaxTrans);
    if (!level) rc = tripMaxColor(tripMaxTrans, TRANS_WARN_C, TRANS_CRIT_C);
    if (r.valid && minsToHot >= 0 && minsToHot <= TREND_SHOW_MIN) {
      left = String((int)roundf(cToDisplay(hotTarget))) + "\xb0" + " IN ~" + String((int)ceilf(minsToHot)) + " MIN";
      right = "";                                  // no room for both
      if (!level) lc = C_WARN;
    } else if (r.valid) {
      arrow = trendDir;
    }
  } else if (id == P_COOLANT) {
    right = maxText(tripMaxCoolant);
    if (!level) rc = tripMaxColor(tripMaxCoolant, COOLANT_WARN_C, COOLANT_CRIT_C);
  } else if (id == P_TRIPECON) {
    right = String((long)(tripEconM / (unitMi ? 1609.344 : 1000.0))) + (unitMi ? " MI" : " KM");
  }
  String topSig = left + "|" + right + "|" + String(lc) + "|" + String(rc) + "|" + String(arrow);

  bool full  = force || level != r.shownLevel;
  bool topCh = full || topSig != heroTopShown[slot];
  bool valCh = full || v != r.shownText;
  if (!topCh && !valCh) return;

  int x0 = HERO_X[slot], y0 = HERO_Y;
  uint16_t bg = level == 2 ? C_CRIT : (level == 1 ? C_WARN : C_TILE);
  uint16_t fg = level ? C_ALARM_TEXT : C_TEXT;
  if (full) gfx->fillRoundRect(x0, y0, HERO_W, HERO_H, TILE_RADIUS, bg);

  if (topCh && cvBegin(x0 + 8, y0 + 6, 130, 19, bg)) {
    int end = cvText(FONT_SMALL, left.c_str(), x0 + 14, y0 + 20, lc, 1);
    if (right.length())
      cvText(FONT_SMALL, right.c_str(), x0 + 130 - smoothWidth(FONT_SMALL, right.c_str(), 1), y0 + 20, rc, 1);
    int ax = end + 7;                              // trend arrow after the label
    for (int k = 0; k < 6 && arrow; k++) {
      int row = (arrow > 0) ? y0 + 10 + k : y0 + 15 - k;
      cvFill(ax - k / 2 - 1, row, k + 2 - (k & 1), 1, lc);
    }
    cvPush();
    heroTopShown[slot] = topSig;
  }

  if (valCh && cvBegin(x0 + 8, y0 + 30, 130, 56, bg)) {
    const int base = y0 + 82;
    String unit = "";
    if (r.valid && !r.unsupported)
      unit = isTemp(id) ? String("\xb0") + tempUnit() : id == P_VOLTS ? String("V") : (isEcon(id) || id == P_SPEED) ? String("") : String("%");
    int vw = smoothWidth(FONT_BIG, v.c_str(), 0);
    if (14 + vw + 3 + smoothWidth(FONT_MED, unit.c_str(), 0) > 136) unit = "";   // too wide: drop the unit
    int end = cvText(FONT_BIG, v.c_str(), x0 + 14, base, fg, 0);
    if (unit.length()) cvText(FONT_MED, unit.c_str(), end + 3, base - 24, level ? C_ALARM_TEXT : C_DIM, 0);
    cvPush();
    drawHeroBar(x0 + 14, y0 + 98, id, level, bg);
  }

  r.shownText = v;
  r.shownLevel = level;
}

const char *stripLabel(PidId id) { return id == P_SPEED ? (unitMi ? "MPH" : "KM/H") : label(id); }

void drawStrip(const PidId *ids, bool force) {
  if (force) {
    gfx->fillRoundRect(STRIP_X, STRIP_Y, STRIP_W, STRIP_H, TILE_RADIUS, C_TILE);
    for (int k = 1; k < 4; k++) gfx->drawFastVLine(STRIP_X + k * STRIP_CELL, STRIP_Y + 10, STRIP_H - 20, C_TRACK);
    for (int k = 0; k < 4; k++)
      smoothText(FONT_SMALL, stripLabel(ids[k]), STRIP_X + k * STRIP_CELL + STRIP_CELL / 2, STRIP_Y + 43, C_DIM, C_TILE, 1, 1);
  }
  for (int k = 0; k < 4; k++) {
    PidId id = ids[k];
    Reading &r = rd[id];
    int level = alarmLevel(id);
    String v = formatValue(id);
    if (!force && v == r.shownText && level == r.shownLevel) continue;
    String s = v;
    if (r.valid && !r.unsupported) { if (isTemp(id)) s += "\xb0"; else if (isPct(id)) s += "%"; }
    int cx = STRIP_X + k * STRIP_CELL + STRIP_CELL / 2;
    if (cvBegin(cx - 35, STRIP_Y + 5, 70, 25, C_TILE)) {
      uint16_t c = level == 2 ? C_CRIT : (level == 1 ? C_WARN : C_TEXT);
      cvText(FONT_MED, s.c_str(), cx - smoothWidth(FONT_MED, s.c_str(), 0) / 2, STRIP_Y + 28, c, 0);
      cvPush();
    }
    r.shownText = v;
    r.shownLevel = level;
  }
}

void drawGauges(const PidId *hero, const PidId *strip, bool force) {
  drawHero(0, hero[0], force);
  drawHero(1, hero[1], force);
  drawStrip(strip, force);
}

// One labelled section of codes: up to 2 rows of 3, then "+N more"
int drawCodeSection(const char *label, String *codes, int count, int y, uint16_t color) {
  gfx->setTextSize(1);
  gfx->setTextColor(C_DIM, C_BG);
  gfx->setCursor(8, y);
  gfx->print(String(label) + (count >= 0 ? " (" + String(count) + ")" : String(" (not read)")));
  y += 10;
  if (count <= 0) return y + 4;
  gfx->setTextSize(2);
  gfx->setTextColor(color, C_BG);
  int shown = (count > 6) ? 5 : count;
  for (int i = 0; i < shown; i++) {
    gfx->setCursor(10 + (i % 3) * 104, y + (i / 3) * 18);
    gfx->print(codes[i]);
  }
  if (count > 6) {
    gfx->setCursor(10 + 2 * 104, y + 18);
    gfx->print("+" + String(count - 5));
  }
  return y + ((shown + 2) / 3) * 18 + 2;
}

void drawCodesPage() {
  int top = HEADER_H + 4;
  int bottom = SCREEN_H - NAV_H - 4;
  gfx->fillRect(0, top, SCREEN_W, bottom - top, C_BG);

  // Buttons
  int bw = 150, bh = 36, by = bottom - bh;
  gfx->fillRoundRect(6, by, bw, bh, BUTTON_RADIUS, C_NAV_ON);
  drawCentered("READ", 6 + bw / 2, by + 10, 2, C_TEXT, C_NAV_ON);
  uint16_t cbg = clearArmed ? C_CRIT : C_NAV;
  gfx->fillRoundRect(SCREEN_W - 6 - bw, by, bw, bh, BUTTON_RADIUS, cbg);
  drawCentered(clearArmed ? "CONFIRM?" : "CLEAR", SCREEN_W - 6 - bw / 2, by + 10, 2, C_TEXT, cbg);

  // Message
  gfx->setTextSize(1);
  gfx->setTextColor(C_DIM, C_BG);
  gfx->setCursor(8, top + 4);
  gfx->print(codesMsg);

  // Stored codes turn the check-engine light on; pending ones haven't yet
  int y = drawCodeSection("STORED", dtcCodes, dtcCount, top + 18, C_WARN);
  drawCodeSection("PENDING (not confirmed yet)", pendCodes, pendCount, y, C_ACCENT);

  if (clearArmed) {
    gfx->setTextSize(1);
    gfx->setTextColor(C_WARN, C_BG);
    gfx->setCursor(8, by - 24);
    gfx->print("Clearing also resets readiness monitors.");
    gfx->setCursor(8, by - 12);
    gfx->print("Engine OFF, key ON. Tap CONFIRM within 5 s.");
  } else if (ff.valid) {
    gfx->setTextSize(1);
    gfx->setTextColor(C_DIM, C_BG);
    gfx->setCursor(8, by - 24);
    gfx->print("Freeze frame for " + ff.dtc + " (when it set):");
    gfx->setTextColor(C_TEXT, C_BG);
    gfx->setCursor(8, by - 12);
    gfx->print(ffLine());
  }
}

// Fuel economy needs MAF: until the scan or the truck says there's none, assume it's there
bool econAvailable() { return onTruck(P_MAF) && !rd[P_MAF].unsupported; }

void drawPage(bool force) {
  if (page == PAGE_MAIN)       drawGauges(MAIN_HERO, MAIN_STRIP, force);
  else if (page == PAGE_FUEL) {
    bool e = econAvailable();
    if (e != fuelEconShown) { fuelEconShown = e; force = true; }   // layout changed
    if (e) drawGauges(ECON_HERO, ECON_STRIP, force);
    else   drawGauges(FUEL_HERO, FUEL_STRIP, force);
  }
  else if (page == PAGE_CODES) { if (force) drawCodesPage(); }
  else if (page == PAGE_MAINT) drawMaintPage(force);
  else if (page == PAGE_TRIP)  drawTripPage(force);
  else                         drawInfoPage(force);
}

void fullRedraw() {
  gfx->fillScreen(C_BG);
  shownStatus = "";
  updateStatus();
  drawHeartbeat();
  drawMaintBadge();
  drawNav();
  drawPage(true);
}

void updateStatus() {
  String s;
  uint16_t c;
  if (conn == CS_BT_CONNECTING)      { s = OBD_LINK == OBD_LINK_WIRED ? "STARTING..." : "BT CONNECTING...";   c = C_WARN; }
  else if (conn == CS_ELM_INIT)      { s = OBD_LINK == OBD_LINK_WIRED ? "OBD INIT..." : "ADAPTER INIT...";    c = C_WARN; }
  else if (keyOffQuiet())            { s = "KEY OFF?";           c = C_DIM; }
  else if (adapterQuietRun >= 2)     { s = OBD_LINK == OBD_LINK_WIRED ? "OBD LINK SILENT" : "ADAPTER SILENT"; c = C_CRIT; }
  else if (!ecuSeen)                 { s = "WAITING FOR ECU";    c = C_WARN; }
  else if (consecutiveFails >= 6)    { s = "ECU NOT RESPONDING"; c = C_CRIT; }
  else                               { s = "ECU OK";             c = C_OK; }
  if (s != shownStatus) {
    drawHeader(s, c);
    shownStatus = s;
  }
}

// Bluetooth devices heard by the last search. When the adapter isn't found they're
// shown as buttons, so any of them can be picked by tapping it.
const int NEARBY_MAX = 4;
String nearby[NEARBY_MAX];         // "NAME  AA:BB:..." lines (serial log)
String nearbyName[NEARBY_MAX], nearbyAddr[NEARBY_MAX];
int    nearbyCount = -1;           // -1 = no search yet

String foundObdAddr = "";          // a device with an OBD-looking name seen by the last search
String candidateAddr = "";         // address of the current connection, saved once the adapter answers
uint32_t pickUntilMs = 0;          // pick list is up until then (0 = not shown)
int      shownPickSecs = -1;
const uint32_t PICK_WAIT_MS = 15000;
uint8_t  elmInitFails = 0;

// Full-screen message used during connection
void splash(const String &line1, const String &line2) {
  gfx->fillScreen(C_BG);
  // Title: the Hakari Gauge lockup (seal + wordmark), a pre-rendered bitmap from
  // tools/make_wordmark.py, baseline at y 62. No Toyota lettering on sold units.
  gfx->draw16bitRGBBitmap((SCREEN_W - WORDMARK_W) / 2, 62 - WORDMARK_BASELINE,
                          (uint16_t *)wordmark_hakari, WORDMARK_W, WORDMARK_H);
  drawCentered(line1, SCREEN_W / 2, 120, 2, C_TEXT, C_BG);
  drawCentered(line2, SCREEN_W / 2, 150, 1, C_DIM, C_BG);
}

// =====================================================================
//  Connection
// =====================================================================
#if OBD_LINK == OBD_LINK_BT
// Does a Bluetooth name look like our OBD adapter? Exact match ignoring capitals,
// so "OBDii" counts but a music transmitter never does.
// A name in OBD_NAMES ending in * matches any name starting with it.
bool isObdName(const char *name) {
  if (!name || !name[0]) return false;
  for (const char *want : OBD_NAMES) {
    size_t n = strlen(want);
    if (n && want[n - 1] == '*') { if (strncasecmp(name, want, n - 1) == 0) return true; }
    else if (strcasecmp(name, want) == 0) return true;
  }
  return false;
}

// Auto-remember: once a device has answered as an OBD adapter (adapter setup
// worked), its address is saved in flash, so later power-ons connect straight
// to it in a few seconds instead of searching ~20 s. Saving only after the setup
// works means picking the wrong device (say, an FM transmitter) is never kept.
// If the saved address stops working (new adapter), the dash searches again.
void rememberAdapter(const String &addr) {
  if (addr.length() && addr != prefs.getString("obdAddr", "")) {
    prefs.putString("obdAddr", addr);
    Serial.println("Remembered adapter " + addr);
  }
}

// Pick list: one button per device heard, OBD-looking names highlighted
const int PICK_Y0 = 34, PICK_H = 42, PICK_GAP = 4;

void drawPickCountdown() {
  int secs = max(0, (int)((int32_t)(pickUntilMs - millis()) + 999) / 1000);
  if (secs == shownPickSecs) return;
  shownPickSecs = secs;
  gfx->fillRect(0, 222, SCREEN_W, 12, C_BG);
  drawCentered("Searching again in " + String(secs) + " s", SCREEN_W / 2, 224, 1, C_DIM, C_BG);
}

void showPickList(const String &msg) {
  gfx->fillScreen(C_BG);
  drawCentered(msg, SCREEN_W / 2, 6, 1, C_WARN, C_BG);
  drawCentered("Tap your OBD adapter to connect:", SCREEN_W / 2, 18, 1, C_TEXT, C_BG);
  for (int i = 0; i < nearbyCount; i++) {
    int y = PICK_Y0 + i * (PICK_H + PICK_GAP);
    uint16_t bg = isObdName(nearbyName[i].c_str()) ? C_NAV_ON : C_NAV;
    gfx->fillRoundRect(6, y, SCREEN_W - 12, PICK_H, BUTTON_RADIUS, bg);
    String n = nearbyName[i].length() ? nearbyName[i] : String("(no name)");
    if (n.length() > 24) n = n.substring(0, 23) + "~";
    gfx->setTextSize(2);
    gfx->setTextColor(C_TEXT, bg);
    gfx->setCursor(14, y + 6);
    gfx->print(n);
    gfx->setTextSize(1);
    gfx->setCursor(14, y + 28);
    gfx->print(nearbyAddr[i]);
  }
  pickUntilMs = millis() + PICK_WAIT_MS;
  shownPickSecs = -1;
  drawPickCountdown();
}

// Which pick-list row is at screen y, or -1
int pickRowAt(int y, int count) {
  if (y < PICK_Y0) return -1;
  int r = (y - PICK_Y0) / (PICK_H + PICK_GAP);
  if (r >= count || (y - PICK_Y0) % (PICK_H + PICK_GAP) >= PICK_H) return -1;
  return r;
}

// While the pick list is up: count down, and connect to a tapped device
void pickStep() {
  drawPickCountdown();
  int x = 0, y = 0;
  bool t = readTouch(x, y);
  if (!newPress(t, millis(), lastTouchSeenMs, fingerDown)) return;
  int r = pickRowAt(y, nearbyCount);
  if (r < 0) return;
  String name = nearbyName[r].length() ? nearbyName[r] : nearbyAddr[r];
  splash("Connecting...", name);
  esp_task_wdt_reset();
  if (SerialBT.connect(BTAddress(nearbyAddr[r]))) {
    candidateAddr = nearbyAddr[r];
    pickUntilMs = 0;
    elmInitFails = 0;
    conn = CS_ELM_INIT;
  } else {
    showPickList("Couldn't connect to " + name + ".");
  }
}

// Order: fixed address (USE_OBD_MAC) > remembered address > exact name >
// a device heard whose name matches ignoring capitals > the pick list.
bool connectBluetooth() {
  splash("Connecting...", "Looking for " OBD_BT_NAME);
  esp_task_wdt_reset();   // each attempt can block ~30 s
  candidateAddr = "";
  if (USE_OBD_MAC) {
    if (SerialBT.connect(OBD_MAC)) return true;
    splash("Adapter not found", "Is it plugged in? Retrying...");
    return false;
  }
  String saved = prefs.getString("obdAddr", "");
  if (saved.length() && SerialBT.connect(BTAddress(saved))) { candidateAddr = saved; return true; }
  esp_task_wdt_reset();
  if (SerialBT.connect(OBD_BT_NAME)) {
    listNearby();                                  // the name search saw its address
    candidateAddr = foundObdAddr;
    return true;
  }
  esp_task_wdt_reset();
  listNearby();
  if (foundObdAddr.length() && foundObdAddr != saved) {
    splash("Adapter found", "Connecting to " + foundObdAddr);
    esp_task_wdt_reset();
    if (SerialBT.connect(BTAddress(foundObdAddr))) { candidateAddr = foundObdAddr; return true; }
  }
  if (nearbyCount > 0) {
    showPickList(foundObdAddr.length() ? "Adapter seen but it didn't connect (PIN?)."
                                       : "Adapter not found by name.");
  } else {
    splash("Adapter not found", "Is it plugged in? Retrying...");
  }
  return false;
}

// One line of the nearby list: name (or "(no name)") and address, max 50 chars
String nearbyLine(const char *name, const char *addr) {
  String n = (name && name[0]) ? String(name) : String("(no name)");
  if (n.length() > 24) n = n.substring(0, 23) + "~";
  return n + "  " + addr;
}

// Collects the classic Bluetooth devices heard during the connect attempt (it
// searches ~20 s for OBD_BT_NAME and keeps everything it hears). Nothing extra is
// sent; it only reads names. Also printed on the serial monitor.
// Phones and Macs usually don't answer this kind of search, so an empty list is normal.
void listNearby() {
  BTScanResults *res = SerialBT.getScanResults();
  nearbyCount = 0;
  foundObdAddr = "";
  if (!res) return;
  Serial.printf("Bluetooth scan: %d device(s)\n", res->getCount());
  for (int i = 0; i < res->getCount(); i++) {
    BTAdvertisedDevice *d = res->getDevice(i);
    if (!d) continue;
    String addr = d->getAddress().toString(true);
    String name = d->haveName() ? String(d->getName().c_str()) : String("");
    String line = nearbyLine(name.c_str(), addr.c_str());
    Serial.println("  " + line);
    if (nearbyCount < NEARBY_MAX) {
      nearby[nearbyCount] = line;
      nearbyName[nearbyCount] = name;
      nearbyAddr[nearbyCount] = addr;
      nearbyCount++;
    }
    if (foundObdAddr.length() == 0 && isObdName(name.c_str())) foundObdAddr = addr;
  }
}
#endif  // OBD_LINK == OBD_LINK_BT

// The link the ELMduino code talks through: Bluetooth to an adapter, or the
// wired link's own ELM327-style interpreter (src/wired/wired_elm.h).
#if OBD_LINK == OBD_LINK_WIRED
// Battery volts at the OBD port (NAN on a board without the divider)
float wiredVbat() {
#if WIRED_VBAT_PIN >= 0
  return analogReadMilliVolts(WIRED_VBAT_PIN) * WIRED_VBAT_RATIO / 1000.0f;
#else
  return NAN;
#endif
}
Stream &obdStream() { obdCap.link = &obdLink; obdCap.out = &Serial; obdCap.clock = []() -> uint32_t { return millis(); }; return obdCap; }
bool linkUp()       { return true; }          // the cable is the link
void linkDrop()     { obdLink.close(); }
const uint16_t ELM_TIMEOUT_MS = 6000;         // a K-line search can take ~4 s
#else
Stream &obdStream() { obdCap.link = &SerialBT; obdCap.out = &Serial; obdCap.clock = []() -> uint32_t { return millis(); }; return obdCap; }
bool linkUp()       { return SerialBT.connected(); }
void linkDrop()     { SerialBT.disconnect(); }
const uint16_t ELM_TIMEOUT_MS = 4000;
#endif

// Reply buffer, in characters. 128 is ELMduino's default; a 21D9 reply comes in
// several CAN frames (with "0:", "1:" line markers before it's joined), so the
// TRANS_TOYOTA_EXT trucks get room to spare.
#if TRANS_SOURCE == TRANS_TOYOTA_EXT
const uint16_t ELM_PAYLOAD_LEN = 512;   // 2182 (2010+) reply length not known for every truck
#else
const uint16_t ELM_PAYLOAD_LEN = 128;
#endif

bool initElm() {
  if (!quietReinit) splash(OBD_LINK == OBD_LINK_WIRED ? "Wired OBD" : "Adapter found", "Starting OBD link (K-line init can take ~5 s)");
  esp_task_wdt_reset();   // adapter init can block ~60 s worst case
  // protocol '0' = auto. The '99 4Runner uses ISO 9141-2, which auto finds.
  // begin() allocates the reply buffer every time it's called, so it runs once;
  // reconnects only re-run the adapter setup.
  bool ok;
  if (!elmStarted) { ok = elm.begin(obdStream(), false, ELM_TIMEOUT_MS, '0', ELM_PAYLOAD_LEN); elmStarted = true; }
  else             ok = elm.initializeELM('0');
  bool quiet = quietReinit;
  quietReinit = false;                             // a second try is a real problem: the splash says so
  if (!ok) {
    splash("Adapter not responding", "Retrying...");
    return false;
  }
  if (quiet) Serial.println("Adapter set up again");
  return true;
}

// Clears everything tied to the current link. Trip values (max temps, km,
// thermostat verdict, battery at key-on) are kept: they belong to the power-on.
void resetReadings() {
  for (int i = 0; i < P_COUNT; i++) {
    if (i != P_TRIPECON) rd[i].valid = false;   // the trip average belongs to the power-on
    rd[i].unsupported = false;
    rd[i].noData = 0;
    rd[i].oddCount = 0;
    rd[i].lastTryMs = 0;
    rd[i].lastGoodMs = 0;
    rd[i].gapMs = 0;
    rd[i].alarmLatch = 0;
    rd[i].shownText = "";
    rd[i].shownLevel = -1;
  }
  ecuSeen = false;
  consecutiveFails = 0;
  adapterQuietRun = adapterJunkRun = 0;
  adapterChecked = adapterProbe = false;
  queryInFlight = false;
  pending = PA_NONE;
  clearArmed = false;
  armed = -1;
  lastSpeedMs = 0;
  lastTransMs = 0;
  prevTrans = NO_TEMP;
  prevCoolant = NO_TEMP;
  ftOut[0] = ftOut[1] = 0;
  trCount = 0;
  trendDir = 0;
  minsToHot = -1;
  lastRestV = NO_TEMP;
  engineRunSince = 0;
  protoKnown = false;
  scanTried = false;            // re-ask which readings this truck supports
  extTrans = false;
  canProto = false;
  protoRetryAt = millis();
  extStep = 0;
  extRestorePending = false;
  lastMafMs = 0;
  lastEcuOkMs = millis();       // key-off silence is counted from the (re)connect
  probeNow = false;
  probeVoltsNext = false;
}

// =====================================================================
//  Polling (non-blocking — one PID at a time)
// =====================================================================
const PidId *pollList(uint8_t &n) {
  switch (page) {
    case PAGE_FUEL:  n = sizeof(POLL_FUEL)  / sizeof(PidId); return POLL_FUEL;
    case PAGE_CODES:
    case PAGE_MAINT:
    case PAGE_TRIP:
    case PAGE_INFO:  n = sizeof(POLL_CODES) / sizeof(PidId); return POLL_CODES;
    default:         n = sizeof(POLL_MAIN)  / sizeof(PidId); return POLL_MAIN;
  }
}

// Key off: the engine computer hasn't answered for KEYOFF_AFTER_S and the
// battery isn't charging. Volts come from the adapter, so they keep arriving with
// the key off: 13.2 V or more means the alternator is turning, so a silent ECU
// with the engine running is a fault, not a parked truck. Then the dash keeps
// polling and shows ECU NOT RESPONDING in red.
bool keyOffQuiet() {
  if (conn != CS_RUNNING || millis() - lastEcuOkMs <= KEYOFF_AFTER_S * 1000UL) return false;
  return !(rd[P_VOLTS].valid && rd[P_VOLTS].value >= 13.2f);
}

bool engineWarm() { return rd[P_COOLANT].valid && rd[P_COOLANT].value >= FT_WARM_C; }

uint32_t lastIatPollMs = 0;
void pickNextPid() {
  if (adapterProbe) { adapterProbe = false; curPid = P_VOLTS; return; }   // see adapterTrouble
  // Slow lane: one long-term fuel trim every 15 s, alternating banks, so the
  // fuel trim watch runs on every page without slowing the main tiles.
  if (page != PAGE_FUEL && millis() - lastSlowPollMs > 15000) {
    lastSlowPollMs = millis();
    PidId id = (slowIdx++ % 2) ? P_LTFT2 : P_LTFT1;
    if (onTruck(id) && !(rd[id].unsupported && millis() - rd[id].lastTryMs < 30000)) { curPid = id; return; }
  }
  // Cold-start trans check lane: it needs intake air, which only MAIN reads. While a
  // check could still run (not judged since the engine was last warm), read it on the
  // other pages too, so the page the driver is on can't hold the check up.
  // RPM too (FUEL doesn't read it): the check needs a fresh engine-run time.
  if (page != PAGE_MAIN && extCheckActive() && !extColdDone && millis() - lastIatPollMs > 1500) {
    lastIatPollMs = millis();
    PidId id = (coldLaneIdx++ & 1) ? P_RPM : P_IAT;
    if (onTruck(id) && !(rd[id].unsupported && millis() - rd[id].lastTryMs < 30000)) { curPid = id; return; }
  }
  // Fuel economy lane: MAF every 2 s on the other pages, so the trip average
  // keeps counting wherever the screen is (FUEL asks for it in its own list).
  if (page != PAGE_FUEL && onTruck(P_MAF) && millis() - lastMafPollMs > 2000) {
    lastMafPollMs = millis();
    if (!(rd[P_MAF].unsupported && millis() - rd[P_MAF].lastTryMs < 30000)) { curPid = P_MAF; return; }
  }
  uint8_t n;
  const PidId *list = pollList(n);
  for (uint8_t tries = 0; tries < n; tries++) {
    pollIndex = (pollIndex + 1) % n;
    PidId id = list[pollIndex];
    // Unsupported PIDs get retried every 30 s in case the ECU just wasn't ready
    if (!onTruck(id)) continue;   // the scan (or the profile) says this truck doesn't report it
    if (id == P_TRANS && TRANS_SOURCE == TRANS_TOYOTA_EXT && !protoKnown) continue;   // not yet: see PA_PROTO
    // (A trans the byte check failed is N/A but still asked at the normal rate, so the
    // next cold start gets its votes inside the cold window and can recover it.)
    bool extFailedTrans = (id == P_TRANS && extCheckActive() && extLay == EXT_FAILED);
    if (rd[id].unsupported && !extFailedTrans && millis() - rd[id].lastTryMs < 30000) continue;
    curPid = id;
    return;
  }
  curPid = list[pollIndex];
}

// Bookkeeping for a checked, believable value
void acceptReading(PidId id, float v) {
  Reading &r = rd[id];
  uint32_t now = millis();
  if (r.valid && r.lastGoodMs && now - r.lastGoodMs < STALE_MS) {
    // Usual gap: a slow average. A long gap (an outage, a code job) counts as at most twice
    // the usual one, so it can't stretch the limit; a slower page still pulls it up in a few readings.
    uint32_t g = now - r.lastGoodMs;
    if (r.gapMs && g > 2UL * r.gapMs) g = 2UL * r.gapMs;
    r.gapMs = r.gapMs ? (uint16_t)((r.gapMs * 7UL + g) / 8) : (uint16_t)g;
  }
  r.value = v;
  r.valid = true;
  r.lastGoodMs = now;
  r.unsupported = false;
  r.noData = 0;
  if (id == P_TRANS && !extUnconfirmed()) { updateTripMax(v); addTransHeat(v); addTransSample(v); }   // TRANS?: display only
  if (id == P_COOLANT) updateCoolantTrip(v);
  if (id == P_LTFT1)   checkFuelTrim(0, v);
  if (id == P_LTFT2)   checkFuelTrim(1, v);
  if (id == P_SPEED)   addDistance(v);   // in range (0-200) by now
  if (id == P_RPM)     engineRunSince = (v > 500) ? (engineRunSince ? engineRunSince : millis()) : 0;
  if (id == P_VOLTS)   updateBattery(v);
  if (id == P_MAF)     addFuel(v);
}

// No usable value this time: break the back-to-back pairs that need two
// readings in a row (trip max, heat minutes, km count, thermostat max).
void breakPairs(PidId id) {
  if (id == P_TRANS)   { prevTrans = NO_TEMP; lastTransMs = 0; }
  if (id == P_COOLANT) prevCoolant = NO_TEMP;
  // Speed: no break. A lost reply between two good ones loses nothing, since the
  // distance is the average of the two over the time between them; addDistance's
  // 5 s limit already skips real gaps. (Breaking here lost ~10% of the km with 5% of
  // replies lost: tools/stress link.)
  if (id == P_MAF)     lastMafMs = 0;
}

// Values expire by age, so a quiet ECU (key off) shows "--" within STALE_MS
// instead of an old number. N/A is only for readings the truck says it lacks.
void expireReadings() {
  uint32_t now = millis();
  for (int i = 0; i < P_COUNT; i++) {
    if (i == P_TRIPECON) continue;                // a trip figure, not a live reading
    // Key off, volts are only read every KEYOFF_PROBE_S: keep them on screen until the next one
    uint32_t maxAge = (i == P_VOLTS && keyOffQuiet()) ? KEYOFF_PROBE_S * 1000UL + STALE_MS : STALE_MS;
    if (rd[i].valid && now - rd[i].lastGoodMs > maxAge) {
      rd[i].valid = false;
      if (i == P_RPM) engineRunSince = 0;
    }
  }
}

// One reading at a time, without blocking: send the request, then check for the
// reply on each loop pass. ELMduino's per-PID helpers aren't used because on a
// reply without the expected header they hand back the previous reading's value.
// Trans temp on TRANS_TOYOTA_EXT trucks takes three steps, one per loop pass like
// any other reading: point the adapter at the engine ECU (ATSH7E0), ask 21D9, then
// point it back at "all ECUs" (ATSH7DF, the 11-bit CAN default) before anything else
// is sent. The reply is held until the header is back. Mode 21 only reads.
// Returns true while the sequence is still going.
bool extTransStep(int8_t st) {
  if (extStep == 1) {                                // header set (or not): ask
    if (st == ELM_SUCCESS) { obdSend(TOYOTA_EXT_REQ); extStep = 2; return true; }
    extGot = 0;
  } else if (extStep == 2) {                         // reply in: decode, then restore
    // No answer = NO DATA, a refusal (7F 21 11/12/31: no mode 21 / no such record here),
    // an overflow, or a reply that doesn't decode. Busy/pending (7F 21 21/78) and an
    // all-zero value are answers, not refusals: they never move the dash to the other ECU.
    const char *pl = elm.payload;
    bool neg = (st == ELM_SUCCESS && strncmp(pl, "7F21", 4) == 0 && strstr(pl, TOYOTA_EXT_ECHO) == nullptr);
    bool refused = neg && (strncmp(pl + 4, "11", 2) == 0 || strncmp(pl + 4, "12", 2) == 0 || strncmp(pl + 4, "31", 2) == 0);
    extG[0] = extG[1] = (st == ELM_NO_DATA || refused) ? -1 : 0;
    if (st == ELM_BUFFER_OVERFLOW) Serial.println(TOYOTA_EXT_REQ " reply too long for the buffer");
    if (st == ELM_SUCCESS && !neg) {
      extG[0] = decodeToyotaExt(elm.payload, TOYOTA_EXT_PAN_BYTE, TOYOTA_EXT_TC_BYTE, extP[0], extT[0]);
#if TOYOTA_EXT_AUTO_CHECK
      if (TOYOTA_EXT_ALT_SHIFT != 0)                 // 0 = no second guess (one known layout)
        extG[1] = decodeToyotaExt(elm.payload, TOYOTA_EXT_PAN_BYTE + TOYOTA_EXT_ALT_SHIFT, TOYOTA_EXT_TC_BYTE + TOYOTA_EXT_ALT_SHIFT, extP[1], extT[1]);
#endif
    }
    extNoAns = st == ELM_NO_DATA || refused || st == ELM_BUFFER_OVERFLOW ||
               (st == ELM_SUCCESS && !neg && extG[0] == 0 && extG[1] == 0);
    int a = (extLay == EXT_L1) ? 1 : 0;
    extGot = extG[a]; extPan = extP[a]; extTc = extT[a];
    if (st == ELM_SUCCESS) Serial.printf("%s " TOYOTA_EXT_REQ " reply: %s -> %d (layout %d)\n", EXT_HDR_CMD[extHdr] + 4, elm.payload, extGot, a);   // for checking the bytes on a new truck
  } else {                                           // header restored (3), or a restore on its own (4)
    bool restoreOnly = (extStep == 4);
    extRestorePending = (st != ELM_SUCCESS);         // no OK: the header may still be 7E0/7E1
    if (extRestorePending) Serial.println("ATSH7DF got no OK: sending it again");
    extStep = 0;
    if (restoreOnly) { queryInFlight = false; return true; }
    return false;
  }
  obdSend("ATSH7DF");
  extStep = 3;
  return true;
}

void saveExtLayout() {
  extLaySlot[extHdr] = extLay; extMissSlot[extHdr] = extMisses;
  prefs.putUChar(extHdr ? "extLay1" : "extLay", extLay);
  prefs.putUChar(extHdr ? "extMiss1" : "extMiss", extMisses);
}

// Ask the other ECU for mode 21 from now on. Its byte layout is its own (saved per ECU:
// unchecked until a cold start confirms it), and nothing read from the old one stays up.
void extHop() {
  extLaySlot[extHdr] = extLay; extMissSlot[extHdr] = extMisses;
  extHdr ^= 1;
  extLay = extLaySlot[extHdr]; extMisses = extMissSlot[extHdr];
  extColdDone = false;
  memset(extVotes, 0, sizeof(extVotes));
  extNoAnsRun = 0;
  rd[P_TRANS].valid = rd[P_TRANS2].valid = false;
  rd[P_TRANS].shownText = rd[P_TRANS2].shownText = "";
  rd[P_TRANS].oddCount = 0;
  breakPairs(P_TRANS);
  trCount = 0; trendDir = 0; minsToHot = -1;
  Serial.printf("Trans: no answer, now asking %s (byte check state %02X)\n", EXT_HDR_CMD[extHdr] + 4, extLay);
}

// Byte-layout self-check (trans_check.h), on each 21D9 reply. Only replies on a cold
// soak count; after EXT_VOTES_NEEDED of them, the layout that matched the coolant at
// least twice is kept. Fewer agreeing votes = no conclusion. One verdict per cold
// start: it re-arms once the engine has warmed up (a dash on constant power may not
// be switched off between drives).
void extColdCheck() {
  if (!rd[P_COOLANT].valid) return;
  if (rd[P_COOLANT].value > EXT_COLD_MAX_C + 10) {
    extColdDone = false;
    memset(extVotes, 0, sizeof(extVotes));
    return;
  }
  // RPM must be fresh: a stale one reads as "engine not running" and would let a long idle count as a cold start
  if (extColdDone || (extG[0] <= 0 && extG[1] <= 0) || !rd[P_IAT].valid || !rd[P_RPM].valid) return;
  uint32_t runMs = engineRunSince ? millis() - engineRunSince : 0;
  if (!extIsColdSoak(rd[P_COOLANT].value, rd[P_IAT].value, runMs)) return;

  int v = extColdVerdictTc(rd[P_COOLANT].value, extG[0] > 0, extP[0], extG[0] == 2, extT[0],
                           extG[1] > 0, extP[1], extG[1] == 2, extT[1]);
  extVotes[v == EXT_L0 ? 0 : v == EXT_L1 ? 1 : v == EXT_V_NONE ? 2 : 3]++;
  // A "both matched" reply says nothing (on some trucks the second guess reads random
  // bytes that now and then land near the coolant), so it doesn't count toward the votes;
  // EXT_VOTES_MAX replies in all still end it, inside the cold window.
  int judged = extVotes[0] + extVotes[1] + extVotes[2];
  int total = judged + extVotes[3];
  if (judged < EXT_VOTES_NEEDED && total < EXT_VOTES_MAX) return;
  extColdDone = true;

  int verdict = EXT_V_BOTH;                        // no conclusion unless two votes agree
  if (extVotes[0] >= 2) verdict = EXT_L0;
  else if (extVotes[1] >= 2) verdict = EXT_L1;
  else if (extVotes[2] >= 2) verdict = EXT_V_NONE;
  uint8_t was = extLay, wasMisses = extMisses;
  extLay = extNextState(extLay, extMisses, verdict);
  Serial.printf("Trans byte check (coolant %.0f C, intake %.0f C): votes L0 %d, L1 %d, none %d, both %d -> state %02X\n",
                rd[P_COOLANT].value, rd[P_IAT].value, extVotes[0], extVotes[1], extVotes[2], extVotes[3], extLay);
  if (extLay != was || extMisses != wasMisses) saveExtLayout();
  if (extLay != was) {
    int a = (extLay == EXT_L1) ? 1 : 0;            // this reply, in the layout now in use
    extGot = extG[a]; extPan = extP[a]; extTc = extT[a];
    rd[P_TRANS].unsupported = rd[P_TRANS2].unsupported = false;
    rd[P_TRANS].valid = rd[P_TRANS2].valid = false;    // nothing shown from the old layout
    rd[P_TRANS].shownText = rd[P_TRANS2].shownText = "";
    tripMaxTrans = NO_TEMP;                        // trip max and trend may hold old-layout values
    tripCur.maxTrans = NO_TEMP;                    // and so may the TRIP page's hottest trans
    breakPairs(P_TRANS);
    trCount = 0; trendDir = 0; minsToHot = -1;
    if (page == PAGE_MAIN || page == PAGE_FUEL) drawPage(true);   // labels: TRANS? -> TRANS
  }
}

// Start the byte-layout check over (SCAN TRUCK on a dash that was already scanned:
// it may be on another truck now)
void resetExtLayout() {
  extHdrMisses = 0; extNoAnsRun = 0;
  if (extHdr || extHdrSaved) { extHdr = extHdrSaved = 0; prefs.putUChar("extHdr", 0); }   // 7E0 first again
  if (!TOYOTA_EXT_AUTO_CHECK) return;
  extLay = EXT_UNCHECKED; extMisses = 0; extColdDone = false;
  memset(extVotes, 0, sizeof(extVotes));
  extLaySlot[1] = EXT_UNCHECKED; extMissSlot[1] = 0;
  prefs.putUChar("extLay1", EXT_UNCHECKED); prefs.putUChar("extMiss1", 0);
  saveExtLayout();                                 // ECU 0 (now current)
}

void obdSend(const char *cmd) { sentCmd = cmd; elm.sendCommand(cmd); }

// Is the adapter itself in trouble (see adapterQuietRun)? Then it's set up again
// (CS_ELM_INIT: the same start-up as at power-on, which after 3 failures drops the
// link and searches again) and true is returned.
bool adapterTrouble(int8_t st) {
  size_t n = strlen(sentCmd);
  bool restarted = st == ELM_SUCCESS && (strstr(elm.payload, "ELM327") != nullptr ||
                   (n && strncmp(elm.payload, sentCmd, n) == 0));
  // An ECU request that times out may only mean the truck is quiet: with the key off a
  // K-line adapter's bus search can outlast the timeout on its own. So after two, the
  // adapter is asked its own question (ATRV); if it answers, ECU silence stops counting
  // until the ECU answers again. Its own commands timing out always count. Nothing
  // counts before the ECU's first answer (a K-line start-up can be slow too).
  bool silent = st == ELM_TIMEOUT || st == ELM_STOPPED || st == ELM_BUFFER_OVERFLOW;
  bool atCmd = strncmp(sentCmd, "AT", 2) == 0;
  if (silent && ecuSeen && (atCmd || (LINK_HAS_VBAT && !adapterChecked))) {
    if (adapterQuietRun < 255) adapterQuietRun++;
    if (adapterQuietRun == 2 && !atCmd && LINK_HAS_VBAT) adapterProbe = true;
  } else if (!silent) {
    if (atCmd && adapterQuietRun) adapterChecked = true;   // the adapter is fine; the ECU is quiet
    adapterQuietRun = 0;                           // it answered (NO DATA and bus errors too)
  }
  if (!restarted && adapterQuietRun < ADAPTER_QUIET_LIMIT && adapterJunkRun < ADAPTER_JUNK_LIMIT) return false;
  Serial.printf("Adapter %s: setting it up again\n", restarted ? "restarted (echo or banner)" :
                adapterQuietRun >= ADAPTER_QUIET_LIMIT ? "not answering" : "answering junk");
  if (adapterRestarts < 65535) adapterRestarts++;
  adapterQuietRun = adapterJunkRun = 0;
  queryInFlight = false; extStep = 0; extRestorePending = false;   // ATD puts the header back to 7DF
  conn = CS_ELM_INIT; elmInitFails = 0;
  quietReinit = true;                              // the page stays up; the status line says why
  updateStatus();
  return true;
}

void pollStep() {
  if (!queryInFlight && extRestorePending) {         // header not back on 7DF: nothing else until it is
    obdSend("ATSH7DF"); extStep = 4; queryInFlight = true; lastSendMs = millis();
    return;
  }
  if (!queryInFlight) {
    if (keyOffQuiet()) {                     // key-off probe: any ECU answer ends the quiet,
      curPid = probeVoltsNext && LINK_HAS_VBAT ? P_VOLTS : P_COOLANT;   // and 13.2 V or more (charging) does too
      probeVoltsNext = !probeVoltsNext;
    }
    else pickNextPid();
    lastSendMs = millis();
    if (curPid == P_TRANS && extTrans) { obdSend(EXT_HDR_CMD[extHdr]); extStep = 1; }
    else obdSend(SPEC[curPid].cmd);
    queryInFlight = true;
    return;
  }
  // Every byte already waiting, not one per loop pass (ELMduino takes one character a
  // call; at one per pass a 20-character reply cost ~40 ms before the next request).
  int8_t st = ELM_GETTING_MSG;
  for (int i = 0; i < ELM_PAYLOAD_LEN + 8; i++) {
    st = elm.get_response();
    if (st != ELM_GETTING_MSG || obdCap.available() <= 0) break;
  }
  if (st == ELM_GETTING_MSG) return;  // still waiting
  if (adapterTrouble(st)) return;
  if (extStep && extTransStep(st)) return;

  queryInFlight = false;
  Reading &r = rd[curPid];
  r.lastTryMs = millis();
  bool fromEcu = (curPid != P_VOLTS);   // volts come from the adapter, not the ECU

  float v = 0;
  int got;
  bool b4Check = (curPid == P_TRANS && extCheckActive() && !extTrans);   // 2003-04: B4, checked
  if (curPid == P_TRANS && extCheckActive()) {
    if (b4Check) {                                   // one candidate: the B4 reading itself
      extG[0] = (st == ELM_SUCCESS) ? decodeReply(SPEC[P_TRANS].fmt, SPEC[P_TRANS].hdr, SPEC[P_TRANS].nBytes, elm.payload, extP[0])
              : (st == ELM_NO_DATA) ? -1 : 0;
      extG[1] = 0;
    }
    extColdCheck();
  }
  if (curPid == P_TRANS && extCheckActive() && extLay == EXT_FAILED) {
    // The trans reading didn't read like the coolant on two cold starts: no number at
    // all rather than a wrong one. Still asked, so a later cold start can recover it.
    got = -2;
    rd[P_TRANS].unsupported = rd[P_TRANS2].unsupported = true;
    rd[P_TRANS].valid = rd[P_TRANS2].valid = false;
  } else if (curPid == P_TRANS && extTrans) {
    got = extGot > 0 ? 1 : extGot;
    v = extPan;
    // The converter temp comes in the same reply. Display only: no published
    // alarm limits for it, so it never alarms.
    bool tcOk = extGot == 2 && extTc >= SPEC[P_TRANS2].lo && extTc <= SPEC[P_TRANS2].hi;
    if (tcOk && extCheckActive() && rd[P_COOLANT].valid && (extPan > rd[P_COOLANT].value + EXT_CONF_OVER_C || extTc > rd[P_COOLANT].value + EXT_CONF_OVER_C + 15))
      tcOk = false;                                  // can't be real (see EXT_CONF_OVER_C)
    if (tcOk && extUnconfirmed())                  // TRANS?: both values must read like a trans
      tcOk = extUnconfPlausible(extPan, SPEC[P_TRANS].lo, SPEC[P_TRANS].hi, rd[P_COOLANT].valid, rd[P_COOLANT].value, TRANS_WARN_C) &&
             extUnconfPlausible(extTc, SPEC[P_TRANS2].lo, SPEC[P_TRANS2].hi, rd[P_COOLANT].valid, rd[P_COOLANT].value, TRANS_WARN_C);
    if (tcOk) {
      rd[P_TRANS2].value = extTc; rd[P_TRANS2].valid = true; rd[P_TRANS2].lastGoodMs = millis();
      rd[P_TRANS2].unsupported = false;
    } else if (extGot == 2) {
      rd[P_TRANS2].valid = false;                    // not believable: not shown
    } else if (extGot == 1) {
      rd[P_TRANS2].unsupported = true;               // reply too short to hold it
    }
  } else if (b4Check) {
    got = extG[0];
    v = extP[0];
  } else {
    got = (st == ELM_SUCCESS) ? decodeReply(SPEC[curPid].fmt, SPEC[curPid].hdr, SPEC[curPid].nBytes, elm.payload, v)
        : (st == ELM_NO_DATA) ? -1 : 0;
  }

  if (got == 1) {
    if (curPid == P_SPEED) v *= SPEED_CORRECTION;   // tire-size correction
    if (curPid == P_VOLTS) v += BATT_V_OFFSET;
    bool inRange = (v >= SPEC[curPid].lo && v <= SPEC[curPid].hi);
    // An out-of-range temperature is believed only when the next reply agrees;
    // until then the previous value (and any alarm) stays up, so a genuinely
    // hot trans stays red. Other readings out of range are always dropped.
    bool isTemp = (SPEC[curPid].fmt == F_TEMP || SPEC[curPid].fmt == F_TRANS);
    if (curPid == P_TRANS && extTrans) {
      extHdrMisses = 0; extNoAnsRun = 0;             // this ECU answers: keep it
      if (extHdr != extHdrSaved) { extHdrSaved = extHdr; prefs.putUChar("extHdr", extHdr); }
    }
    // Byte layout not confirmed yet (TRANS?): only a believable trans temp is shown, so a
    // wrong byte can't raise an alarm (or set the trip max) before the first cold start.
    bool impossible = (curPid == P_TRANS && extCheckActive() && rd[P_COOLANT].valid && v > rd[P_COOLANT].value + EXT_CONF_OVER_C);
    if (impossible || (curPid == P_TRANS && extUnconfirmed() &&
        !extUnconfPlausible(v, SPEC[P_TRANS].lo, SPEC[P_TRANS].hi, rd[P_COOLANT].valid, rd[P_COOLANT].value, TRANS_WARN_C))) {
      r.oddCount = 0;
      breakPairs(curPid);
      r.valid = rd[P_TRANS2].valid = false;          // nor does an older one stay up
      Serial.printf("TRANS? reading %.1f C not believable (coolant %.1f C): not shown\n", v, rd[P_COOLANT].value);
    } else if (inRange || (isTemp && ++r.oddCount >= 2)) {
      r.oddCount = inRange ? 0 : 2;
      acceptReading(curPid, v);
    } else {
      breakPairs(curPid);
    }
  } else {
    r.oddCount = 0;
    breakPairs(curPid);
    // NO DATA (or Toyota's "00" for trans) means "the truck doesn't have it",
    // but only while other readings are coming in. Timeouts and junk don't count,
    // and a quiet ECU (key off) never turns tiles into N/A.
    bool ecuTalking = ecuSeen && millis() - lastEcuOkMs < 5000;
    bool extTr = (curPid == P_TRANS && extTrans && got != -2);
    if (extTr && !extNoAns) extNoAnsRun = 0;
    if (extTr && extNoAns) {
      // This ECU gives no answer: after NO_DATA_LIMIT in a row ask the other one (every
      // time once trans is N/A, so the 30 s retries alternate). N/A once both have failed.
      if (fromEcu && ecuTalking && ++extNoAnsRun >= (r.unsupported ? 1 : NO_DATA_LIMIT)) {
        if (TOYOTA_EXT_AUTO_CHECK) extHop(); else extNoAnsRun = 0;
        if (extHdrMisses < 255) extHdrMisses++;
        if (extHdrMisses >= 2 || !TOYOTA_EXT_AUTO_CHECK) { r.unsupported = true; r.valid = false; }
      }
    } else if (got == -1 && fromEcu && ecuTalking && ++r.noData >= NO_DATA_LIMIT) {
      r.unsupported = true;
      r.valid = false;
      if (curPid == P_RPM) engineRunSince = 0;     // no RPM = engine not known to be running
    }
  }

  if (st == ELM_SUCCESS && !(curPid == P_TRANS && extTrans)) {   // 21D9 layouts vary by truck: not the adapter's fault
    if (got == 0) { if (adapterJunkRun < 255) adapterJunkRun++; }
    else adapterJunkRun = 0;
  }

  if (!fromEcu) return;
  if (got == 1) {
    adapterChecked = false;
    ecuSeen = true;
    lastEcuOkMs = millis();
    consecutiveFails = 0;
    heartbeatOn = !heartbeatOn;
  } else if (consecutiveFails < 255) {
    consecutiveFails++;
  }
}

// =====================================================================
//  Trouble codes
// =====================================================================
String decodeDtc(uint8_t a, uint8_t b) {
  const char sys[4] = { 'P', 'C', 'B', 'U' };
  char buf[6];
  snprintf(buf, sizeof(buf), "%c%01X%01X%02X", sys[(a >> 6) & 0x03], (a >> 4) & 0x03, a & 0x0F, b);
  return String(buf);
}

uint8_t hexByte(const String &s, int i) {
  return (uint8_t)strtoul(s.substring(i, i + 2).c_str(), nullptr, 16);
}

// Mode 03 / 07 replies on ISO 9141 come as frames "43 AA BB CC DD EE FF" (or "47 ..."
// for pending), 3 codes per frame. ELMduino strips spaces and line breaks, so frames
// arrive joined together but still byte-aligned.
// Returns true only for a real answer: at least one complete frame and no refusal
// ("7F 03 xx"). A frame of all zeros is a real "no codes"; junk, an empty reply or
// a cut-off frame is not, so it can never read as an all-clear.
// An ELM reply as bare hex digits, with the adapter's status words removed
String replyHex(const char *payload) {
  String raw = String(payload);
  raw.toUpperCase();
  raw.replace("SEARCHING...", "");
  raw.replace("BUSINIT:", "");
  raw.replace("...OK", "");
  String hex = "";
  for (unsigned i = 0; i < raw.length(); i++) {
    char ch = raw[i];
    if (isxdigit(ch)) hex += ch;
  }
  return hex;
}

// On CAN (ISO 15765) the reply is "43 NN" then NN codes, 2 bytes each, so the
// count byte must be skipped: "43 01 01 33" is P0133 and "43 00" is no codes. A
// reply from two ECUs is two such groups. can=false keeps the ISO 9141 frames above.
bool parseCodesCan(const String &hex, const char *frameId, String *out, int &count) {
  bool found = false;
  unsigned i = 0;
  while (i + 4 <= hex.length()) {
    if (hex.substring(i, i + 2) == frameId) {
      unsigned n = hexByte(hex, i + 2);
      i += 4;
      if (i + 4 * n > hex.length()) return false;   // cut off: not a whole answer
      found = true;
      for (unsigned k = 0; k < n; k++, i += 4) {
        uint8_t a = hexByte(hex, i), b = hexByte(hex, i + 2);
        if ((a | b) == 0) continue;
        String code = decodeDtc(a, b);
        bool dup = false;
        for (int d = 0; d < count; d++) if (out[d] == code) dup = true;
        if (!dup && count < MAX_CODES) out[count++] = code;
      }
    } else {
      i += 2;
    }
  }
  return found;
}

bool parseCodes(const char *payload, const char *frameId, String *out, int &count, bool can = false) {
  String hex = replyHex(payload);
  count = 0;
  if (hex.substring(0, 2) == "7F") return false; // negative response: the ECU refused
  if (can) return parseCodesCan(hex, frameId, out, count);
  bool frames = false;
  unsigned i = 0;
  while (i + 2 <= hex.length()) {
    if (hex.substring(i, i + 2) == frameId) {
      i += 2;
      unsigned left = hex.length() - i;          // a full frame is 3 codes = 12 digits;
      if (left < 12 && (left < 4 || left % 4)) return false;   // allow whole codes, not a cut-off one
      frames = true;
      for (int k = 0; k < 3 && i + 4 <= hex.length(); k++, i += 4) {
        uint8_t a = hexByte(hex, i), b = hexByte(hex, i + 2);
        if ((a | b) == 0) continue;            // padding
        String code = decodeDtc(a, b);
        bool dup = false;
        for (int d = 0; d < count; d++) if (out[d] == code) dup = true;
        if (!dup && count < MAX_CODES) out[count++] = code;
      }
    } else {
      i += 2;
    }
  }
  return frames;
}

// Did the ECU confirm a mode 04 clear? It answers "44"; a refusal is "7F 04 xx".
bool clearConfirmed(const char *payload) {
  return replyHex(payload).substring(0, 2) == "44";
}

// Sends mode 03 or 07 and fills the list. Returns false unless the ECU gave a
// real answer; on false the list is left as it was.
bool readCodeList(const char *mode, const char *frameId, String *out, int &count) {
  esp_task_wdt_reset();
  if (elm.sendCommand_Blocking(mode) != ELM_SUCCESS) return false;
  String reply = String(elm.payload);
  if (!protoKnown) doProtoCheck();         // CAN and K-line code replies differ; the
                                           // ECU just answered, so the adapter knows which
  String tmp[MAX_CODES];
  int n = 0;
  if (!parseCodes(reply.c_str(), frameId, tmp, n, canProto)) return false;
  for (int i = 0; i < n; i++) out[i] = tmp[i];
  count = n;
  return true;
}

void showCodes() { if (page == PAGE_CODES) drawCodesPage(); }

void doReadCodes() {
  codesMsg = "Reading...";
  showCodes();
  bool okStored  = readCodeList("03", "43", dtcCodes, dtcCount);
  bool okPending = readCodeList("07", "47", pendCodes, pendCount);
  if (!okStored)  dtcCount = -1;         // shown as "not read" rather than an old list
  if (!okPending) pendCount = -1;
  ff.valid = false;
  if (okStored && dtcCount > 0) readFreezeFrame();
  bool any = (okStored && dtcCount > 0) || (okPending && pendCount > 0);
  if (!okStored && !okPending)  codesMsg = "No answer. Key ON? Try again.";
  else if (okStored && okPending) codesMsg = any ? "Look codes up before clearing."
                                                 : "ECU reports no stored or pending codes.";
  else if (okStored)            codesMsg = any ? "Look codes up first. Pending: no answer."
                                               : "No stored codes. Pending: no answer.";
  else                          codesMsg = "Stored codes: no answer. Try again.";
  showCodes();
  if (okStored || okPending) tripNoteCodes();
}

// Background check for pending codes, so they show up before the check-engine light.
// A failed check leaves the last known list alone.
void doAutoPending() {
  bool okPending = readCodeList("07", "47", pendCodes, pendCount);
  bool okStored  = readCodeList("03", "43", dtcCodes, dtcCount);   // for the TRIP page
  if (okPending || okStored) { showCodes(); tripNoteCodes(); }
}

void doClearCodes() {
  codesMsg = "Clearing...";
  showCodes();
  esp_task_wdt_reset();
  int8_t s = elm.sendCommand_Blocking("04");
  if (s == ELM_SUCCESS && clearConfirmed(elm.payload)) {
    dtcCount = 0;
    pendCount = 0;                       // mode 04 clears pending codes too
    ff.valid = false;                    // and the freeze frame
    codesMsg = "Codes cleared. Monitors reset - drive to re-ready.";
    beep(1500, 120);
  } else if (s == ELM_SUCCESS) {
    codesMsg = "Truck refused. Engine off, key ON, retry.";
  } else {
    codesMsg = "No confirmation. Tap READ to check.";
  }
  showCodes();
}

// =====================================================================
//  Heartbeat + oil reminder
// =====================================================================
// Small dot left of the status text. It flips colour on every fresh reading,
// so if it stops blinking the dash (or the link) has frozen.
void drawHeartbeat() {
  if (heartbeatOn == shownHeartbeat) return;
  gfx->fillCircle(hbX, HEADER_BASE - 6, 3, heartbeatOn ? C_OK : C_EDGE);
  shownHeartbeat = heartbeatOn;
}

long odoKm()     { return (long)(odoM / 1000.0); }
bool oilKnown()  { return odoKnown && oilAtM != UNSET; }
long oilLeftKm() { return (long)(oilAtM / 1000) + OIL_INTERVAL_KM - odoKm(); }

// -1 not set up, 0 fine, 1 due soon, 2 overdue
int oilLevel() {
  if (!oilKnown()) return -1;
  long left = oilLeftKm();
  if (left <= 0) return 2;
  if (left <= OIL_WARN_KM) return 1;
  return 0;
}

// A distance in the display unit, e.g. "12,345 km" or "7,671 mi"
String fmtDist(long units) {
  String s = String(units);
  for (int i = (int)s.length() - 3; i > 0; i -= 3) s = s.substring(0, i) + "," + s.substring(i);
  return s + " " + distUnit();
}
long odoUnits()        { return metresToUnits(odoM, unitMi); }
double unitMetres()    { return unitMi ? 1609.344 : 1000.0; }

// Header badge for maintenance items that need attention. If several are
// active they take turns, 3 s each.
void drawMaintBadge() {
  // Checked 4 times a second (it builds text), or at once after a header redraw
  static uint32_t lastCheckMs = 0;
  if (shownBadge != "-" && millis() - lastCheckMs < 250) return;
  lastCheckMs = millis();
  String items[8];
  uint16_t cols[8];
  int n = 0;
  int lvl = oilLevel();
  if (lvl == 2)      { items[n] = "OIL DUE"; cols[n++] = C_CRIT; }
  else if (lvl == 1) { items[n] = "OIL " + String(kmToUnits(oilLeftKm(), unitMi)) + (unitMi ? " MI" : " KM"); cols[n++] = C_WARN; }
  if (thermo == TH_CHECK)                  { items[n] = "THERMOSTAT?"; cols[n++] = C_WARN; }
  if (TRANS_SOURCE != TRANS_NONE && heatSec / 60 >= TRANS_HEAT_LIMIT_MIN) { items[n] = "TRANS FLUID"; cols[n++] = C_WARN; }
  if (ftFlag[0] || ftFlag[1])               { items[n] = "FUEL TRIM";   cols[n++] = C_WARN; }
  if (pendCount > 0)                        { items[n] = "PENDING CODE"; cols[n++] = C_WARN; }
  if (keyOnV != NO_TEMP && keyOnV < BATT_WEAK_V) { items[n] = "BATTERY WEAK"; cols[n++] = C_WARN; }
  if (extCheckActive() && extLay == EXT_FAILED) { items[n] = "TRANS CHECK"; cols[n++] = C_WARN; }   // n stays <= 8: OIL is one item
  if (rd[P_TRANS].valid && minsToHot >= 0 && minsToHot <= 5) {
    items[n] = "TRANS " + String((int)roundf(cToDisplay(hotTarget))) + " ~" + String((int)ceilf(minsToHot)) + "MIN";
    cols[n++] = C_WARN;
  }

  String s = "";
  uint16_t c = C_DIM;
  if (n) { int i = (millis() / 3000) % n; s = items[i]; c = cols[i]; }
  if (s == shownBadge) return;
  // Between the name and the status; drawn off-screen first, so no flicker
  if (cvBegin(badgeX, 2, max(1, hbX - 8 - badgeX), HEADER_H - 3, C_BG)) {
    cvText(FONT_SMALL, s.c_str(), badgeX, HEADER_BASE, c, 1);
    cvPush();
  }
  shownBadge = s;
}

// --- Saved values (ESP32 flash via Preferences; survives power-off) ---
void loadMaint() {
  prefs.begin("dash", false);
  uint32_t o = prefs.getUInt("odoM", UNSET);
  if (o != UNSET) { odoM = o; odoKnown = true; savedOdoM = o; }
  oilAtM = prefs.getUInt("oilAtM", UNSET);
  heatSec = savedHeatSec = prefs.getUInt("heatS", 0);
  dimMode = (DimMode)constrain(prefs.getUChar("dimMode", DIM_AUTO), 0, 2);
  ledMode = (LedMode)constrain(prefs.getUChar("ledMode", LED_STATUS), 0, 2);
  unitF  = prefs.getBool("unitF", USE_FAHRENHEIT);    // first power-on: the build's defaults
  unitMi = prefs.getBool("unitMi", USE_MPH);
  uint32_t pm[3];
  bool pmOk = sbExists(prefs, sbPidMask) ? sbLoad(prefs, sbPidMask, pm, sizeof pm) == (int)sizeof pm
            : prefs.getBytesLength("pidMask") == sizeof pm && prefs.getBytes("pidMask", pm, sizeof pm) == sizeof pm;
  if (pmOk) { memcpy(pidMask, pm, sizeof pm); scanned = true; }
  int thLen = -1;
  if (THERMO_OK_MAX_C > THERMO_OK_C) {
    if (sbExists(prefs, sbThermo)) thLen = sbLoad(prefs, sbThermo, thSamples, sizeof thSamples);
    else if (prefs.getBytesLength("thS") > 0 && prefs.getBytesLength("thS") <= THERMO_LEARN_TRIPS)
      thLen = (int)prefs.getBytes("thS", thSamples, sizeof thSamples);
  }
  if (thLen > 0 && thLen <= THERMO_LEARN_TRIPS) {
    thCount = (uint8_t)thLen;
    uint8_t good = 0;                              // drop anything a sane trip couldn't give
    for (uint8_t i = 0; i < thCount; i++) if (thermoGoodSample(thSamples[i], THERMO_OK_C)) thSamples[good++] = thSamples[i];
    thCount = good;
    thOkC = thermoThreshold(thSamples, thCount, THERMO_LEARN_TRIPS, THERMO_OK_C, THERMO_OK_MAX_C, THERMO_LEARN_MARGIN);
  }
  if (TOYOTA_EXT_AUTO_CHECK && TRANS_SOURCE == TRANS_TOYOTA_EXT) {
    extHdr = extHdrSaved = prefs.getUChar("extHdr", 0) & 1;
    extLaySlot[0] = extSanitize(prefs.getUChar("extLay", EXT_UNCHECKED));
    extMissSlot[0] = prefs.getUChar("extMiss", 0);
    extLaySlot[1] = extSanitize(prefs.getUChar("extLay1", EXT_UNCHECKED));
    extMissSlot[1] = prefs.getUChar("extMiss1", 0);
    extLay = extLaySlot[extHdr]; extMisses = extMissSlot[extHdr];
  } else {
    extHdr = extHdrSaved = 0;                      // check off: 7E0 only (no unchecked ECU switch)
    extLay = EXT_L0;                               // and always the configured bytes
  }
  loadTripSum();
}

void saveOdo() {
  if (!odoKnown) return;
  savedOdoM = (uint32_t)odoM;
  prefs.putUInt("odoM", savedOdoM);
}

// Saved as whole metres, rounded (a typed mile isn't a whole number of metres)
void setOdoM(double m)   { odoM = round(m); odoKnown = true; saveOdo(); }
void setOilAtM(double m) { oilAtM = (uint32_t)lround(m); prefs.putUInt("oilAtM", oilAtM); }

// Distance from two back-to-back speed readings: average speed x time between them.
// Gaps over 5 s (reading codes, link dropped) are skipped, so the count errs low.
// Also counts this trip's driving time (both readings above 20 km/h) for the thermostat check.
void addDistance(float kph) {
  uint32_t now = millis();
  if (lastSpeedMs && now - lastSpeedMs <= 5000) {
    uint32_t dt = now - lastSpeedMs;
    if (odoKnown) odoM += (kph + lastSpeedKph) / 2.0 * dt / 3600.0;   // km/h * ms / 3600 = m
    tripDistM += (kph + lastSpeedKph) / 2.0 * dt / 3600.0;
    if (kph > 20 && lastSpeedKph > 20) { driveMs += dt; checkThermostatDeadline(); }
  }
  lastSpeedMs = now;
  lastSpeedKph = kph;
}

// Fuel used = MAF over time, from two back-to-back MAF readings (gaps over 10 s are
// skipped). Distance for the trip average is counted over exactly the same stretches,
// so the two always match. Instant economy needs a fresh speed of at least 5 km/h.
void addFuel(float mafGs) {
  uint32_t now = millis();
  bool speedFresh = rd[P_SPEED].valid && now - rd[P_SPEED].lastGoodMs <= 5000;
  if (lastMafMs && now - lastMafMs <= 10000 && speedFresh) {
    double h = (now - lastMafMs) / 3600000.0;
    tripFuelL += fuelRateLph((mafGs + lastMafGs) / 2) * h;
    tripEconM += rd[P_SPEED].value * 1000.0 * h;
    if (tripEconM >= 500) {                           // 0.5 km before the average means much
      rd[P_TRIPECON].value = tripFuelL / (tripEconM / 1000.0) * 100.0;
      rd[P_TRIPECON].valid = true;
      rd[P_TRIPECON].lastGoodMs = now;
    }
  }
  lastMafMs = now;
  lastMafGs = mafGs;
  if (speedFresh && rd[P_SPEED].value >= 5) {
    rd[P_ECON].value = lPer100(fuelRateLph(mafGs), rd[P_SPEED].value);
    rd[P_ECON].valid = true;
    rd[P_ECON].lastGoodMs = now;
  } else {
    rd[P_ECON].valid = false;                         // stopped or crawling: "--"
  }
}

// Trans heat: time between two back-to-back readings that are both >= TRANS_HOT_C.
// Gaps over 10 s are skipped.
void addTransHeat(float v) {
  uint32_t now = millis();
  if (lastTransMs && now - lastTransMs <= 10000 && v >= TRANS_HOT_C && lastTransC >= TRANS_HOT_C) {
    heatMsPending += now - lastTransMs;
    heatSec += heatMsPending / 1000;
    heatMsPending %= 1000;
  }
  lastTransMs = now;
  lastTransC = v;
}

void saveHeat() { savedHeatSec = heatSec; prefs.putUInt("heatS", heatSec); }

// Thermostat: this trip's max coolant, with the same two-in-a-row guard as trans max
void updateCoolantTrip(float v) {
  if (prevCoolant != NO_TEMP) {
    float c = min(v, prevCoolant);
    if (c > tripMaxCoolant) tripMaxCoolant = c;
    if (c > tripCur.maxCoolant) { tripCur.maxCoolant = c; tripDirty = true; }
  }
  prevCoolant = v;
  if (thermo == TH_PENDING && tripMaxCoolant >= thOkC) thermo = TH_OK;
}

// Fuel trim watch: positive = ECU adding fuel (running lean), negative = taking it
// away (running rich). Flags a bank after 3 out-of-range readings in a row, warm only.
void checkFuelTrim(int bank, float v) {
  if (!engineWarm()) return;
  ftSeen[bank] = true;
  if (fabsf(v) >= FT_WARN_PCT) {
    if (++ftOut[bank] >= 3 && !ftFlag[bank]) { ftFlag[bank] = true; ftFlagVal[bank] = v; }
  } else {
    ftOut[bank] = 0;
  }
}

// After THERMO_DRIVE_MIN of driving the verdict is fixed for the rest of the trip
// No coolant reading at all this trip means no verdict, not a false CHECK.
void checkThermostatDeadline() {
  if (thermo == TH_PENDING && driveMs >= THERMO_DRIVE_MIN * 60000UL && tripMaxCoolant != NO_TEMP)
    thermo = (tripMaxCoolant >= thOkC) ? TH_OK : TH_CHECK;
  thermoLearnTrip();
}

// One learning sample per trip, taken at the same point the verdict is fixed: the max
// coolant after THERMO_DRIVE_MIN of driving, if it passed the manual's threshold.
// Once THERMO_LEARN_TRIPS are in, the learned threshold is fixed (until SCAN TRUCK).
void thermoLearnTrip() {
  if (THERMO_OK_MAX_C <= THERMO_OK_C || thSampled || thCount >= THERMO_LEARN_TRIPS) return;
  if (driveMs < THERMO_DRIVE_MIN * 60000UL || tripMaxCoolant == NO_TEMP) return;
  thSampled = true;
  if (!thermoGoodSample(tripMaxCoolant, THERMO_OK_C)) return;
  thSamples[thCount++] = (uint8_t)lroundf(tripMaxCoolant);
  sbSave(prefs, sbThermo, thSamples, thCount);
  thOkC = thermoThreshold(thSamples, thCount, THERMO_LEARN_TRIPS, THERMO_OK_C, THERMO_OK_MAX_C, THERMO_LEARN_MARGIN);
  Serial.printf("Thermostat sample %d/%d: %d C -> threshold %.0f C\n", thCount, THERMO_LEARN_TRIPS, thSamples[thCount - 1], thOkC);
}

// Forget the learned threshold (SCAN TRUCK on an already-scanned dash: maybe another truck)
void resetThermoLearn() {
  thCount = 0;
  thOkC = THERMO_OK_C;
  sbRemove(prefs, sbThermo);
  if (prefs.isKey("thS")) prefs.remove("thS");
}

// Save odometer every 500 m and heat every 60 s while driving. Keying off
// mid-drive loses at most that much.
bool stopSaved = false;            // this stop's save is done (cleared when moving again)

// Saves at most once per stop (plus every 500 m and every minute of heat), so
// stop-and-go traffic with hot fluid doesn't write flash every second.
void maybeSaveMaint() {
  bool stopped = rd[P_SPEED].valid && rd[P_SPEED].value < 1;
  if (!stopped) stopSaved = false;
  // Battery low or jumping (cranking, a flat battery): wait. Nothing is lost; the
  // unsaved distance, heat and this stop's save go through at the next steady reading.
  if (!supply.steady(millis())) { if (!supplyHeld && supplyHolds < 0xFFFF) supplyHolds++; supplyHeld = true; return; }
  supplyHeld = false;
  if (tripSaveWaiting) tripSaveNow();
  bool newStop = stopped && !stopSaved;
  if (newStop) stopSaved = true;
  if (odoKnown) {
    double unsaved = odoM - savedOdoM;
    if (unsaved >= 500 || (newStop && unsaved >= 10)) saveOdo();
  }
  if (heatSec - savedHeatSec >= 60 || (newStop && heatSec != savedHeatSec)) saveHeat();
  if (newStop) tripSave();
}

// ---------------------------------------------------------------------
//  Trip summary
// ---------------------------------------------------------------------
void tripClear(TripSum &t) {
  memset(&t, 0, sizeof(t));
  t.ver = TRIP_SUM_VER;
  t.maxCoolant = t.maxTrans = NO_TEMP;
}

// Worth keeping as "last trip": it was driven, or something went off
bool tripWorthKeeping(const TripSum &t) {
  return t.driveSec >= 60 || t.distM >= 500 || t.warnCount > 0 || t.codeCount > 0;
}

// A saved record from flash: the checked record if one was ever saved (newest good
// copy), else 1.0.0's key; right size and version, temps that make sense
bool tripLoad(SavedBlock &b, const char *oldKey, TripSum &t) {
  bool ok = sbExists(prefs, b) ? sbLoad(prefs, b, &t, sizeof t) == (int)sizeof t
          : prefs.getBytesLength(oldKey) == sizeof t && prefs.getBytes(oldKey, &t, sizeof t) == sizeof t;
  if (!ok || t.ver != TRIP_SUM_VER) return false;
  if (!isfinite(t.maxCoolant) || t.maxCoolant < -60 || t.maxCoolant > 200) t.maxCoolant = NO_TEMP;
  if (!isfinite(t.maxTrans)   || t.maxTrans   < -60 || t.maxTrans   > 200) t.maxTrans   = NO_TEMP;
  t.firstCode[sizeof(t.firstCode) - 1] = 0;
  return true;
}

void tripStart() {
  tripClear(tripCur);
  tripDriveBaseMs = driveMs;
  tripDistM = 0;
  tripDirty = false;
  for (int i = 0; i < 3; i++) tripLvl[i] = 0;
  tripTrimBase = ftFlag[0] || ftFlag[1];   // latched per power-on: count it only if it's new
}

// Power-on: the trip that was running when power went becomes the last trip
void loadTripSum() {
  TripSum t;
  tripLastValid = tripLoad(sbTripLast, "trL", tripLast);
  if (tripLoad(sbTripCur, "trC", t) && tripWorthKeeping(t)) {
    tripLast = t;
    tripLastValid = true;
    sbSave(prefs, sbTripLast, &tripLast, sizeof(TripSum));
  }
  sbRemove(prefs, sbTripCur);
  if (prefs.isKey("trC")) prefs.remove("trC");
  tripStart();
}

void tripRefresh() {
  uint32_t ds = (driveMs - tripDriveBaseMs) / 1000;
  uint32_t dm = (uint32_t)tripDistM;
  if (ds != tripCur.driveSec || dm != tripCur.distM) { tripCur.driveSec = ds; tripCur.distM = dm; tripDirty = true; }
  if ((ftFlag[0] || ftFlag[1]) && !tripTrimBase && !(tripCur.warnMask & TW_TRIM)) {
    tripCur.warnMask |= TW_TRIM;
    if (tripCur.warnCount < 255) tripCur.warnCount++;
    tripDirty = true;
  }
}

// Saved now: a new kind of warning, or codes found (rare, and worth keeping).
// Battery low or jumping: saved at the next steady reading instead (maybeSaveMaint).
void tripSaveNow() {
  tripRefresh();
  if (!supply.steady(millis())) { tripSaveWaiting = true; return; }
  tripSaveWaiting = false;
  sbSave(prefs, sbTripCur, &tripCur, sizeof(TripSum));
  tripDirty = false;
  tripSavedMs = millis();
}

// Routine save at a stop: at most every TRIP_SAVE_MIN_S, so stop-and-go traffic
// doesn't write flash at every stop. A power cut loses at most that much driving.
const uint32_t TRIP_SAVE_MIN_S = 120;
void tripSave() {
  tripRefresh();
  if (!tripDirty || (tripSavedMs && millis() - tripSavedMs < TRIP_SAVE_MIN_S * 1000UL)) return;
  tripSaveNow();
}

// Key off after driving: this trip is done, the next key-on starts a new one
void tripEnd() {
  tripRefresh();
  if (tripWorthKeeping(tripCur)) {
    tripLast = tripCur;
    tripLastValid = true;
    sbSave(prefs, sbTripLast, &tripLast, sizeof(TripSum));   // key off: saved whatever the battery reads (two copies cover a cut)
  }
  sbRemove(prefs, sbTripCur);
  tripSaveWaiting = false;
  tripStart();
  if (page == PAGE_TRIP) drawPage(true);
}

void tripTick(bool quiet) {
  if (quiet && !tripWasQuiet && tripWorthKeeping(tripCur)) tripEnd();
  tripWasQuiet = quiet;
}

// A new kind of warning (or one turning critical) is saved straight away, so it
// isn't lost if the power goes; repeats of one already seen wait for the next save.
void tripNoteAlarm(int i, int lvl, uint8_t warnBit, uint8_t critBit) {
  uint8_t was = tripCur.warnMask;
  if (lvl > 0 && tripLvl[i] == 0) {
    if (tripCur.warnCount < 255) tripCur.warnCount++;
    tripCur.warnMask |= warnBit;
    tripDirty = true;
  }
  if (lvl >= 2) tripCur.warnMask |= critBit;
  tripLvl[i] = lvl;
  if (tripCur.warnMask != was) tripSaveNow();
}

// Codes seen: stored and pending together, each code once (a code is often in both)
void tripNoteCodes() {
  int n = max(dtcCount, 0);
  for (int i = 0; i < pendCount; i++) {
    bool dup = false;
    for (int j = 0; j < dtcCount && !dup; j++) dup = (pendCodes[i] == dtcCodes[j]);
    if (!dup) n++;
  }
  bool change = !(tripCur.warnMask & TW_CODES_READ);
  tripCur.warnMask |= TW_CODES_READ;
  if (n > tripCur.codeCount) {
    tripCur.codeCount = (uint8_t)min(n, 255);
    String c = (dtcCount > 0) ? dtcCodes[0] : pendCodes[0];
    strncpy(tripCur.firstCode, c.c_str(), sizeof(tripCur.firstCode) - 1);
    tripCur.firstCode[sizeof(tripCur.firstCode) - 1] = 0;
    change = true;
  }
  if (change) tripSaveNow();
}

String tripTimeText(const TripSum &t) {
  uint32_t m = (t.driveSec + 30) / 60;
  if (m < 60) return String(m) + " min";
  if (m >= 100 * 60) return "99h+";                // keeps the column width
  char b[12];
  snprintf(b, sizeof(b), "%luh %02lum", (unsigned long)(m / 60), (unsigned long)(m % 60));
  return String(b);
}

String tripDistText(const TripSum &t) {
  double u = t.distM / unitMetres();
  return String(u, u < 100 ? 1 : 0) + (unitMi ? " mi" : " km");
}

String tripTempText(float c) {
  if (c == NO_TEMP) return "--";
  return String((int)roundf(cToDisplay(c))) + " " + tempUnit();
}

String tripWarnText(const TripSum &t, uint16_t &c) {
  if (t.warnCount == 0) { c = C_OK; return "none"; }
  c = (t.warnMask & (TW_TRANS_CRIT | TW_COOLANT_CRIT)) ? C_CRIT : C_WARN;
  return String(t.warnCount);
}

String tripCodeText(const TripSum &t, uint16_t &c) {
  if (!(t.warnMask & TW_CODES_READ)) { c = C_DIM; return "--"; }
  if (t.codeCount == 0) { c = C_OK; return "none"; }
  c = C_WARN;
  String s = String(t.firstCode);
  if (t.codeCount > 1) s += "+" + String(min(t.codeCount - 1, 9));   // "P0420+2"
  return s;
}

// "TRANS HOT, ENGINE CRIT, LOW VOLTS" for the footer (CRIT = it reached the red limit)
String tripWhatText(const TripSum &t) {
  if (t.warnCount == 0) return "no warnings";
  String s;
  if (t.warnMask & TW_TRANS)   s += String(s.length() ? ", " : "") + ((t.warnMask & TW_TRANS_CRIT) ? "TRANS CRIT" : "TRANS HOT");
  if (t.warnMask & TW_COOLANT) s += String(s.length() ? ", " : "") + ((t.warnMask & TW_COOLANT_CRIT) ? "ENGINE CRIT" : "ENGINE HOT");
  if (t.warnMask & TW_VOLTS)   s += String(s.length() ? ", " : "") + "LOW VOLTS";
  if (t.warnMask & TW_TRIM)    s += String(s.length() ? ", " : "") + "FUEL TRIM";
  return s;
}

const int TRIP_COL_R[2] = { 214, 312 };   // right edges of the THIS / LAST columns

void tripCell(int col, int y, const String &v, uint16_t c) {
  gfx->setTextSize(2);
  gfx->setTextColor(c, C_BG);
  gfx->setCursor(TRIP_COL_R[col] - textW(v, 2), y);
  gfx->print(v);
}

void tripFooter(int y, const String &s, uint16_t c) {
  gfx->setTextSize(1);
  gfx->setTextColor(c, C_BG);
  gfx->setCursor(8, y);
  gfx->print(s.substring(0, 52));                 // 52 x 6 px fits inside the 8 px margins
}

void drawTripPage(bool force) {
  static uint32_t lastCheckMs = 0;
  if (!force && millis() - lastCheckMs < 500) return;
  lastCheckMs = millis();
  tripRefresh();

  const TripSum *t[2] = { &tripCur, tripLastValid ? &tripLast : nullptr };
  String v[2][6];
  uint16_t wc[2] = { C_DIM, C_DIM }, cc[2] = { C_DIM, C_DIM };
  for (int k = 0; k < 2; k++) {
    if (!t[k]) { for (int r = 0; r < 6; r++) v[k][r] = "--"; continue; }
    v[k][0] = tripTimeText(*t[k]);
    v[k][1] = tripDistText(*t[k]);
    v[k][2] = tripTempText(t[k]->maxCoolant);
    v[k][3] = (TRANS_SOURCE == TRANS_NONE) ? String("N/A") : tripTempText(t[k]->maxTrans);
    v[k][4] = tripWarnText(*t[k], wc[k]);
    v[k][5] = tripCodeText(*t[k], cc[k]);
  }
  String what0 = tripWhatText(tripCur);
  String what1 = tripLastValid ? tripWhatText(tripLast) : String("none saved yet");

  String sig = String(unitF) + String(unitMi) + what0 + what1;
  for (int k = 0; k < 2; k++) for (int r = 0; r < 6; r++) sig += "|" + v[k][r];
  if (!force && sig == shownTripSig) return;
  shownTripSig = sig;

  int top = HEADER_H + 4, bottom = SCREEN_H - NAV_H - 4;
  gfx->fillRect(0, top, SCREEN_W, bottom - top, C_BG);
  gfx->setTextSize(1);
  gfx->setTextColor(C_DIM, C_BG);
  gfx->setCursor(TRIP_COL_R[0] - textW("THIS TRIP", 1), top + 2);
  gfx->print("THIS TRIP");
  gfx->setCursor(TRIP_COL_R[1] - textW("LAST TRIP", 1), top + 2);
  gfx->print("LAST TRIP");

  const char *labels[6] = { "DRIVE TIME", "DISTANCE", "ENGINE MAX", "TRANS MAX", "WARNINGS", "CODES" };
  for (int r = 0; r < 6; r++) {
    int y = top + 14 + r * 20;
    gfx->setTextSize(1);
    gfx->setTextColor(C_DIM, C_BG);
    gfx->setCursor(8, y + 4);
    gfx->print(labels[r]);
    for (int k = 0; k < 2; k++) {
      uint16_t c = (r == 4) ? wc[k] : (r == 5) ? cc[k] : (t[k] ? C_TEXT : C_DIM);
      tripCell(k, y, v[k][r], c);
    }
  }
  int fy = top + 14 + 6 * 20 + 4;
  tripFooter(fy,      "This: " + what0, tripCur.warnCount ? C_WARN : C_DIM);
  tripFooter(fy + 12, "Last: " + what1, (tripLastValid && tripLast.warnCount) ? C_WARN : C_DIM);
}

// --- MAINT page ---
const int MB_H = 36;
const int MB_N = 4;   // SET ODOMETER, SET LAST OIL, OIL CHANGED, ATF CHANGED
void maintButtons(int &by, int &bw) {
  by = SCREEN_H - NAV_H - 4 - MB_H;
  bw = (SCREEN_W - 4 * (MB_N + 1)) / MB_N;
}

void maintRow(int y, const String &label, const String &val, uint16_t vc) {
  gfx->setTextSize(1);
  gfx->setTextColor(C_DIM, C_BG);
  gfx->setCursor(8, y + 4);
  gfx->print(label);
  gfx->setTextSize(2);
  gfx->setTextColor(vc, C_BG);
  gfx->setCursor(SCREEN_W - 8 - textW(val, 2), y);
  gfx->print(val);
}

String oilText(uint16_t &c) {
  int lvl = oilLevel();
  if (lvl < 0)  { c = C_DIM; return odoKnown ? "set last oil" : "set odometer"; }
  if (lvl == 2) { c = C_CRIT; return "overdue " + fmtDist(kmToUnits(-oilLeftKm(), unitMi)); }
  c = lvl ? C_WARN : C_OK;
  return "due in " + fmtDist(kmToUnits(oilLeftKm(), unitMi));
}

String heatText(uint16_t &c) {
  if (TRANS_SOURCE == TRANS_NONE) { c = C_DIM; return "no trans temp"; }
  long m = heatSec / 60;
  c = (m >= TRANS_HEAT_LIMIT_MIN) ? C_WARN : C_TEXT;
  return String(m) + " / " + String(TRANS_HEAT_LIMIT_MIN) + " min";
}

String trimText(uint16_t &c) {
  if (ftFlag[0] || ftFlag[1]) {
    c = C_WARN;
    String t = "CHECK";
    for (int b = 0; b < 2; b++)
      if (ftFlag[b]) t += " B" + String(b + 1) + (ftFlagVal[b] > 0 ? "+" : "") + String((int)roundf(ftFlagVal[b]));
    return t + "%";
  }
  c = C_TEXT;
  if (!engineWarm()) return "after warm-up";
  if (!onTruck(P_LTFT1) && !onTruck(P_LTFT2)) return "not reported";
  if (!ftSeen[0] && !ftSeen[1]) return "reading...";
  c = C_OK;
  return "OK";
}

String thermoText(uint16_t &c) {
  String t = (tripMaxCoolant == NO_TEMP) ? String("--")
                                         : String((int)roundf(cToDisplay(tripMaxCoolant)));
  t += String(" ") + tempUnit();
  if (thermo == TH_OK)    { c = C_OK;   return "OK (" + t + ")"; }
  if (thermo == TH_CHECK) { c = C_WARN; return "CHECK (" + t + ")"; }
  c = C_TEXT;
  if (driveMs == 0) return "drive to check";
  if (driveMs >= THERMO_DRIVE_MIN * 60000UL) return "no coolant data";
  return "warming " + String(driveMs / 60000) + "/" + String(THERMO_DRIVE_MIN) + " min";
}

// Keypad: two rows of five digits, then DEL / CANCEL / OK
const char *KP_KEYS[13] = { "1","2","3","4","5","6","7","8","9","0","DEL","CANCEL","OK" };

void keyRect(int k, int &x, int &y, int &w, int &h) {
  h = 36;
  if (k < 10) { w = (SCREEN_W - 24) / 5; x = 4 + (k % 5) * (w + 4); y = 76 + (k / 5) * 40; }
  else        { w = (SCREEN_W - 16) / 3; x = 4 + (k - 10) * (w + 4); y = 156; }
}

void drawKeypadEntry() {
  gfx->fillRect(0, 40, SCREEN_W, 32, C_BG);
  String s = kpEntry.length() ? fmtDist(kpEntry.toInt()) : String("_ ") + distUnit();
  drawCentered(s, SCREEN_W / 2, 44, 3, C_TEXT, C_BG);
}

void drawKeypad() {
  int top = HEADER_H + 4, bottom = SCREEN_H - NAV_H - 4;
  gfx->fillRect(0, top, SCREEN_W, bottom - top, C_BG);
  drawCentered(String(keypad == KP_ODO ? "Enter the odometer reading (" : "Odometer at the last oil change (")
                 + (unitMi ? "miles)" : "km)"),
               SCREEN_W / 2, top + 4, 1, C_DIM, C_BG);
  drawKeypadEntry();
  for (int k = 0; k < 13; k++) {
    int x, y, w, h;
    keyRect(k, x, y, w, h);
    uint16_t bg = (k == 12) ? C_NAV_ON : C_NAV;
    gfx->fillRoundRect(x, y, w, h, BUTTON_RADIUS, bg);
    drawCentered(KP_KEYS[k], x + w / 2, y + 11, 2, C_TEXT, bg);
  }
}

void drawMaintPage(bool force) {
  if (keypad != KP_NONE) { if (force) drawKeypad(); return; }
  static uint32_t lastCheckMs = 0;
  if (!force && millis() - lastCheckMs < 250) return;   // values change slowly
  lastCheckMs = millis();

  uint16_t oc, hc, tc, fc;
  String odoS  = odoKnown ? fmtDist(odoUnits()) : String("not set");
  String lastS = (oilAtM != UNSET) ? fmtDist(metresToUnits(oilAtM, unitMi)) : String("not set");
  String oilS  = oilText(oc), heatS = heatText(hc), thS = thermoText(tc), ftS = trimText(fc);

  // Redraw only when something shown has changed
  String sig = odoS + "|" + lastS + "|" + oilS + "|" + heatS + "|" + thS + "|" + ftS + "|" + maintMsg + "|" + String(armed);
  if (!force && sig == shownMaintSig) return;
  shownMaintSig = sig;

  int top = HEADER_H + 4, bottom = SCREEN_H - NAV_H - 4;
  gfx->fillRect(0, top, SCREEN_W, bottom - top, C_BG);

  String heatLabel = "TRANS >" + String((int)roundf(cToDisplay(TRANS_HOT_C))) + " " + tempUnit();
  maintRow(top + 4,   "ODOMETER (EST.)", odoS,  C_TEXT);
  maintRow(top + 25,  "LAST OIL CHANGE", lastS, C_TEXT);
  maintRow(top + 46,  "OIL",             oilS,  oc);
  maintRow(top + 67,  heatLabel,         heatS, hc);
  maintRow(top + 88,  "THERMOSTAT",      thS,   tc);
  maintRow(top + 109, "FUEL TRIM",       ftS,   fc);

  int by, bw;
  maintButtons(by, bw);
  gfx->setTextSize(1);
  gfx->setCursor(8, by - 14);
  if (armed >= 0) {
    gfx->setTextColor(C_WARN, C_BG);
    gfx->print("Tap CONFIRM within 5 s to log it.");
  } else {
    gfx->setTextColor(C_DIM, C_BG);
    gfx->print(maintMsg.length() ? maintMsg : String(unitMi ? "Miles" : "Km") + " and heat count only while the dash is on.");
  }

  const char *labels[MB_N] = { "SET ODOMETER", "SET LAST OIL", "OIL CHANGED", "ATF CHANGED" };
  for (int i = 0; i < MB_N; i++) {
    int x = 4 + i * (bw + 4);
    bool isArmed = (armed == i);
    uint16_t bg = isArmed ? C_CRIT : (i < 2 ? C_NAV : C_NAV_ON);
    gfx->fillRoundRect(x, by, bw, MB_H, BUTTON_RADIUS, bg);
    drawCentered(isArmed ? "CONFIRM?" : labels[i], x + bw / 2, by + 14, 1, C_TEXT, bg);
  }
}

void keypadTap(int x, int y) {
  for (int k = 0; k < 13; k++) {
    int kx, ky, kw, kh;
    keyRect(k, kx, ky, kw, kh);
    if (x < kx || x >= kx + kw || y < ky || y >= ky + kh) continue;

    if (k < 10) {                                   // digit
      if (kpEntry.length() < 6 && !(kpEntry.length() == 0 && k == 9)) {   // up to 999,999 km or miles
        kpEntry += KP_KEYS[k];
        drawKeypadEntry();
      }
    } else if (k == 10) {                           // DEL
      if (kpEntry.length()) kpEntry.remove(kpEntry.length() - 1);
      drawKeypadEntry();
    } else {                                        // CANCEL or OK
      if (k == 12 && kpEntry.length()) {
        double m = kpEntry.toInt() * unitMetres();   // typed in km or miles, kept in metres
        if (keypad == KP_ODO) {
          setOdoM(m);
          maintMsg = (oilAtM != UNSET && (uint32_t)lround(m) < oilAtM)
                       ? "Saved. It's below the last oil change - check."
                       : "Odometer saved.";
        } else if (odoKnown && kpEntry.toInt() > odoUnits()) {
          maintMsg = "Not saved: that's past the current odometer.";
        } else {
          setOilAtM(m);
          maintMsg = "Last oil change saved.";
        }
      }
      keypad = KP_NONE;
      drawMaintPage(true);
    }
    return;
  }
}

void maintTap(int x, int y) {
  if (keypad != KP_NONE) { keypadTap(x, y); return; }
  int by, bw;
  maintButtons(by, bw);
  if (y < by - BTN_TOUCH_PAD) return;
  int b = constrain(x / (SCREEN_W / MB_N), 0, MB_N - 1);
  maintMsg = "";
  if (b < 2) {
    armed = -1;
    keypad = (b == 0) ? KP_ODO : KP_OIL;
    kpEntry = "";
  } else if (b == 2 && !odoKnown) {
    maintMsg = "Set the odometer first.";
  } else if (armed != b) {
    armed = b;                                     // two-tap confirm, like clearing codes
    armedAt = millis();
  } else if (!confirmReady(armedAt)) {
    return;                                        // too soon: not a deliberate second tap
  } else {
    armed = -1;
    if (b == 2) {
      setOilAtM(unitMi ? odoM : odoKm() * 1000.0);   // km: whole km, as always
      maintMsg = "Oil change logged at " + fmtDist(odoUnits()) + ".";
    } else {
      heatSec = 0;
      heatMsPending = 0;
      saveHeat();
      maintMsg = "Trans fluid change logged. Heat count reset.";
    }
    beep(1500, 120);
  }
  drawMaintPage(true);
}

// =====================================================================
//  Pure helpers (also exercised by the host tests in ../tests)
// =====================================================================
// Is `pid` set in a mode 01 support mask? mask[0] covers PIDs 01-20 (MSB = 01),
// mask[1] 21-40, mask[2] 41-60. PID 0 and anything past 60 count as supported.
bool maskHasPid(const uint32_t *mask, uint8_t pid) {
  if (pid == 0) return true;
  int idx = (pid - 1) / 32;
  if (idx > 2) return true;
  return (mask[idx] >> (31 - (pid - 1) % 32)) & 1;
}

// Reads n hex bytes that follow `hdr` in an ELM reply (spaces already stripped)
bool hexAfter(const char *payload, const char *hdr, int n, uint8_t *out) {
  const char *p = strstr(payload, hdr);
  if (!p) return false;
  p += strlen(hdr);
  for (int i = 0; i < n; i++, p += 2) {
    if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return false;
    char h[3] = { p[0], p[1], '\0' };
    out[i] = (uint8_t)strtoul(h, nullptr, 16);
  }
  return true;
}

// A mode 01 reply, strictly: after any adapter text ("SEARCHING...", "BUS INIT: ...OK"),
// only whole frames: exactly hdr + n bytes each (more than one when two ECUs answer),
// or another module's refusal (7F xx xx), which is skipped. The first good frame's
// bytes go in out. So a late reply glued in front ("410C 41 0D" then "41 0D 3C") or a
// cut-off one can't be read as this reading.
bool framedReply(const char *payload, const char *hdr, int n, uint8_t *out) {
  const char *tail = payload;
  for (const char *p = payload; *p; p++) if (!isxdigit((unsigned char)*p)) tail = p + 1;
  size_t hl = strlen(hdr), fl = hl + 2 * n, len = strlen(tail), pos = 0;
  bool found = false;
  while (pos < len) {
    size_t left = len - pos;
    if (left >= fl && strncmp(tail + pos, hdr, hl) == 0) {
      if (!found && !hexAfter(tail + pos, hdr, n, out)) return false;
      found = true; pos += fl;
    } else if (left >= 6 && strncmp(tail + pos, "7F", 2) == 0) {
      pos += 6;                                    // 7F, the mode, the reason: someone else's "no"
    } else return false;
  }
  return found;
}

// Adapter voltage reply, e.g. "12.6V" (or "ATRV12.6V" if echo is on). Strict:
// digits, optional decimals, then V, nothing else.
bool parseVolts(const char *payload, float &v) {
  const char *p = payload;
  if (strncmp(p, "ATRV", 4) == 0) p += 4;
  const char *start = p;
  int digits = 0, dots = 0;
  for (; *p && *p != 'V'; p++) {
    if (isdigit((unsigned char)*p)) digits++;
    else if (*p == '.' && dots == 0) dots++;
    else return false;
  }
  if (*p != 'V' || p[1] != '\0' || digits == 0) return false;
  v = (float)strtod(start, nullptr);
  return true;
}

// Decodes one reading's reply. Returns 1 with the value in v, 0 if the reply
// isn't the one asked for (junk, "?", someone else's header, too short), or
// -1 for "no data" (Toyota answers trans temp with raw 00 when it has none).
int decodeReply(uint8_t fmt, const char *hdr, int nBytes, const char *payload, float &v) {
  if (fmt == F_VOLTS) return parseVolts(payload, v) ? 1 : 0;
  uint8_t b[2] = { 0, 0 };
  if (nBytes > 2 || !framedReply(payload, hdr, nBytes, b)) return 0;
  switch (fmt) {
    case F_TRANS: if (b[0] == 0) return -1; v = b[0] - 40.0f; break;
    case F_TEMP:  v = b[0] - 40.0f; break;
    case F_RPM:   v = ((b[0] << 8) | b[1]) / 4.0f; break;
    case F_MAF:   v = ((b[0] << 8) | b[1]) / 100.0f; break;
    case F_TRIM:  v = (b[0] - 128) * 100.0f / 128.0f; break;
    case F_PCT:   v = b[0] * 100.0f / 255.0f; break;
    default:      v = b[0]; break;
  }
  return 1;
}

// Toyota extended trans temp reply to 21D9 (TRANS_TOYOTA_EXT). Data bytes counted
// from 0 after the "61D9" echo (Torque Pro's A = 0, E = 4). Each sensor is a 16-bit
// value. The owner-published Torque formula is F = (value * 7/100 - 400) / 10, which
// is C = value * 7/1800 - 40 (a one-source variant, value/256 - 40, reads up to
// 0.9 C higher at 160 C). Returns 2 with pan and converter, 1 with the pan
// only (short reply), 0 for junk, -1 for no data (all-zero pan).
int decodeToyotaExt(const char *payload, int panByte, int tcByte, float &pan, float &tc) {
  uint8_t b[16];
  int need = (panByte > tcByte ? panByte : tcByte) + 2;
  int haveTc = 1;
  if (need > 16 || !hexAfter(payload, TOYOTA_EXT_ECHO, need, b)) {
    need = panByte + 2;
    haveTc = 0;
    if (need > 16 || !hexAfter(payload, TOYOTA_EXT_ECHO, need, b)) return 0;
  }
  uint16_t p = (b[panByte] << 8) | b[panByte + 1];
  if (p == 0) return -1;
  pan = p * 7.0f / 1800.0f - 40.0f;
  if (!haveTc) return 1;
  uint16_t q = (b[tcByte] << 8) | b[tcByte + 1];
  if (q == 0) return 1;
  tc = q * 7.0f / 1800.0f - 40.0f;
  return 2;
}

// Does the adapter's protocol number (ATDPN reply, "A6" when found automatically)
// mean 11-bit CAN? 6 = 500 kbaud, 8 = 250 kbaud. The 7E0/7DF headers are 11-bit IDs.
bool isCan11(const char *dpn) {
  const char *p = dpn;
  if (*p == 'A' || *p == 'a') p++;
  return (p[0] == '6' || p[0] == '8') && p[1] == '\0';
}

// Any ISO 15765 CAN protocol (6-9: 11- or 29-bit, 500 or 250 kbaud)?
bool isCanAny(const char *dpn) {
  const char *p = dpn;
  if (*p == 'A' || *p == 'a') p++;
  return p[0] >= '6' && p[0] <= '9' && p[1] == '\0';
}

// Units. 1 mile = 1.609344 km exactly; F = C x 9/5 + 32.
float cToF(float c)     { return c * 9.0f / 5.0f + 32.0f; }
float kmToMi(float km)  { return km / 1.609344f; }
// Whole display units from metres, truncated like the km figure always was. Miles
// allow half a metre, because typed miles are saved rounded to the nearest metre.
long metresToUnits(double m, bool miles) { return miles ? (long)floor((m + 0.5) / 1609.344) : (long)(m / 1000.0); }
// A whole number of km in display units, rounded (oil distance left; can be negative)
long kmToUnits(long km, bool miles) { return miles ? lround(km / 1.609344) : km; }

// Fuel economy constants. Petrol engines in closed loop run at the stoichiometric
// air:fuel ratio, 14.7 g of air per g of fuel. Fuel density 739.3 g/L is 6.17 lb per
// US gallon, the figure commonly used for mpg-from-MAF maths. Both make it an
// estimate: under heavy load or a cold start the engine runs richer than 14.7
// (reads a little low), and E10 petrol burns slightly more than this assumes.
const float AFR_PETROL   = 14.7f;
const float FUEL_G_PER_L = 739.3f;
// Litres per hour from MAF in g/s
float fuelRateLph(float mafGs) { return mafGs / AFR_PETROL / FUEL_G_PER_L * 3600.0f; }
// L/100 km from litres per hour and km/h; -1 when not moving
float lPer100(float lph, float kmh) { return kmh > 0 ? lph / kmh * 100.0f : -1; }
// US mpg from L/100 km: 235.215 = 100 x 3.785411784 L per US gallon / 1.609344 km per mile
float l100ToMpg(float l100) { return l100 > 0 ? 235.215f / l100 : 0; }

// Least-squares slope of v over t (ms), in units per minute. Needs n >= 2.
float slopePerMin(const uint32_t *t, const float *v, int n) {
  double mt = 0, mv = 0;
  for (int i = 0; i < n; i++) { mt += (double)(t[i] - t[0]); mv += v[i]; }
  mt /= n; mv /= n;
  double num = 0, den = 0;
  for (int i = 0; i < n; i++) {
    double dt = (double)(t[i] - t[0]) - mt;
    num += dt * (v[i] - mv);
    den += dt * dt;
  }
  return den > 0 ? (float)(num / den * 60000.0) : 0;
}

// =====================================================================
//  Screen dimming
// =====================================================================
void setBacklight(int b) { ledcWrite(TFT_BL, b); }
bool nightNow() { return dimMode == DIM_NIGHT || (dimMode == DIM_AUTO && ldrNight); }

// Light sensor sampled every 200 ms and smoothed; hysteresis stops it flickering
// at dusk. Brightness fades rather than jumps. A critical alarm forces full brightness.
void updateBrightness() {
  uint32_t now = millis();
  if (now - lastLdrMs >= 200) {
    lastLdrMs = now;
    ldrAvg = ldrAvg * 0.9f + analogRead(LDR_PIN) * 0.1f;
    if (!ldrNight && ldrAvg > LDR_NIGHT_ABOVE) ldrNight = true;
    else if (ldrNight && ldrAvg < LDR_DAY_BELOW) ldrNight = false;
  }
  int target = nightNow() ? BRIGHT_NIGHT : BRIGHT_DAY;
  if (keyOffQuiet()) target = min(target, BRIGHT_KEYOFF);
  if (worstLevel == 2) target = BRIGHT_DAY;
  if (curBright != target && now - lastFadeMs >= 15) {
    lastFadeMs = now;
    int step = min(5, abs(target - curBright));
    curBright += (target > curBright) ? step : -step;
    setBacklight(curBright);
  }
}

// =====================================================================
//  Trans trend
// =====================================================================
// Adds a reading and refreshes the cached trend: a straight-line fit over the
// last 90 s (needs at least 6 readings spanning 30 s).
void addTransSample(float v) {
  uint32_t now = millis();
  trT[trHead] = now;
  trV[trHead] = v;
  trHead = (trHead + 1) % TR_N;
  if (trCount < TR_N) trCount++;

  uint32_t t[TR_N];
  float vv[TR_N];
  int n = 0;
  for (int i = 0; i < trCount; i++) {
    int k = (trHead - trCount + i + TR_N) % TR_N;     // oldest first
    if (now - trT[k] <= 90000) { t[n] = trT[k]; vv[n] = trV[k]; n++; }
  }
  trendDir = 0;
  minsToHot = -1;
  if (n < 6 || t[n - 1] - t[0] < 30000) return;

  float rate = slopePerMin(t, vv, n);
  if (rate >= TREND_MIN_RATE) trendDir = 1;
  else if (rate <= -TREND_MIN_RATE) trendDir = -1;

  if (rate >= TREND_MIN_RATE && v < TRANS_CRIT_C) {
    hotTarget = (v < TRANS_WARN_C) ? TRANS_WARN_C : TRANS_CRIT_C;
    minsToHot = (hotTarget - v) / rate;
  }
}

// =====================================================================
//  Freeze frame (mode 02, frame 0)
// =====================================================================
bool ffQuery(const char *cmd, const char *hdr, int n, uint8_t *out) {
  esp_task_wdt_reset();
  if (elm.sendCommand_Blocking(cmd) != ELM_SUCCESS) return false;
  return hexAfter(elm.payload, hdr, n, out);
}

void readFreezeFrame() {
  ff = { false, "", -1, -999, -1, -1, -999 };
  uint8_t b[2];
  // PID 02 = the code that stored the freeze frame; 0000 means there isn't one
  if (!ffQuery("020200", "420200", 2, b) || (b[0] | b[1]) == 0) return;
  ff.dtc = decodeDtc(b[0], b[1]);
  ff.valid = true;
  if (ffQuery("020C00", "420C00", 2, b)) ff.rpm = ((b[0] << 8) | b[1]) / 4;
  if (ffQuery("020500", "420500", 1, b)) ff.coolant = b[0] - 40;
  if (ffQuery("020D00", "420D00", 1, b)) ff.speed = (int)roundf(b[0] * SPEED_CORRECTION);
  if (ffQuery("020400", "420400", 1, b)) ff.load = (int)roundf(b[0] * 100 / 255.0f);
  if (ffQuery("020700", "420700", 1, b)) ff.ltft = (b[0] - 128) * 100 / 128.0f;
}

String ffLine() {
  String s = "";
  if (ff.rpm >= 0)       s += String(ff.rpm) + " rpm  ";
  if (ff.coolant > -999) s += String((int)roundf(cToDisplay(ff.coolant))) + " " + tempUnit() + "  ";
  if (ff.speed >= 0)     s += String(unitMi ? (int)roundf(kmToMi(ff.speed)) : ff.speed) + (unitMi ? " mph  " : " km/h  ");
  if (ff.load >= 0)      s += "load " + String(ff.load) + "%  ";
  if (ff.ltft > -999)    s += "LTFT " + String(ff.ltft > 0 ? "+" : "") + String((int)roundf(ff.ltft)) + "%";
  s.trim();
  return s.length() ? s : String("(no details reported)");
}

// =====================================================================
//  Battery check
// =====================================================================
// Resting voltage = two back-to-back engine-off readings under 13 V that agree
// within 0.2 V (a running alternator reads well above 13 V). Captured once per
// power-on. Charging voltage = latest reading after 30 s of the engine running.
void updateBattery(float v) {
  supply.feed(v, millis());
  // Engine off = a fresh RPM reading under 100, or no ECU reply at all yet
  // (before the K-line link is up). An old RPM value doesn't count.
  bool engineOff = rd[P_RPM].valid ? rd[P_RPM].value < 100 : !ecuSeen;
  if (keyOnV == NO_TEMP && engineOff && v < 13.0f) {
    if (lastRestV != NO_TEMP && fabsf(v - lastRestV) <= 0.2f) keyOnV = min(v, lastRestV);
    lastRestV = v;
  } else {
    lastRestV = NO_TEMP;
  }
  if (engineRunSince && millis() - engineRunSince > 30000) chargeV = v;
}

String battText(uint16_t &c) {
  if (keyOnV == NO_TEMP) { c = C_DIM; return "not measured"; }
  String v = String(keyOnV, 1) + " V ";
  if (keyOnV >= BATT_OK_V)   { c = C_OK;   return v + "OK"; }
  if (keyOnV >= BATT_WEAK_V) { c = C_WARN; return v + "LOW"; }
  c = C_WARN;
  return v + "WEAK";
}

// =====================================================================
//  Supported-PID scan + INFO page
// =====================================================================
// Coolant, RPM and speed are always polled whatever the scan says: every OBD-II
// truck has them, and the alarms, battery check and km count depend on them.
// The vehicle profile decides trans temp; FUEL_ECONOMY false turns MAF off.
bool onTruck(PidId id) {
  if (id == P_COOLANT || id == P_RPM || id == P_SPEED) return true;
  if (id == P_VOLTS && !LINK_HAS_VBAT) return false;   // wired board with no battery divider
  if (id == P_TRANS)  return TRANS_SOURCE != TRANS_NONE;
  if (id == P_TRANS2) return TRANS_SOURCE == TRANS_TOYOTA_EXT && (!protoKnown || extTrans);
  if (id == P_MAF || id == P_ECON || id == P_TRIPECON) {
    if (!FUEL_ECONOMY) return false;
    id = P_MAF;
  }
  return !scanned || maskHasPid(pidMask, PID_CODE[id]);
}

// Which protocol did the adapter find? Asked once per connection, after the ECU
// first answers, so it's known (with the key off at connect, it isn't yet).
// TRANS_TOYOTA_EXT trucks on 11-bit CAN use 21D9; anything else gets mode 01 PID B4.
// Every profile asks once, because CAN trucks also format trouble codes differently.
void doProtoCheck() {
  esp_task_wdt_reset();
  bool ok = elm.sendCommand_Blocking("ATDPN") == ELM_SUCCESS;
  canProto = ok && isCanAny(elm.payload);
  extTrans = TRANS_SOURCE == TRANS_TOYOTA_EXT && ok && isCan11(elm.payload);
  const char *d = elm.payload;
  if (*d == 'A' || *d == 'a') d++;
  protoKnown = ok && isxdigit((unsigned char)d[0]) && d[0] != '0';   // "0"/"A0": not found yet, ask again later
  if (!protoKnown) protoRetryAt = millis() + 10000;
  Serial.printf("Protocol %s (%s): trans temp via %s\n", ok ? elm.payload : "?", canProto ? "CAN" : "not CAN",
                TRANS_SOURCE == TRANS_NONE ? "none" : extTrans ? TOYOTA_EXT_REQ : "01B4");
  if (!extTrans) { rd[P_TRANS2].unsupported = true; rd[P_TRANS2].valid = false; }
}

void doScan() {
  infoMsg = "Scanning the truck...";
  if (page == PAGE_INFO) drawInfoPage(true);
  const char *cmd[3] = { "0100", "0120", "0140" };
  const char *hdr[3] = { "4100", "4120", "4140" };
  uint32_t m[3] = { 0, 0, 0 };
  bool ok = false;
  for (int i = 0; i < 3; i++) {
    if (i > 0 && !(m[i - 1] & 1)) break;      // last bit says whether the next block exists
    uint8_t b[4];
    esp_task_wdt_reset();
    if (elm.sendCommand_Blocking(cmd[i]) != ELM_SUCCESS || !hexAfter(elm.payload, hdr[i], 4, b)) break;
    m[i] = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    ok = true;
  }
  if (ok) {
    // SCAN TRUCK tapped on an already-scanned dash: maybe another truck, so the trans
    // byte check and the learned thermostat start over. Not on the automatic scan that
    // now runs every connection (that would forget them at every key-on).
    if (scanned && scanByUser) {
      if (TRANS_SOURCE == TRANS_TOYOTA_EXT) resetExtLayout();
      resetThermoLearn();
    }
    bool changed = !scanned || memcmp(pidMask, m, sizeof(m)) != 0;
    memcpy(pidMask, m, sizeof(m));
    scanned = true;
    if (changed) sbSave(prefs, sbPidMask, pidMask, sizeof(pidMask));   // write flash only on a change
    infoMsg = "Scan done.";
  } else {
    infoMsg = "Scan failed. Key ON? Try again.";
  }
  scanByUser = false;
  if (page == PAGE_INFO) drawInfoPage(true);
  else if (page == PAGE_MAIN || page == PAGE_FUEL) drawPage(true);
}

// "Missing: STFT B2, LTFT B2  MAF: no" style summary of the scan
String scanSummary(int &have, int &total) {
  have = total = 0;
  String missing = "";
  for (int i = 0; i < P_COUNT; i++) {
    if (PID_CODE[i] == 0 || i == P_MAF) continue;   // MAF gets its own note
    total++;
    if (maskHasPid(pidMask, PID_CODE[i])) have++;
    else missing += (missing.length() ? ", " : "") + String(LABELS[i]);
  }
  String s = missing.length() ? "Missing: " + missing : String("All tile readings reported.");
  s += String("  MAF: ") + (maskHasPid(pidMask, 0x10) ? "yes" : "no");
  if (s.length() > 50) s = s.substring(0, 47) + "...";
  return s;
}

void drawInfoPage(bool force) {
  if (!force && millis() - lastInfoDraw < 1000) return;   // light sensor value changes constantly

  uint16_t bc;
  String batt = battText(bc);
  String chg  = (chargeV == NO_TEMP) ? String("--") : String(chargeV, 1) + " V";
  String scr  = (dimMode == DIM_DAY) ? String("DAY") : (dimMode == DIM_NIGHT) ? String("NIGHT")
              : String("AUTO, ") + (ldrNight ? "night" : "day");
  String ldr  = String((int)ldrAvg);
  String spd  = "x" + String(SPEED_CORRECTION, 3);
  int have = 0, total = 0;
  String sum  = scanned ? scanSummary(have, total) : String("");
  String rep  = scanned ? String(have) + " of " + String(total) : String("not scanned");

  String units = String(unitF ? "F" : "C") + ", " + (unitMi ? "MPH" : "KM/H");
  uint16_t rc;
  String rst  = resetText(rc);
  String sig = batt + "|" + chg + "|" + scr + "|" + ldr + "|" + rep + "|" + infoMsg + "|" + units + "|" + rst + "|" + crashSummary;
  if (!force && sig == shownInfoSig) return;
  shownInfoSig = sig;
  lastInfoDraw = millis();

  int top = HEADER_H + 4, bottom = SCREEN_H - NAV_H - 4;
  gfx->fillRect(0, top, SCREEN_W, bottom - top, C_BG);
  maintRow(top + 2,   "BATTERY AT KEY-ON",   batt, bc);
  maintRow(top + 18,  "CHARGING",            chg,  C_TEXT);
  maintRow(top + 34,  "SCREEN",              scr,  C_TEXT);
  maintRow(top + 50,  "LIGHT (0 = BRIGHT)",  ldr,  C_TEXT);
  maintRow(top + 66,  "SPEED CORRECTION",    spd,  C_TEXT);
  maintRow(top + 82,  "TRUCK REPORTS",       rep,  C_TEXT);
  maintRow(top + 98,  "RESTARTS",            rst,  rc);
  maintRow(top + 114, "FIRMWARE / UNIT",     String(FW_VERSION) + " " + UNIT_ID, C_DIM);

  int by = bottom - 36, bw = (SCREEN_W - 20) / 4;
  gfx->setTextSize(1);
  gfx->setCursor(8, by - 14);
  gfx->setTextColor(C_DIM, C_BG);
  if (!infoMsg.length() && crashSummary.length()) {      // a crash was saved: say so until it's read and cleared
    gfx->setTextColor(C_WARN, C_BG);
    gfx->print("Crash saved. For support: USB, send \"diag\".");
  } else {
    gfx->print(infoMsg.length() ? infoMsg : (scanned ? sum : String("Battery: wait ~20 s at key-on before starting.")));
  }

  // Four buttons: SCREEN MODE, LED MODE, UNITS (each shows its setting), SCAN TRUCK
  const char *btn[4] = { "SCREEN MODE", "LED MODE", "UNITS", "SCAN TRUCK" };
  String sub[4] = { scr.startsWith("AUTO") ? String("AUTO") : scr, String(LED_MODE_NAMES[ledMode]), units, "" };
  for (int i = 0; i < 4; i++) {
    int x = 4 + i * (bw + 4);
    uint16_t bg = (i == 3) ? C_NAV_ON : C_NAV;
    gfx->fillRoundRect(x, by, bw, 36, BUTTON_RADIUS, bg);
    if (sub[i].length()) {
      drawCentered(btn[i], x + bw / 2, by + 9, 1, C_TEXT, bg);
      drawCentered(sub[i], x + bw / 2, by + 21, 1, C_DIM, bg);
    } else {
      drawCentered(btn[i], x + bw / 2, by + 14, 1, C_TEXT, bg);
    }
  }
}

void infoTap(int x, int y) {
  int by = SCREEN_H - NAV_H - 4 - 36;
  if (y < by - BTN_TOUCH_PAD) return;
  int b = constrain(x / (SCREEN_W / 4), 0, 3);
  if (b == 0) {
    dimMode = (DimMode)((dimMode + 1) % 3);       // AUTO -> DAY -> NIGHT
    prefs.putUChar("dimMode", dimMode);
    infoMsg = "";
  } else if (b == 1) {
    ledMode = (LedMode)((ledMode + 1) % 3);       // STATUS -> RAINBOW -> OFF
    prefs.putUChar("ledMode", ledMode);
    infoMsg = "Back light: " + String(LED_MODE_NAMES[ledMode]) + " (alarms still show)";
  } else if (b == 2) {
    // C + km/h -> F + mph -> F + km/h -> C + mph -> back. Alarms don't change.
    int u = (unitF ? 1 : 0) + (unitMi ? 2 : 0);              // 0 C km, 1 F km, 2 C mi, 3 F mi
    const int NEXT[4] = { 3, 2, 0, 1 };
    u = NEXT[u];
    unitF = u & 1;
    unitMi = u & 2;
    prefs.putBool("unitF", unitF);
    prefs.putBool("unitMi", unitMi);
    infoMsg = String("Units: ") + (unitF ? "F" : "C") + " and " + (unitMi ? "mph, miles" : "km/h, km");
    for (int i = 0; i < P_COUNT; i++) rd[i].shownText = "";   // redraw every number in the new units
    shownBadge = "-";
  } else {
    pending = PA_SCAN;
    scanByUser = true;
    infoMsg = "Scan starting...";
  }
  drawInfoPage(true);
}

// =====================================================================
//  Touch
// =====================================================================
bool readTouch(int &x, int &y) {
  if (!(ts.tirqTouched() && ts.touched())) return false;
  TS_Point p = ts.getPoint();
  x = constrain(map(p.x, TOUCH_X_MIN, TOUCH_X_MAX, 0, SCREEN_W), 0, SCREEN_W - 1);
  y = constrain(map(p.y, TOUCH_Y_MIN, TOUCH_Y_MAX, 0, SCREEN_H), 0, SCREEN_H - 1);
  return true;
}

// True once per press. The touch chip reports "pressed" for as long as the finger
// is down, so a press only counts if the screen was untouched for 60 ms before it.
// Holding a finger on a button therefore can't fire it twice (arm + confirm).
bool newPress(bool touchedNow, uint32_t now, uint32_t &lastSeen, bool &down) {
  if (!touchedNow) {
    if (down && now - lastSeen > 60) down = false;   // released (ignores brief dropouts)
    return false;
  }
  lastSeen = now;
  if (down) return false;                            // same press, still held
  down = true;
  return true;
}

// A CONFIRM tap must be a new press, at least CONFIRM_GAP_MS after arming
bool confirmReady(uint32_t armedAtMs) { return millis() - armedAtMs >= CONFIRM_GAP_MS; }

// Bigger tap targets at the bottom of the screen (fingers in a moving truck).
// The tabs take taps from above their words too: on MAIN and FUEL nothing
// else down there is tappable, so their zone reaches into the strip's labels;
// on the other pages it starts just under the page buttons. Page buttons
// likewise take taps BTN_TOUCH_PAD px above their top edge.
int navTouchTop() {
  return (page == PAGE_MAIN || page == PAGE_FUEL) ? SCREEN_H - NAV_H - 14   // 196: 44 px tall
                                                  : SCREEN_H - NAV_H - 3;   // 207, below the buttons
}

void handleTouch() {
  int x = 0, y = 0;
  bool t = readTouch(x, y);
  if (!newPress(t, millis(), lastTouchSeenMs, fingerDown)) return;
  if (keyOffQuiet()) probeNow = true;   // key off: any tap checks the truck now

  // Bottom nav
  if (y >= navTouchTop()) {
    Page np = (Page)constrain(x / (SCREEN_W / PAGE_COUNT), 0, PAGE_COUNT - 1);
    if (np != page) {
      page = np;
      pollIndex = 0;
      clearArmed = false;
      armed = -1;
      keypad = KP_NONE;
      maintMsg = "";
      infoMsg = "";
      if (pending == PA_READ || pending == PA_CLEAR) pending = PA_NONE;   // left the page
      fullRedraw();
    }
    return;
  }

  if (page == PAGE_MAINT) { maintTap(x, y); return; }
  if (page == PAGE_INFO)  { infoTap(x, y);  return; }

  // Codes page buttons
  if (page == PAGE_CODES && y >= SCREEN_H - NAV_H - 40 - BTN_TOUCH_PAD) {
    if (x < SCREEN_W / 2) {
      clearArmed = false;
      pending = PA_READ;
    } else if (!clearArmed) {
      clearArmed = true;
      clearArmedAt = millis();
      drawCodesPage();
    } else if (confirmReady(clearArmedAt)) {
      clearArmed = false;
      pending = PA_CLEAR;
    }
  }
}

// =====================================================================
//  Alarms
// =====================================================================
void updateAlarms() {
  int lt = alarmLevel(P_TRANS), lc = alarmLevel(P_COOLANT), lv = alarmLevel(P_VOLTS);
  int lvl = max(lt, max(lc, lv));
  tripNoteAlarm(0, lt, TW_TRANS, TW_TRANS_CRIT);
  tripNoteAlarm(1, lc, TW_COOLANT, TW_COOLANT_CRIT);
  tripNoteAlarm(2, lv, TW_VOLTS, TW_VOLTS);

  if (lvl == 2) {
    bool on = (millis() / 250) % 2;
    setLed(on, false, false);
    if (millis() - lastBeep > 2000) { beep(2600, 250); lastBeep = millis(); }
  } else if (lvl == 1) {
    setLed(true, true, false);  // amber-ish
    // One chirp when entering warning, then quiet for CHIRP_COOLDOWN_MIN
    if (worstLevel < 1 && (!chirpedYet || millis() - lastChirpMs >= CHIRP_COOLDOWN_MIN * 60000UL)) {
      beep(2000, 150);
      lastChirpMs = millis();
      chirpedYet = true;
    }
  } else {
    if (keyOffQuiet()) {
      setLed(false, false, false);       // key off: dark all night
    } else if (ledMode == LED_RAINBOW) {
      uint8_t r, g, b;
      rainbowRGB(millis(), RAINBOW_CYCLE_MS, nightNow() ? RAINBOW_NIGHT : RAINBOW_DAY, r, g, b);
      ledRGB(r, g, b);
    } else if (ledMode == LED_OFF) {
      setLed(false, false, false);
    } else {
      // green = ECU answering; off at night so it doesn't glare
      setLed(false, conn == CS_RUNNING && ecuSeen && consecutiveFails < 6 && !nightNow(), false);
    }
  }
  worstLevel = lvl;
}

// =====================================================================
//  Startup animation
// =====================================================================
// BOOTANIM_CORE_BEGIN
// ---------------------------------------------------------------------
// Startup animation core. Plain C++ (no Arduino calls) so the Mac preview
// tool (../tools/boot_preview.sh) compiles this exact block and renders it
// to a GIF. Everything is drawn from maths each frame; no stored images.
//
// The emblem is three chrome rings modelled on the Toyota badge's layout
// (a wide outer ellipse, a horizontal inner ellipse and a vertical one),
// with proportions approximated by eye; no Toyota artwork file is used.
// The "4RUNNER" letters are hand-made block shapes in a slanted style.
// Personal use only: this is Alex's own truck display, not for sale or
// distribution.
//
// Drawing works in horizontal strips ("bands") of BA_BAND_H rows: each band
// is rendered into a small buffer and pushed to the screen, so the whole
// animation borrows about 53 KB of RAM, freed again when it ends. Only the
// region that changes in each phase is redrawn.
// ---------------------------------------------------------------------
namespace bootanim {

// Timeline, seconds
static const float T_SPIN   = 1.55f;  // emblem spins in and settles
static const float T_WORD0  = 1.45f;  // wordmark wipe starts
static const float T_WORD1  = 2.15f;  // wordmark fully shown
static const float T_SWEEP0 = 2.25f;  // shine sweeps across everything
static const float T_SWEEP1 = 2.95f;
static const float T_END    = 3.30f;  // hold, then the normal splash

// Screen layout (320x240 landscape)
static const float EMB_CX = 160.0f, EMB_CY = 84.0f, EMB_SCALE = 94.0f; // px per unit
static const int EMB_X0 = 36, EMB_Y0 = 6, EMB_X1 = 284, EMB_Y1 = 162;    // redraw rect [x0,x1)
static const int TXT_X0 = 6, TXT_Y0 = 166, TXT_X1 = 314, TXT_Y1 = 226;
static const int BA_BAND_H = 16;
static const int BA_BUF_W = 308;      // widest rect

// ---- small maths helpers -------------------------------------------
struct V3 { float x, y, z; };
static inline V3 v3(float x, float y, float z) { V3 r = {x, y, z}; return r; }
static inline V3 sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline V3 norm(V3 a) { float l = sqrtf(dot(a, a)); if (l < 1e-6f) l = 1e-6f; return v3(a.x / l, a.y / l, a.z / l); }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float easeOutCubic(float t) { t = clampf(t, 0, 1); float u = 1 - t; return 1 - u * u * u; }
static inline float smooth(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }
static inline uint16_t rgb565(float r, float g, float b) {
  int R = (int)clampf(r, 0, 255), G = (int)clampf(g, 0, 255), B = (int)clampf(b, 0, 255);
  return (uint16_t)(((R & 0xF8) << 8) | ((G & 0xFC) << 3) | (B >> 3));
}
static inline void unpack(uint16_t c, float &r, float &g, float &b) {
  r = (float)((c >> 8) & 0xF8); g = (float)((c >> 3) & 0xFC); b = (float)((c << 3) & 0xF8);
}

// ---- emblem model ----------------------------------------------------
// Each ring is the band between two ellipses with different sizes and
// centres (outer edge and inner edge), so its stroke is thick at the sides
// and thin at the top, like a pen-drawn badge. Units: the outer ring's
// half-width is 1, y is up. Proportions measured by eye from photos.
struct Ell { float cx, cy, a, b; };
struct Ring { Ell out, in; };
static const Ring RINGS[3] = {
  { { 0.000f,  0.000f, 1.000f, 0.735f }, { 0.000f,  0.008f, 0.825f, 0.600f } },  // outer ring
  { { 0.000f,  0.390f, 0.735f, 0.270f }, { 0.000f,  0.435f, 0.555f, 0.172f } },  // horizontal ring: its top runs into the outer ring
  { { 0.000f, -0.008f, 0.228f, 0.636f }, { 0.000f, -0.010f, 0.088f, 0.505f } },  // vertical ring
};
static const int   RING_SEG = 64;       // points around each ring
static const int   PROF_N   = 4;        // strips across the rounded face
static const float TUBE_H   = 0.42f;    // face height as a fraction of local stroke width
static const float DEPTH    = 0.060f;   // thickness behind the face
static const float CAM_D    = 5.0f;     // camera distance (perspective strength)

// Per ring point: front face profile (PROF_N+1 points, outer edge to inner
// edge) and the two back corners, all projected and shaded. Walls reuse the
// edge positions with their own colours.
struct Vtx { float x, y, z; uint16_t c; };
static const int VTX_PER = PROF_N + 3;
struct WallCol { uint16_t of, ob, inf, inb; };   // outer wall front/back, inner wall front/back
static const int NVTX = 3 * RING_SEG * VTX_PER;

// Chrome look: reflect the view ray off the surface and look up a simple
// studio "sky above, dark ground below" environment, plus a highlight.
static uint16_t chrome(V3 n, V3 toCam, float dim) {
  float dn = dot(n, toCam);
  V3 r = v3(2 * dn * n.x - toCam.x, 2 * dn * n.y - toCam.y, 2 * dn * n.z - toCam.z);
  float R, G, B;
  if (r.y >= 0.08f) {             // sky: white near the horizon, cool grey overhead
    float k = powf(clampf((r.y - 0.08f) / 0.92f, 0, 1), 0.7f);
    R = lerpf(252, 150, k); G = lerpf(253, 160, k); B = lerpf(255, 182, k);
  } else if (r.y >= -0.10f) {     // dark horizon band
    float k = (r.y + 0.10f) / 0.18f;
    R = lerpf(40, 252, k * k); G = lerpf(44, 253, k * k); B = lerpf(52, 255, k * k);
  } else {                        // ground: dark, lifting to grey
    float k = powf(clampf((-r.y - 0.10f) / 0.9f, 0, 1), 0.8f);
    R = lerpf(40, 168, k); G = lerpf(44, 170, k); B = lerpf(52, 178, k);
  }
  V3 L = norm(v3(-0.45f, 0.70f, 0.55f));
  float s = clampf(dot(r, L), 0, 1);
  s = s * s; s = s * s; s = s * s; s = s * s; s = s * s;   // ^32
  float sp = 255 * s;
  return rgb565((R + sp) * dim, (G + sp) * dim, (B + sp) * dim);
}

struct Pose { float cy, sy, cx, sx, scale; };

static V3 rot(const Pose &p, V3 v) {
  float x = v.x * p.cy + v.z * p.sy;          // spin around the vertical axis
  float z = -v.x * p.sy + v.z * p.cy;
  float y = v.y * p.cx - z * p.sx;            // slight forward tilt
  z = v.y * p.sx + z * p.cx;
  return v3(x, y, z);
}

// Emblem pose over time: one full turn, slowing to a stop face-on, while
// growing to full size and levelling out.
static Pose poseAt(float t) {
  float k = easeOutCubic(t / T_SPIN);
  float ang = (1.0f - k) * 2.0f * 3.14159265f;
  float tilt = (1.0f - k) * 0.45f;
  Pose p;
  p.cy = cosf(ang); p.sy = sinf(ang);
  p.cx = cosf(tilt); p.sx = sinf(tilt);
  p.scale = lerpf(0.35f, 1.0f, easeOutCubic(t / (T_SPIN * 0.8f)));
  return p;
}

static void project(const Pose &p, V3 m, V3 n, float dim, Vtx &v, uint16_t *cOnly) {
  V3 P = rot(p, m);
  P = v3(P.x * p.scale, P.y * p.scale, P.z * p.scale);
  V3 N = rot(p, n);
  V3 toCam = norm(sub(v3(0, 0, CAM_D), P));
  uint16_t c = chrome(N, toCam, dim);
  if (cOnly) { *cOnly = c; return; }
  float f = CAM_D / (CAM_D - P.z);
  v.x = EMB_CX + P.x * EMB_SCALE * f;
  v.y = EMB_CY - P.y * EMB_SCALE * f;
  v.z = P.z;
  v.c = c;
}

// Transform, project and shade every ring point for time t.
static void buildEmblem(float t, Vtx *vt, WallCol *wc) {
  Pose p = poseAt(t);
  for (int r = 0; r < 3; r++) {
    const Ring &R = RINGS[r];
    for (int i = 0; i < RING_SEG; i++) {
      float th = 6.2831853f * (float)i / RING_SEG;
      float c = cosf(th), s = sinf(th);
      V3 eo = v3(R.out.cx + R.out.a * c, R.out.cy + R.out.b * s, 0);
      V3 ei = v3(R.in.cx + R.in.a * c, R.in.cy + R.in.b * s, 0);
      V3 to = v3(-R.out.a * s, R.out.b * c, 0), ti = v3(-R.in.a * s, R.in.b * c, 0);  // tangents
      V3 across = sub(ei, eo);
      float h = TUBE_H * sqrtf(dot(across, across));
      Vtx *row = vt + (r * RING_SEG + i) * VTX_PER;
      for (int j = 0; j <= PROF_N; j++) {
        float u = (float)j / PROF_N;
        V3 m = v3(lerpf(eo.x, ei.x, u), lerpf(eo.y, ei.y, u), h * sinf(3.14159265f * u));
        V3 dth = v3(lerpf(to.x, ti.x, u), lerpf(to.y, ti.y, u), 0);
        V3 du = v3(across.x, across.y, h * 3.14159265f * cosf(3.14159265f * u));
        project(p, m, norm(cross(dth, du)), 1.0f, row[j], 0);
      }
      V3 bo = v3(eo.x, eo.y, -DEPTH), bi = v3(ei.x, ei.y, -DEPTH);
      project(p, bo, v3(0, 0, -1), 0.55f, row[PROF_N + 1], 0);
      project(p, bi, v3(0, 0, -1), 0.55f, row[PROF_N + 2], 0);
      V3 no = norm(cross(to, v3(0, 0, 1))), ni = norm(cross(v3(0, 0, 1), ti));
      WallCol &w = wc[r * RING_SEG + i];
      Vtx dummy;
      project(p, eo, no, 0.8f, dummy, &w.of);  project(p, bo, no, 0.8f, dummy, &w.ob);
      project(p, ei, ni, 0.8f, dummy, &w.inf); project(p, bi, ni, 0.8f, dummy, &w.inb);
    }
  }
}

// Fill a convex quad into the band with smooth (Gouraud) colour and a
// depth test, so crossing rings fuse cleanly whatever order they're drawn in.
// Pixel-centre rule, so neighbouring quads meet without gaps.
static void fillQuad(uint16_t *buf, int16_t *zb, int bx, int by, int bw, int bh,
                     const Vtx &a, const Vtx &b, const Vtx &c, const Vtx &d,
                     uint16_t ca, uint16_t cb, uint16_t cc, uint16_t cd) {
  const Vtx *v[4] = { &a, &b, &c, &d };
  float col[4][3];
  uint16_t cs[4] = { ca, cb, cc, cd };
  float ymin = a.y, ymax = a.y;
  for (int i = 0; i < 4; i++) {
    if (v[i]->y < ymin) ymin = v[i]->y;
    if (v[i]->y > ymax) ymax = v[i]->y;
  }
  int y0 = (int)ceilf(ymin - 0.5f), y1 = (int)floorf(ymax - 0.5f);
  if (y0 < by) y0 = by;
  if (y1 > by + bh - 1) y1 = by + bh - 1;
  if (y0 > y1) return;
  for (int i = 0; i < 4; i++) unpack(cs[i], col[i][0], col[i][1], col[i][2]);
  for (int y = y0; y <= y1; y++) {
    float sy = y + 0.5f, xl = 1e9f, xr = -1e9f, L[4] = {0}, Rr[4] = {0};   // z, r, g, b
    for (int i = 0; i < 4; i++) {
      const Vtx *p = v[i], *q = v[(i + 1) & 3];
      if ((p->y <= sy && q->y > sy) || (q->y <= sy && p->y > sy)) {
        float k = (sy - p->y) / (q->y - p->y);
        float x = p->x + k * (q->x - p->x);
        float e[4] = { p->z + k * (q->z - p->z),
                       col[i][0] + k * (col[(i + 1) & 3][0] - col[i][0]),
                       col[i][1] + k * (col[(i + 1) & 3][1] - col[i][1]),
                       col[i][2] + k * (col[(i + 1) & 3][2] - col[i][2]) };
        if (x < xl) { xl = x; for (int m = 0; m < 4; m++) L[m] = e[m]; }
        if (x > xr) { xr = x; for (int m = 0; m < 4; m++) Rr[m] = e[m]; }
      }
    }
    if (xl > xr) continue;
    int x0 = (int)ceilf(xl - 0.5f), x1 = (int)ceilf(xr - 0.5f);
    if (x0 < bx) x0 = bx;
    if (x1 > bx + bw) x1 = bx + bw;
    float span = xr - xl > 1e-3f ? xr - xl : 1e-3f;
    int off = (y - by) * bw - bx;
    for (int x = x0; x < x1; x++) {
      float k = clampf((x + 0.5f - xl) / span, 0, 1);
      int z = (int)((L[0] + k * (Rr[0] - L[0])) * 8000.0f);
      if (z <= zb[off + x]) continue;
      zb[off + x] = (int16_t)z;
      buf[off + x] = rgb565(L[1] + k * (Rr[1] - L[1]), L[2] + k * (Rr[2] - L[2]), L[3] + k * (Rr[3] - L[3]));
    }
  }
}

static void drawEmblem(uint16_t *buf, int16_t *zb, int bx, int by, int bw, int bh,
                       const Vtx *vt, const WallCol *wc) {
  for (int i = 0; i < bw * bh; i++) zb[i] = -32768;
  for (int r = 0; r < 3; r++) {
    for (int i = 0; i < RING_SEG; i++) {
      int i2 = (i + 1) % RING_SEG;
      const Vtx *A = vt + (r * RING_SEG + i) * VTX_PER, *B = vt + (r * RING_SEG + i2) * VTX_PER;
      const WallCol &wa = wc[r * RING_SEG + i], &wb = wc[r * RING_SEG + i2];
      // quick reject: whole segment above or below this band
      float ymin = 1e9f, ymax = -1e9f;
      for (int j = 0; j < VTX_PER; j++) {
        if (A[j].y < ymin) ymin = A[j].y; if (A[j].y > ymax) ymax = A[j].y;
        if (B[j].y < ymin) ymin = B[j].y; if (B[j].y > ymax) ymax = B[j].y;
      }
      if (ymax < by || ymin > by + bh) continue;
      for (int j = 0; j < PROF_N; j++)
        fillQuad(buf, zb, bx, by, bw, bh, A[j], B[j], B[j + 1], A[j + 1], A[j].c, B[j].c, B[j + 1].c, A[j + 1].c);
      const Vtx &aob = A[PROF_N + 1], &aib = A[PROF_N + 2], &bob = B[PROF_N + 1], &bib = B[PROF_N + 2];
      fillQuad(buf, zb, bx, by, bw, bh, A[0], B[0], bob, aob, wa.of, wb.of, wb.ob, wa.ob);                       // outer wall
      fillQuad(buf, zb, bx, by, bw, bh, A[PROF_N], B[PROF_N], bib, aib, wa.inf, wb.inf, wb.inb, wa.inb);         // inner wall
      fillQuad(buf, zb, bx, by, bw, bh, aob, bob, bib, aib, aob.c, bob.c, bib.c, aib.c);                         // back
    }
  }
}

// ---- wordmark --------------------------------------------------------
// Letters on a 0..10 grid (y up), drawn with the even-odd rule so inner
// contours become holes. Format: number of contours, then for each contour
// its point count followed by x,y pairs.
static const float GLYPH_4[] = { 2,
  11, 6.2f,0, 9.2f,0, 9.2f,2.2f, 10.6f,2.2f, 10.6f,5.0f, 9.2f,5.0f, 9.2f,10, 5.6f,10, 0,5.0f, 0,2.2f, 6.2f,2.2f,
  3,  6.2f,5.0f, 6.2f,7.3f, 3.9f,5.0f };
static const float GLYPH_R[] = { 2,
  11, 0,0, 3.1f,0, 3.1f,3.5f, 5.0f,3.5f, 7.0f,0, 10.6f,0, 8.0f,4.3f, 10.2f,5.9f, 10.2f,8.3f, 8.5f,10, 0,10,
  4,  3.1f,5.7f, 7.0f,5.7f, 7.0f,7.7f, 3.1f,7.7f };
static const float GLYPH_U[] = { 1,
  9, 0,7.4f, 3.0f,7.4f, 3.0f,2.8f, 6.4f,2.8f, 6.4f,7.4f, 9.4f,7.4f, 9.4f,0, 1.9f,0, 0,1.9f };
static const float GLYPH_N[] = { 1,
  9, 0,0, 3.0f,0, 3.0f,4.6f, 6.4f,4.6f, 6.4f,0, 9.4f,0, 9.4f,5.5f, 7.5f,7.4f, 0,7.4f };
static const float GLYPH_E[] = { 1,
  12, 1.9f,0, 9.8f,0, 9.8f,2.5f, 3.1f,2.5f, 3.1f,3.9f, 8.2f,3.9f, 8.2f,6.1f, 3.1f,6.1f, 3.1f,7.5f, 9.8f,7.5f, 9.8f,10, 0,10 };
static const float *const WORD[7] = { GLYPH_4, GLYPH_R, GLYPH_U, GLYPH_N, GLYPH_N, GLYPH_E, GLYPH_R };
static const float ADV[7] = { 11.4f, 11.2f, 10.2f, 10.2f, 10.2f, 10.6f, 10.6f };
static const float WORD_SHEAR = 0.36f;   // forward slant
static const float WORD_S = 3.55f;       // px per grid unit
static const float WORD_BASE = 213.0f;   // baseline y in px
static float wordLeft() {
  float w = 0;
  for (int i = 0; i < 7; i++) w += ADV[i];
  w = w - 0.8f + 10 * WORD_SHEAR;
  return 160.0f - 0.5f * w * WORD_S;
}

// Coverage (0..255) of the wordmark over the band, 4 sub-rows per pixel with
// exact horizontal coverage, so letter edges are smooth.
static void wordCoverage(uint8_t *cov, int bx, int by, int bw, int bh, float ox, float oy) {
  for (int i = 0; i < bw * bh; i++) cov[i] = 0;
  float penX = wordLeft() + ox;
  for (int g = 0; g < 7; g++) {
    const float *gd = WORD[g];
    for (int y = by; y < by + bh; y++) {
      if (y < WORD_BASE + oy - 10.5f * WORD_S || y > WORD_BASE + oy + 1) continue;
      for (int sub = 0; sub < 4; sub++) {
        float sy = y + 0.125f + 0.25f * sub;
        float gy = (WORD_BASE + oy - sy) / WORD_S;       // grid y at this sub-row
        float xs[24]; int nx = 0;
        int nc = (int)gd[0], k = 1;
        for (int c = 0; c < nc; c++) {
          int np = (int)gd[k++];
          for (int i = 0; i < np; i++) {
            float ax = gd[k + 2 * i], ay = gd[k + 2 * i + 1];
            int j = (i + 1) % np;
            float cx = gd[k + 2 * j], cy = gd[k + 2 * j + 1];
            if (((ay <= gy && cy > gy) || (cy <= gy && ay > gy)) && nx < 24) {
              xs[nx++] = ax + (gy - ay) * (cx - ax) / (cy - ay);
            }
          }
          k += 2 * np;
        }
        for (int i = 1; i < nx; i++) { float v = xs[i]; int j = i - 1; while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; } xs[j + 1] = v; }
        for (int i = 0; i + 1 < nx; i += 2) {
          float xa = penX + (xs[i] + gy * WORD_SHEAR) * WORD_S;
          float xb = penX + (xs[i + 1] + gy * WORD_SHEAR) * WORD_S;
          int pa = (int)floorf(xa), pb = (int)floorf(xb);
          uint8_t *row = cov + (y - by) * bw - bx;
          for (int px = pa; px <= pb; px++) {
            if (px < bx || px >= bx + bw) continue;
            float l = (float)px > xa ? (float)px : xa;
            float r = (float)(px + 1) < xb ? (float)(px + 1) : xb;
            if (r <= l) continue;
            int v = row[px] + (int)(63.75f * (r - l) + 0.5f);
            row[px] = (uint8_t)(v > 255 ? 255 : v);
          }
        }
      }
    }
    penX += ADV[g] * WORD_S;
  }
}

static inline uint16_t blend(uint16_t dst, float r, float g, float b, float a) {
  float dr, dg, db; unpack(dst, dr, dg, db);
  return rgb565(lerpf(dr, r, a), lerpf(dg, g, a), lerpf(db, b, a));
}

// Chrome colour of the wordmark at screen row y, for letters whose top is at `top`
static void wordChrome(int y, float top, float &R, float &G, float &B) {
  float v = clampf((y + 0.5f - top) / (10 * WORD_S), 0, 1);   // 0 = letter top, 1 = baseline
  // chrome bands: bright top, dark "horizon" just below the middle, light bottom
  if (v < 0.48f)      { float k = v / 0.48f;           R = lerpf(250, 168, k); G = lerpf(252, 176, k); B = lerpf(255, 192, k); }
  else if (v < 0.56f) { float k = (v - 0.48f) / 0.08f; R = lerpf(168, 58, k);  G = lerpf(176, 64, k);  B = lerpf(192, 80, k); }
  else                { float k = (v - 0.56f) / 0.44f; R = lerpf(58, 205, k);  G = lerpf(64, 210, k);  B = lerpf(80, 222, k); }
}

// Draw one band of the screen at time t.
static void renderBand(uint16_t *buf, int16_t *zb, uint8_t *cov, uint8_t *shd, int bx, int by, int bw, int bh,
                       float t, const Vtx *vt, const WallCol *wc) {
  for (int i = 0; i < bw * bh; i++) buf[i] = 0;
  if (by < EMB_Y1 && by + bh > EMB_Y0) {
    if (vt) drawEmblem(buf, zb, bx, by, bw, bh, vt, wc);
  }
  if (t >= T_WORD0 && by < TXT_Y1 && by + bh > TXT_Y0) {
    wordCoverage(shd, bx, by, bw, bh, 2.0f, 2.5f);
    wordCoverage(cov, bx, by, bw, bh, 0, 0);
    float wipe = lerpf((float)TXT_X0 - 30, (float)TXT_X1 + 40, smooth((t - T_WORD0) / (T_WORD1 - T_WORD0)));
    float top = WORD_BASE - 10 * WORD_S;
    for (int y = by; y < by + bh; y++) {
      float R, G, B;
      wordChrome(y, top, R, G, B);
      for (int x = bx; x < bx + bw; x++) {
        int i = (y - by) * bw + (x - bx);
        float rx = x + (y - top) * WORD_SHEAR;                      // follow the slant
        float show = clampf((wipe - rx) / 12.0f, 0, 1);
        if (show <= 0) continue;
        if (shd[i]) buf[i] = blend(buf[i], 8, 10, 14, show * shd[i] / 255.0f);
        if (cov[i]) {
          float glow = clampf(1.0f - fabsf(wipe - 6 - rx) / 14.0f, 0, 1);
          float a = show * cov[i] / 255.0f;
          buf[i] = blend(buf[i], lerpf(R, 255, glow), lerpf(G, 255, glow), lerpf(B, 255, glow), a);
        }
      }
    }
  }
  if (t > T_SWEEP0 && t < T_SWEEP1) {
    float pos = lerpf(-90.0f, 420.0f, (t - T_SWEEP0) / (T_SWEEP1 - T_SWEEP0));
    for (int y = by; y < by + bh; y++) {
      for (int x = bx; x < bx + bw; x++) {
        uint16_t &px = buf[(y - by) * bw + (x - bx)];
        if (!px) continue;
        float d = (x + 0.5f * (y - 120)) - pos;
        if (d < -26 || d > 26) continue;
        float k = 1.0f - d * d / (26.0f * 26.0f);
        px = blend(px, 255, 255, 255, 0.8f * k * k);
      }
    }
  }
}

// Run the whole animation. now() returns seconds since start, push() sends
// a block of pixels to the screen, tick() runs once per frame (watchdog on
// the board, frame capture on the Mac). Returns frames drawn, or -1 if
// there wasn't enough memory (then nothing was drawn).
typedef float (*NowFn)();
typedef void  (*PushFn)(int x, int y, uint16_t *pix, int w, int h);
typedef void  (*TickFn)();

static int run(NowFn now, PushFn push, TickFn tick) {
  uint16_t *buf = (uint16_t *)malloc(sizeof(uint16_t) * BA_BUF_W * BA_BAND_H);
  uint8_t  *cov = (uint8_t *)malloc(BA_BUF_W * BA_BAND_H);
  uint8_t  *shd = (uint8_t *)malloc(BA_BUF_W * BA_BAND_H);
  int16_t  *zb  = (int16_t *)malloc(sizeof(int16_t) * BA_BUF_W * BA_BAND_H);
  Vtx      *vt  = (Vtx *)malloc(sizeof(Vtx) * NVTX);
  WallCol  *wc  = (WallCol *)malloc(sizeof(WallCol) * 3 * RING_SEG);
  if (!buf || !cov || !shd || !zb || !vt || !wc) {
    free(buf); free(cov); free(shd); free(zb); free(vt); free(wc);
    return -1;
  }

  bool embFinal = false, wordFinal = false, sweepClean = false;
  int frames = 0;
  for (;;) {
    float t = now();
    bool last = t >= T_END;
    if (last) t = T_END;
    bool doEmb  = !embFinal || (t > T_SWEEP0 && !sweepClean) || last;
    bool doWord = (t >= T_WORD0 && !wordFinal) || (t > T_SWEEP0 && !sweepClean) || last;
    if (doEmb || doWord) {
      if (doEmb) buildEmblem(t, vt, wc);
      if (doEmb) {
        for (int y = EMB_Y0; y < EMB_Y1; y += BA_BAND_H) {
          int h = (EMB_Y1 - y) < BA_BAND_H ? (EMB_Y1 - y) : BA_BAND_H;
          renderBand(buf, zb, cov, shd, EMB_X0, y, EMB_X1 - EMB_X0, h, t, vt, wc);
          push(EMB_X0, y, buf, EMB_X1 - EMB_X0, h);
        }
      }
      if (doWord) {
        for (int y = TXT_Y0; y < TXT_Y1; y += BA_BAND_H) {
          int h = (TXT_Y1 - y) < BA_BAND_H ? (TXT_Y1 - y) : BA_BAND_H;
          renderBand(buf, zb, cov, shd, TXT_X0, y, TXT_X1 - TXT_X0, h, t, 0, 0);
          push(TXT_X0, y, buf, TXT_X1 - TXT_X0, h);
        }
      }
      if (t >= T_SPIN) embFinal = true;
      if (t >= T_WORD1) wordFinal = true;
      if (t >= T_SWEEP1) sweepClean = true;
      frames++;
    }
    tick();
    if (last) break;
  }
  free(buf); free(cov); free(shd); free(zb); free(vt); free(wc);
  return frames;
}

// The finished wordmark (no wipe or shine) with its baseline moved by oy px, drawn
// in bands over rows y0..y1. Used by tools/boot_preview.cpp.
// Returns false (draws nothing) if there isn't enough memory.
typedef void (*PushFn2)(int x, int y, uint16_t *pix, int w, int h);
static bool drawWordmark(float oy, int y0, int y1, PushFn2 push, uint16_t bg) {
  const int bx = TXT_X0, bw = TXT_X1 - TXT_X0;
  uint16_t *buf = (uint16_t *)malloc(sizeof(uint16_t) * bw * BA_BAND_H);
  uint8_t  *cov = (uint8_t *)malloc(bw * BA_BAND_H);
  uint8_t  *shd = (uint8_t *)malloc(bw * BA_BAND_H);
  if (!buf || !cov || !shd) { free(buf); free(cov); free(shd); return false; }
  float top = WORD_BASE + oy - 10 * WORD_S;
  for (int by = y0; by < y1; by += BA_BAND_H) {
    int bh = (y1 - by) < BA_BAND_H ? (y1 - by) : BA_BAND_H;
    for (int i = 0; i < bw * bh; i++) buf[i] = bg;
    wordCoverage(shd, bx, by, bw, bh, 2.0f, 2.5f + oy);
    wordCoverage(cov, bx, by, bw, bh, 0, oy);
    for (int y = by; y < by + bh; y++) {
      float R, G, B;
      wordChrome(y, top, R, G, B);
      for (int x = bx; x < bx + bw; x++) {
        int i = (y - by) * bw + (x - bx);
        if (shd[i]) buf[i] = blend(buf[i], 8, 10, 14, shd[i] / 255.0f);
        if (cov[i]) buf[i] = blend(buf[i], R, G, B, cov[i] / 255.0f);
      }
    }
    push(bx, by, buf, bw, bh);
  }
  free(buf); free(cov); free(shd);
  return true;
}

}  // namespace bootanim
// BOOTANIM_CORE_END

// Board side of the startup animation: time source, pixel push, watchdog.
static uint32_t bootAnimStartMs = 0;
static float bootAnimNow() { return (millis() - bootAnimStartMs) / 1000.0f; }
static void bootAnimPush(int x, int y, uint16_t *pix, int w, int h) { gfx->draw16bitRGBBitmap(x, y, pix, w, h); }
static void bootAnimTick() { esp_task_wdt_reset(); }

void bootAnimation() {
  gfx->fillScreen(0x0000);   // the animation draws on pure black; C_BG would leave boxes around it
  bootAnimStartMs = millis();
  int frames = bootanim::run(bootAnimNow, bootAnimPush, bootAnimTick);
  uint32_t ms = millis() - bootAnimStartMs;
  if (frames < 0) Serial.println("Boot animation skipped: not enough free memory");
  else Serial.printf("Boot animation: %d frames in %lu ms (%.1f fps)\n", frames, (unsigned long)ms,
                     ms ? frames * 1000.0f / ms : 0.0f);
}

#if HAVE_BOOT_VIDEO
// Custom boot video (boot_video_data.h). Serial shows how long it took: about
// 4.6 s means the board kept up with the video's frame rate.
static uint32_t bootVideoMs() { return millis(); }
static void bootVideoIdle() { esp_task_wdt_reset(); delay(1); }
static void bootVideoBacklight(float f) { setBacklight((int)(curBright * f + 0.5f)); }
void bootVideo() {
  gfx->fillScreen(0x0000);
  uint32_t t0 = millis();
  int frames = bootvid::play(BOOT_VIDEO, BOOT_VIDEO_BYTES, bootAnimPush, bootVideoMs, bootVideoIdle,
                              bootVideoBacklight);
  uint32_t ms = millis() - t0;
  if (frames < 0) Serial.printf("Boot video skipped (%d)\n", frames);
  else Serial.printf("Boot video: %d frames in %lu ms (%.1f fps), late %d, slowest %lu ms\n", frames,
                     (unsigned long)ms, ms ? frames * 1000.0f / ms : 0.0f,
                     bootvid::lastLate, (unsigned long)bootvid::lastWorstMs);
}
#endif

// =====================================================================
//  Setup / loop
// =====================================================================
void setup() {
  Serial.begin(115200);
  printIdentity();   // first thing, so the update page can read it right after a reset

  ledcAttach(LED_R, 5000, 8);   // PWM for any colour (rainbow mode)
  ledcAttach(LED_G, 5000, 8);
  ledcAttach(LED_B, 5000, 8);
  setLed(false, false, true);

  // Backlight on PWM so it can dim. Light sensor at max sensitivity: the first
  // analogRead makes the pin an analog channel; only then does the core accept
  // the attenuation setting (setting it first is silently ignored in core 3.x).
  ledcAttach(TFT_BL, 5000, 8);
  setBacklight(curBright);
  analogRead(LDR_PIN);
  analogSetPinAttenuation(LDR_PIN, ADC_0db);
  ldrAvg = analogRead(LDR_PIN);
  if (!gfx->begin()) Serial.println("Display init failed");
#if BOARD_TWO_USB
  // Two-USB board's screen: re-send gamma curve 1 after a switch to curve 2. The
  // init already selects curve 1; the switch re-latches it (CYD community fix).
  bus->beginWrite(); bus->writeC8D8(0x26, 2); bus->endWrite();
  delay(120);
  bus->beginWrite(); bus->writeC8D8(0x26, 1); bus->endWrite();
#endif
  gfx->fillScreen(C_BG);

  touchSPI.begin(TOUCH_CLK, TOUCH_MISO, TOUCH_MOSI, TOUCH_CS);
  ts.begin(touchSPI);
  ts.setRotation(DISPLAY_ROTATION);

#if OBD_LINK == OBD_LINK_BT
  // Start Bluetooth Classic as master (we connect to the adapter)
  SerialBT.begin("4Runner-Dash", true);
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  SerialBT.setPin(OBD_BT_PIN, strlen(OBD_BT_PIN));
#else
  SerialBT.setPin(OBD_BT_PIN);
#endif
#endif

  // Freeze protection: if loop() stops for WATCHDOG_S, the ESP32 restarts itself.
  // CPU0 idle-task watching stays on, as in the core's default config.
  esp_task_wdt_config_t wdt = { .timeout_ms = WATCHDOG_S * 1000, .idle_core_mask = 1, .trigger_panic = true };
  esp_task_wdt_reconfigure(&wdt);
  esp_task_wdt_add(NULL);

  esp_reset_reason_t why = esp_reset_reason();
  recoveredFromFreeze = (why == ESP_RST_TASK_WDT || why == ESP_RST_INT_WDT ||
                         why == ESP_RST_WDT || why == ESP_RST_PANIC);

  loadMaint();
  logReset(why);
  readCrashDump();
  resetReadings();
  Serial.printf("Vehicle profile: %s\n", PROFILE_NAME);
  if (recoveredFromFreeze) {
    Serial.printf("Restarted after a fault (reset reason %d)\n", (int)why);
    splash("Restarted after a freeze", "Readings since then are fresh. Trip max was reset.");
    delay(3000);
  } else {
#if HAVE_BOOT_VIDEO
    bootVideo();                           // skipped after a freeze restart
#else
    if (BOOT_ANIMATION) bootAnimation();   // skipped after a freeze restart
#endif
    splash("Starting...", "");
  }
}

// Reset log: one more start of this kind, saved (checked record). A bad record = start over.
void logReset(esp_reset_reason_t why) {
  bootKind = resetKindOf((int)why);
  if (sbLoad(prefs, sbResets, &resetLog, sizeof resetLog) != (int)sizeof resetLog) memset(&resetLog, 0, sizeof resetLog);
  resetLogAdd(resetLog, bootKind);
  sbSave(prefs, sbResets, &resetLog, sizeof resetLog);
  Serial.printf("Start: %s (reset reason %d), start %u, brownouts %u, freezes %u, crashes %u\n", RESET_KIND_NAMES[bootKind], (int)why,
                resetLog.boots, resetLog.count[RK_BROWNOUT], resetLog.count[RK_FREEZE], resetLog.count[RK_CRASH]);
}

// A crash left a core dump in flash (the ESP32 core writes it; nothing here does): keep its
// summary for INFO and "diag". The dump stays until "crash clear" (or the next crash).
void readCrashDump() {
  crashSummary = "";
#ifndef HAKARI_HOST
  if (esp_core_dump_image_check() != ESP_OK) return;
  esp_core_dump_summary_t *cs = (esp_core_dump_summary_t *)malloc(sizeof(esp_core_dump_summary_t));
  if (cs && esp_core_dump_get_summary(cs) == ESP_OK) {
    char b[200];
    cs->exc_task[sizeof(cs->exc_task) - 1] = 0;
    int n = snprintf(b, sizeof b, "task=%s pc=0x%08lx bt=", cs->exc_task, (unsigned long)cs->exc_pc);
    for (uint32_t i = 0; i < cs->exc_bt_info.depth && i < 8 && n > 0 && n < (int)sizeof b; i++)
      n += snprintf(b + n, sizeof b - n, "%s0x%08lx", i ? "," : "", (unsigned long)cs->exc_bt_info.bt[i]);
    // Which build crashed: first 8 hex of its ELF's SHA-256 (crash_report.py refuses a different ELF)
    if (n > 0 && n < (int)sizeof b) snprintf(b + n, sizeof b - n, " elf=%.8s", (const char *)cs->app_elf_sha256);
    crashSummary = b;
  } else {
    crashSummary = "saved (summary unreadable)";
  }
  free(cs);
#endif
}

// Restarts line for INFO: "12 OK", or the kinds that shouldn't happen ("2 POWER DIP, 1 CRASH");
// shortened ("PWR2 CRS1") if that doesn't fit next to the label
String resetText(uint16_t &c) {
  const ResetKind show[3] = { RK_BROWNOUT, RK_FREEZE, RK_CRASH };
  const char *full[3] = { "POWER DIP", "FREEZE", "CRASH" }, *abbr[3] = { "PWR", "FRZ", "CRS" };
  String a = "", b = "";
  for (int i = 0; i < 3; i++) {
    uint16_t n = resetLog.count[show[i]];
    if (!n) continue;
    String ns = n > 99 ? String("99+") : String(n);
    a += (a.length() ? ", " : "") + ns + " " + full[i];
    b += (b.length() ? " " : "") + String(abbr[i]) + ns;
  }
  if (!a.length()) { c = C_TEXT; return String(resetLog.boots) + " OK"; }
  c = C_WARN;
  return textW(a, 2) <= SCREEN_W - 80 ? a : b;
}

// "diag" over USB: everything a bench check or a support call needs, one key=value per line
void printDiag() {
  printIdentity();
  Serial.printf("DIAG start=%s starts=%u", RESET_KIND_NAMES[bootKind], resetLog.boots);
  for (int k = 0; k < RK_COUNT; k++) Serial.printf(" %s=%u", RESET_KIND_NAMES[k], resetLog.count[k]);
  Serial.printf("\nDIAG last=");
  for (int i = 0; i < RESET_LOG_LAST; i++) {
    int j = (resetLog.head + RESET_LOG_LAST - 1 - i) % RESET_LOG_LAST;
    if (i >= resetLog.boots) break;
    Serial.printf("%s%s", i ? "," : "", RESET_KIND_NAMES[resetLog.last[j] < RK_COUNT ? resetLog.last[j] : RK_OTHER]);
  }
  Serial.printf("\nDIAG supply_holds=%u held_now=%d last_v=%.2f\n", supplyHolds, supplyHeld ? 1 : 0, isnan(supply.last) ? 0.0f : supply.last);
  Serial.printf("DIAG crash=%s\n", crashSummary.length() ? crashSummary.c_str() : "none");
  Serial.printf("DIAG flash_records_bad=%u\n", sbTripLast.bad + sbTripCur.bad + sbPidMask.bad + sbThermo.bad + sbResets.bad);
  Serial.printf("DIAG heap_free=%u heap_min=%u heap_block=%u loop_max_ms=%u adapter_restarts=%u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                (unsigned)(loopMaxUs / 1000), (unsigned)adapterRestarts);
}

// One line the update page looks for. Read-only: it reports, it changes nothing.
void printIdentity() {
  Serial.printf("\nHAKARI fw=%s unit=%s profile=%s\n", FW_VERSION, UNIT_ID, PROFILE_NAME);
}

// Bench test over the USB cable: send "rainbow" (115200 baud) to play one
// rainbow cycle on the back light, whatever the LED mode or connection state.
// Only the USB serial port listens; nothing reaches the truck.
void serialCommands() {
  static String line = "";
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch != '\n' && ch != '\r') { if (line.length() < 32) line += ch; continue; }
    line.trim();
    if (line.equalsIgnoreCase("version")) {
      printIdentity();
    } else if (line.equalsIgnoreCase("diag")) {
      printDiag();
    } else if (line.equalsIgnoreCase("capture on")) {
      // Header for docs/obd-capture-format.md; fill in profile (the file name)/truck/adapter when saving
      Serial.printf("# hakari-capture 1\n# profile: \n# profile-name: %s\n# fw: %s\n# truck: \n# adapter: \n# source: real truck\n", PROFILE_NAME, FW_VERSION);
      obdCap.start(true);
    } else if (line.equalsIgnoreCase("capture off")) {
      obdCap.start(false);
      Serial.println("# capture off");
    } else if (line.equalsIgnoreCase("crash clear")) {
#ifndef HAKARI_HOST
      esp_core_dump_image_erase();
#endif
      crashSummary = "";
      Serial.println("DIAG crash=none (cleared)");
    } else if (line.equalsIgnoreCase("rainbow")) {
      Serial.println("LED: one rainbow cycle");
      uint32_t t0 = millis();
      while (millis() - t0 < RAINBOW_CYCLE_MS) {
        uint8_t r, g, b;
        rainbowRGB(millis() - t0, RAINBOW_CYCLE_MS, RAINBOW_DAY, r, g, b);
        ledRGB(r, g, b);
        esp_task_wdt_reset();
        delay(20);
      }
      setLed(false, false, conn != CS_RUNNING);   // back to normal; updateAlarms takes over when connected
    }
    line = "";
  }
}

void loop() {
  esp_task_wdt_reset();
  // Longest gap between two passes while running, blocking code jobs included (diag).
  // Connecting and adapter set-up block on purpose and aren't counted.
  uint32_t nowUs = micros();
  if (conn == CS_RUNNING && loopLastUs && nowUs - loopLastUs > loopMaxUs) loopMaxUs = nowUs - loopLastUs;
  loopLastUs = (conn == CS_RUNNING) ? nowUs : 0;
  serialCommands();
  updateBrightness();

  switch (conn) {
    case CS_BT_CONNECTING:
#if OBD_LINK == OBD_LINK_WIRED
      conn = CS_ELM_INIT; elmInitFails = 0;   // nothing to pair: straight to the OBD start-up
      return;
#else
      if (pickUntilMs) {                       // pick list up: wait for a tap
        if ((int32_t)(pickUntilMs - millis()) > 0) { pickStep(); return; }
        pickUntilMs = 0;
        lastConnAttempt = 0;                   // nothing picked: search again now
      }
      if (millis() - lastConnAttempt > 3000 || lastConnAttempt == 0) {
        lastConnAttempt = millis();
        if (connectBluetooth()) { conn = CS_ELM_INIT; elmInitFails = 0; }
      }
      return;
#endif

    case CS_ELM_INIT: {
      bool again = quietReinit;                 // set up again mid-drive: no beep
      if (initElm()) {
#if OBD_LINK == OBD_LINK_BT
        rememberAdapter(candidateAddr);        // it answered as an OBD adapter
#endif
        resetReadings();
        conn = CS_RUNNING;
        nextPendingCheckMs = millis() + PENDING_FIRST_S * 1000UL;
        if (!again) beep(1800, 80);
        fullRedraw();
      } else {
        delay(2000);
        // Not an OBD adapter (or not answering): after 3 tries, drop it and search again
        if (!linkUp() || ++elmInitFails >= 3) {
          linkDrop();
          conn = CS_BT_CONNECTING;
          lastConnAttempt = 0;
        }
      }
      return;
    }

    case CS_RUNNING:
      if (!linkUp()) {
        conn = CS_BT_CONNECTING;
        lastConnAttempt = 0;
        resetReadings();
        worstLevel = 0;
        setLed(false, false, !nightNow());   // blue = looking for the adapter (as at power-on)
        return;
      }
      break;
  }

  expireReadings();

  handleTouch();

  // Disarm a MAINT confirm after 5 s
  if (armed >= 0 && millis() - armedAt > 5000) {
    armed = -1;
    if (page == PAGE_MAINT) drawMaintPage(true);
  }

  // Disarm clear after 5 s
  if (clearArmed && millis() - clearArmedAt > 5000) {
    clearArmed = false;
    if (page == PAGE_CODES) drawCodesPage();
  }

  // Every connection: ask the truck which readings it supports (the saved
  // answer may be from another truck; a failed scan keeps the saved one)
  if (pending == PA_NONE && ecuSeen && !scanTried) {
    pending = PA_SCAN;
    scanTried = true;
  }

  // Which protocol did the adapter find? (code reply format; 21D9 or B4 on EXT trucks)
  if (pending == PA_NONE && ecuSeen && !protoKnown && (int32_t)(millis() - protoRetryAt) >= 0) pending = PA_PROTO;

  // Background pending-code check (only once the ECU is answering)
  if (pending == PA_NONE && ecuSeen && (int32_t)(millis() - nextPendingCheckMs) >= 0) {
    pending = PA_AUTO_PENDING;
    nextPendingCheckMs = millis() + PENDING_EVERY_MIN * 60000UL;
  }

  // Key off: only a probe every KEYOFF_PROBE_S (or right after a tap); the
  // background jobs wait for the truck, the driver's own READ/CLEAR still run.
  bool quiet = keyOffQuiet();
  bool userAction = (pending == PA_READ || pending == PA_CLEAR);

  // Blocking code commands only run between PID queries
  if (pending != PA_NONE && !queryInFlight && (!quiet || userAction)) {
    PendingAction a = pending;
    pending = PA_NONE;
    uint32_t jobStart = millis();
    if (a == PA_READ)  doReadCodes();
    if (a == PA_CLEAR) doClearCodes();
    if (a == PA_AUTO_PENDING) doAutoPending();
    if (a == PA_SCAN) doScan();
    if (a == PA_PROTO) doProtoCheck();
    lastBlockEndMs = millis(); lastBlockLenMs = lastBlockEndMs - jobStart;
  } else if (!quiet || queryInFlight || probeNow || millis() - lastSendMs >= KEYOFF_PROBE_S * 500UL) {
    // Two probes per KEYOFF_PROBE_S: the ECU, then the adapter's volts. A tap asks the ECU now;
    // a tap during a probe's wait asks right after it.
    if (!queryInFlight) { if (probeNow) probeVoltsNext = false; probeNow = false; }
    pollStep();
  }

  maybeSaveMaint();
  tripTick(quiet);
  updateStatus();
  drawHeartbeat();
  drawMaintBadge();
  drawPage(false);
  updateAlarms();
}

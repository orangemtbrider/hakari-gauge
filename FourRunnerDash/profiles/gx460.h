// Vehicle profile: Lexus GX460 (2010+, 1UR-FE 4.6 V8, 6-speed automatic, CAN)
// Pick it in local_config.h with:  #include "profiles/gx460.h"
// Every value can be overridden: #define it in local_config.h ABOVE the #include.
#ifdef PROFILE_NAME
#error "Two vehicle profiles picked: keep one #include \"profiles/...\" in local_config.h"
#endif
#define PROFILE_NAME "Lexus GX460 (2010+)"
//
// Engine readings (coolant, RPM, speed, volts, load, trims...) are standard mode 01
// PIDs and work on any CAN truck. Trans temp is the only Toyota-specific request.
//
// Trans temp: Toyota mode 21 PID 82 ("2182") to the engine ECU (header 7E0), the 2010+
// counterpart of the GX470's 21D9. UNVERIFIED on a GX460 for this project (first one:
// 2026-12). What the published sources say (checked 2026-12-13):
//  - ScanGauge X-Gauge list, "2010+": TXD 07E02182 (alternate 07E12182), reading = the
//    first data byte after "61 82", in C + 40 (MTH 00090005FFD8 = F from that):
//    scangauge.com/support/x-gauge-commands/toyota-lexus-scion/
//  - Torque Pro owner write-ups, PID 2182: pan = ((A*256+B)*7/100-400)/10 in F, i.e. the
//    same reading as ScanGauge's (A*256*7/1800 ~ A); a 2013 Land Cruiser owner (same
//    J150-family electronics) reads the torque converter the same way on bytes C,D, and
//    found header 07E0 works where 07E1 gave nothing:
//    forum.ih8mud.com/threads/anyone-know-the-pid-for-trans-temp.900459/ ;
//    toyotanation.com/threads/transmission-temp-pid-for-torquepro.1716419/ ;
//    tacomaworld.com/threads/transmission-fluid-temperature-pids-for-torque-pro-and-now-apple.513531/
//  - So: pan = bytes A,B (0), converter = bytes C,D (2), the 21D9 formula.
// The cold-start self-check (trans_check.h) still guards it: TRANS? until a cold start
// shows the reading tracking the coolant, N/A + TRANS CHECK if it never does. No second
// guess (ALT_SHIFT 0): no source suggests another layout, and a shifted guess reads random
// bytes that could, now and then, win a cold start by chance.
// The dash prints every 2182 reply on the serial monitor for checking a new truck.
#ifndef HEADER_TITLE
#define HEADER_TITLE   "GX460"       // top left of the screen, up to 11 characters
#endif
#ifndef TRANS_SOURCE
#define TRANS_SOURCE   TRANS_TOYOTA_EXT
#endif
#ifndef TOYOTA_EXT_PID
#define TOYOTA_EXT_PID "82"
#endif
#ifndef TOYOTA_EXT_PAN_BYTE
#define TOYOTA_EXT_PAN_BYTE 0        // A
#endif
#ifndef TOYOTA_EXT_TC_BYTE
#define TOYOTA_EXT_TC_BYTE  2        // C
#endif
#ifndef TOYOTA_EXT_ALT_SHIFT
#define TOYOTA_EXT_ALT_SHIFT 0
#endif
#ifndef HERO_LAYOUT
#define HERO_LAYOUT    HERO_TRANS_COOLANT
#endif
#ifndef OIL_INTERVAL_KM
#define OIL_INTERVAL_KM 5000         // Alex's default, not a Lexus figure: set per owner
#endif
// Thermostat check: 1UR-FE thermostat opens at 80-84 C (176-183 F), fully open (10 mm
// lift) by 95 C, per the 2010 GX 460 factory manual (Cooling System > Thermostat >
// Testing and Inspection). The learned threshold (thermo_learn.h) still adapts within it.
#ifndef THERMO_OK_C
#define THERMO_OK_C    80
#endif
#ifndef THERMO_OK_MAX_C
#define THERMO_OK_MAX_C 84
#endif

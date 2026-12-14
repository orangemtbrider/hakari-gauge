// Vehicle profile: 4Runner 4th gen V6 (2003-2009, 1GR-FE)
// Pick it in local_config.h with:  #include "profiles/4runner_4thgen_v6.h"
// Every value can be overridden: #define it in local_config.h ABOVE the #include.
#ifdef PROFILE_NAME
#error "Two vehicle profiles picked: keep one #include \"profiles/...\" in local_config.h"
#endif
#define PROFILE_NAME "4Runner 4th gen V6 (2003-09)"
//
// Trans temp works like the V8 profile: on a 2005+ CAN truck, Toyota mode 21 PID D9 to
// the engine ECU (header 7E0); on a 2003-04 truck (ISO/KWP), mode 01 PID B4. The dash
// picks which by itself from the protocol. NEITHER is verified on a V6: nobody has
// reported either one working on a 4th-gen V6 for this project. The cold-start
// self-check (trans_check.h) guards both: until a cold start confirms the reading the
// card says TRANS?, and a reading that doesn't match the coolant on two cold starts
// shows N/A and a TRANS CHECK badge instead of a number. A V6 that doesn't answer at
// all shows N/A, as on any truck.
#ifndef HEADER_TITLE
#define HEADER_TITLE   "4RUNNER"       // top left of the screen, up to 11 characters
#endif
#ifndef TRANS_SOURCE
#define TRANS_SOURCE   TRANS_TOYOTA_EXT
#endif
#ifndef HERO_LAYOUT
#define HERO_LAYOUT    HERO_TRANS_COOLANT
#endif
#ifndef OIL_INTERVAL_KM
#define OIL_INTERVAL_KM 5000         // Alex's default, not a Toyota figure: set per owner
#endif
// Thermostat: 1GR-FE valve opening temperature 80 to 84 C (176 to 183 F), valve lift
// 8 mm or more at 95 C (Toyota 4Runner GRN210/215 repair manual, "1GR-FE Cooling -
// Service Data"). The check starts at 80 C and, after 8 normal trips, learns this
// truck's warm level and raises the threshold to at most 84 C (thermo_learn.h).
#ifndef THERMO_OK_C
#define THERMO_OK_C    80           // 1GR-FE thermostat starts to open (repair manual, above)
#endif
#ifndef THERMO_OK_MAX_C
#define THERMO_OK_MAX_C 84          // top of the opening range: the learned threshold's ceiling
#endif

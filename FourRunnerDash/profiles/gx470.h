// Vehicle profile: Lexus GX470 (2005+ CAN)
// Pick it in local_config.h with:  #include "profiles/gx470.h"
// Every value can be overridden: #define it in local_config.h ABOVE the #include.
#ifdef PROFILE_NAME
#error "Two vehicle profiles picked: keep one #include \"profiles/...\" in local_config.h"
#endif
#define PROFILE_NAME "Lexus GX470 (2005+ CAN)"
//
// Trans temp: Toyota mode 21 PID D9 to the engine ECU (header 7E0), pan and torque
// converter in one reply. UNVERIFIED on a truck: see TRANS_TOYOTA_EXT in the sketch
// for the sources. A 2003-04 GX (ISO/KWP, not CAN) gets mode 01 PID B4 instead,
// which GX owners report working; the dash picks this by itself from the protocol.
#ifndef HEADER_TITLE
#define HEADER_TITLE   "GX470"       // top left of the screen, up to 11 characters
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
#ifndef THERMO_OK_C
#define THERMO_OK_C    80           // 2UZ-FE thermostat opens 80-84 C (2UZ-FE repair manual RM630E, service data)
#endif
#ifndef THERMO_OK_MAX_C
#define THERMO_OK_MAX_C 84          // top of that opening range: the learned threshold's ceiling (thermo_learn.h)
#endif

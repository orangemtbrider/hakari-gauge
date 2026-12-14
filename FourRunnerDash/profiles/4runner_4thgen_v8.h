// Vehicle profile: 4Runner 4th gen V8 (2005+ CAN)
// Pick it in local_config.h with:  #include "profiles/4runner_4thgen_v8.h"
// Every value can be overridden: #define it in local_config.h ABOVE the #include.
#ifdef PROFILE_NAME
#error "Two vehicle profiles picked: keep one #include \"profiles/...\" in local_config.h"
#endif
#define PROFILE_NAME "4Runner 4th gen V8 (2005+ CAN)"
//
// Same engine (2UZ-FE) and gearbox family (A750) as the GX470. Trans temp: Toyota
// mode 21 PID D9 to the engine ECU (header 7E0). UNVERIFIED on a truck: see
// TRANS_TOYOTA_EXT in the sketch for the sources. 2003-04 trucks (ISO/KWP) fall back
// to mode 01 PID B4, which nobody has reported working on a 2003-04 V8 4Runner.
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
#ifndef THERMO_OK_C
#define THERMO_OK_C    80           // 2UZ-FE thermostat opens 80-84 C (2UZ-FE repair manual RM630E, service data)
#endif
#ifndef THERMO_OK_MAX_C
#define THERMO_OK_MAX_C 84          // top of that opening range: the learned threshold's ceiling (thermo_learn.h)
#endif

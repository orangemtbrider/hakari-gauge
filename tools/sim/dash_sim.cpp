// Dash simulator: runs the sketch's real drawing code (and the real GFX library)
// on the Mac and saves what the 320x240 screen would show.
// build_sim.sh compiles it; nothing here goes onto the board.
//
//   dash_sim OUTDIR              one PPM picture per screen + screens.rgb565
//   dash_sim --raw               all screens, RGB565, to stdout (for the customizer)
//   dash_sim --list              screen names, one per line
// With a runtime-theme build, add  --theme FILE  (a theme.h to read the look from).
#include "sketch.cpp"

uint16_t sim::fb[240][320];
HardwareSerialStub Serial;
static uint32_t simNow = 100000;
uint32_t millis() { return simNow; }

#ifdef THEME_RUNTIME
#include <map>
#include <fstream>
#include <sstream>
namespace simtheme {
static std::map<std::string, std::string> vals;
static std::map<std::string, long> nums;
long num(const char *k) {
  auto it = nums.find(k);
  if (it == nums.end()) { fprintf(stderr, "theme: missing %s\n", k); exit(3); }
  return it->second;
}
const char *str(const char *k) {
  auto it = vals.find(k);
  if (it == vals.end()) { fprintf(stderr, "theme: missing %s\n", k); exit(3); }
  return it->second.c_str();
}
// Reads "#define NAME value" lines: numbers (0x.. or decimal) or "quoted text"
static void load(const char *path) {
  std::ifstream f(path);
  if (!f) { fprintf(stderr, "theme: can't read %s\n", path); exit(3); }
  std::string line;
  while (std::getline(f, line)) {
    std::istringstream in(line);
    std::string def, name;
    if (!(in >> def >> name) || def != "#define") continue;
    std::string rest;
    std::getline(in, rest);
    size_t a = rest.find_first_not_of(" \t");
    if (a == std::string::npos) continue;
    if (rest[a] == '"') {
      size_t b = rest.find('"', a + 1);
      if (b == std::string::npos) continue;
      vals[name] = rest.substr(a + 1, b - a - 1);
    } else {
      nums[name] = strtol(rest.c_str() + a, nullptr, 0);
    }
  }
}
}  // namespace simtheme
#endif

// ---- Sample truck state for each screen ---------------------------------
static void setReading(PidId id, float v) {
  rd[id].value = v; rd[id].valid = true; rd[id].unsupported = false; rd[id].alarmLatch = 0;
  rd[id].lastGoodMs = millis();                 // fresh, or speed and RPM would show "--" (overdue)
}

static void baseState() {
  resetReadings();
  conn = CS_RUNNING; ecuSeen = true; consecutiveFails = 0;
  heartbeatOn = true;
  scanned = true; pidMask[0] = pidMask[1] = pidMask[2] = 0xFFFFFFFF;
  dtcCount = 0; pendCount = 0;
  for (auto &c : dtcCodes) c = ""; for (auto &c : pendCodes) c = "";
  codesMsg = "Tap READ with the key ON.";
  ff = { false, "", -1, -999, -1, -1, -999 };
  odoKnown = true; odoM = 312450e3; oilAtM = 308000000UL;
  heatSec = 95 * 60; thermo = TH_OK; tripMaxCoolant = 88; driveMs = 9 * 60000UL;
  ftSeen[0] = ftSeen[1] = true; ftFlag[0] = ftFlag[1] = false;
  keyOnV = 12.6f; chargeV = 14.1f; dimMode = DIM_AUTO; ldrNight = false; ldrAvg = 42;
  keypad = KP_NONE; kpEntry = ""; armed = -1; clearArmed = false;
  maintMsg = ""; infoMsg = "";
  tripMaxTrans = 86; trendDir = 0; minsToHot = -1; hotTarget = 0;
  setReading(P_TRANS, 82); setReading(P_COOLANT, 88); setReading(P_RPM, 760);
  setReading(P_SPEED, 0); setReading(P_VOLTS, 14.2f); setReading(P_IAT, 9);
  setReading(P_STFT1, 2.3f); setReading(P_LTFT1, -3.1f); setReading(P_STFT2, 1.6f);
  setReading(P_LTFT2, 4.7f); setReading(P_TPS, 14); setReading(P_LOAD, 23);
  nearbyCount = 0; pickUntilMs = 0;
}

static void showPage(Page p) { page = p; fullRedraw(); }

struct Screen { const char *name; void (*draw)(); };
static const Screen SCREENS[] = {
  { "MAIN", [] { trendDir = 1; showPage(PAGE_MAIN); } },
  { "MAIN alarms", [] {
      setReading(P_TRANS, 108); setReading(P_COOLANT, 112); setReading(P_RPM, 2400);
      tripMaxTrans = 108; trendDir = 1; minsToHot = 4; hotTarget = TRANS_CRIT_C;
      showPage(PAGE_MAIN); } },
  { "FUEL", [] { setReading(P_LTFT2, 11.7f); setReading(P_MAF, 9.8f); setReading(P_ECON, 13.4f);
                 setReading(P_TRIPECON, 14.8f); tripEconM = 42300; showPage(PAGE_FUEL); } },
  { "CODES", [] {
      dtcCount = 2; dtcCodes[0] = "P0420"; dtcCodes[1] = "P0171";
      pendCount = 1; pendCodes[0] = "P0300";
      codesMsg = "Look codes up before clearing.";
      ff = { true, "P0420", 2150, 90, 87, 34, 3.1f };
      showPage(PAGE_CODES); } },
  { "MAINT", [] { showPage(PAGE_MAINT); } },
  { "KEYPAD", [] { keypad = KP_ODO; kpEntry = "312450"; showPage(PAGE_MAINT); } },
  { "INFO", [] { showPage(PAGE_INFO); } },
  { "CONNECTING", [] { splash("Connecting...", "Looking for " OBD_BT_NAME); } },
  { "PICK LIST", [] {
      nearbyCount = 2;
      nearbyName[0] = "OBDII";          nearbyAddr[0] = "00:1d:a5:12:34:56";
      nearbyName[1] = "BT-FM TRANSMIT"; nearbyAddr[1] = "41:42:00:00:00:01";
      showPickList("Adapter not found by name."); } },
};
static const int N_SCREENS = sizeof(SCREENS) / sizeof(SCREENS[0]);

static void writePpm(const std::string &path) {
  FILE *f = fopen(path.c_str(), "wb");
  if (!f) { fprintf(stderr, "can't write %s\n", path.c_str()); exit(1); }
  fprintf(f, "P6\n320 240\n255\n");
  for (int y = 0; y < 240; y++)
    for (int x = 0; x < 320; x++) {
      uint16_t c = sim::fb[y][x];   // RGB565 expanded the way boot_preview does
      unsigned char p[3] = { (unsigned char)(((c >> 11) & 31) * 255 / 31),
                             (unsigned char)(((c >> 5) & 63) * 255 / 63),
                             (unsigned char)((c & 31) * 255 / 31) };
      fwrite(p, 1, 3, f);
    }
  fclose(f);
}

int main(int argc, char **argv) {
  const char *outDir = nullptr;
  bool raw = false;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--list") { for (auto &s : SCREENS) printf("%s\n", s.name); return 0; }
    else if (a == "--raw") raw = true;
    else if (a == "--theme" && i + 1 < argc) {
#ifdef THEME_RUNTIME
      simtheme::load(argv[++i]);
#else
      fprintf(stderr, "--theme needs the runtime-theme build\n"); return 2;
#endif
    } else outDir = argv[i];
  }
  if (!raw && !outDir) { fprintf(stderr, "usage: dash_sim OUTDIR | --raw | --list [--theme FILE]\n"); return 2; }

  gfx->begin();
  std::string all;
  for (int i = 0; i < N_SCREENS; i++) {
    memset(sim::fb, 0xA5, sizeof sim::fb);   // junk, so anything left undrawn shows up
    baseState();
    SCREENS[i].draw();
    if (raw) all.append((const char *)sim::fb, sizeof sim::fb);
    else {
      char name[64];
      snprintf(name, sizeof name, "%02d_%s.ppm", i + 1, SCREENS[i].name);
      for (char *p = name; *p; p++) if (*p == ' ') *p = '_';
      writePpm(std::string(outDir) + "/" + name);
      all.append((const char *)sim::fb, sizeof sim::fb);
    }
  }
  if (raw) fwrite(all.data(), 1, all.size(), stdout);
  else {
    FILE *f = fopen((std::string(outDir) + "/screens.rgb565").c_str(), "wb");
    if (f) { fwrite(all.data(), 1, all.size(), f); fclose(f); }
  }
  return 0;
}

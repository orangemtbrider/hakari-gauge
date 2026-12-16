#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cctype>
#include <algorithm>
#include <cstring>
#include <strings.h>
#include <cmath>
struct String { std::string s; String(){} String(const char*c):s(c){} String(const std::string&x):s(x){}
  String operator+(const char*c) const {return String(s+c);} String operator+(const String&o) const {return String(s+o.s);}
  void toUpperCase(){ for(auto&c:s) c=toupper(c);} void replace(const char*a,const char*b){ std::string A(a),B(b); size_t p=0; while((p=s.find(A,p))!=std::string::npos){ s.replace(p,A.size(),B); p+=B.size(); } }
  unsigned length() const {return s.size();} char operator[](unsigned i) const {return s[i];} String& operator+=(char c){s+=c;return *this;}
  String substring(unsigned a,unsigned b) const {return String(s.substr(a,b-a));} bool operator==(const char*c) const {return s==c;} bool operator==(const String&o) const {return s==o.s;} const char* c_str() const {return s.c_str();} };
#define MAX_CODES 16
#include "font_smooth.h"
#include "fns.inc"
int fails=0;
void check(const char*name,const char*payload,const char*id,const char*expect){ String out[MAX_CODES]; int n; if(!parseCodes(payload,id,out,n)){ fails++; printf("FAIL %-34s rejected as not an answer\n", name); return; } std::string got; for(int i=0;i<n;i++){ if(i) got+=","; got+=out[i].s;} bool ok=got==expect; if(!ok) fails++; printf("%s %-34s got [%s] want [%s]\n", ok?"PASS":"FAIL", name, got.c_str(), expect); }
int main(){
  check("one stored code", "430171000000000000", "43", "P0171");          
  check("three in one frame", "43017101740300", "43", "P0171,P0174,P0300");
  check("two frames joined", "4301710174030043042000000000", "43", "P0171,P0174,P0300,P0420");
  check("none (all padding)", "43000000000000", "43", "");
  check("pending frame", "47030000000000", "47", "P0300");
  check("SEARCHING prefix", "SEARCHING...43044000000000", "43", "P0440");
  check("BUSINIT prefix", "BUSINIT:...OK43113500000000", "43", "P1135");
  check("C/B/U codes", "43412381240000", "43", "C0123,B0124");
  check("short last frame, whole codes", "430171", "43", "P0171");
  check("duplicate removed", "4301710171000043017100000000", "43", "P0171");
  // --- CAN (ISO 15765) code replies carry a count byte after 43/47 (GX470, 4th-gen V8)
  { auto canCheck = [&](const char*name,const char*payload,const char*id,const char*expect,bool wantOk){
      String out[MAX_CODES]; int n=0; bool ok=parseCodes(payload,id,out,n,true);
      std::string got; for(int i=0;i<n;i++){ if(i) got+=","; got+=out[i].s; }
      bool pass = ok==wantOk && (!ok || got==expect); if(!pass) fails++;
      printf("%s CAN %-30s ok=%d got [%s] want [%s]\n", pass?"PASS":"FAIL", name, ok, got.c_str(), expect); };
    canCheck("one code", "43010133", "43", "P0133", true);
    canCheck("no codes", "4300", "43", "", true);
    canCheck("three codes (multi-frame)", "4303030101330300", "43", "P0301,P0133,P0300", true);
    canCheck("two ECUs", "43010171" "43010420", "43", "P0171,P0420", true);
    canCheck("pending", "47010440", "47", "P0440", true);
    canCheck("cut off", "430201", "43", "", false);
    canCheck("refused", "7F0311", "43", "", false);
    }
  // --- maskHasPid: real-style 0100 reply bytes BE 3E B8 11
  { uint32_t m[3] = { 0xBE3EB811u, 0, 0 };
    struct { uint8_t pid; bool want; } c[] = { {0x01,true},{0x02,false},{0x04,true},{0x05,true},{0x0C,true},
      {0x0D,true},{0x10,false},{0x11,true},{0x1C,true},{0x20,true},{0x21,false},{0x00,true},{0xB4,true} };
    for (auto &k : c) { bool got = maskHasPid(m, k.pid); if (got != k.want) fails++;
      printf("%s maskHasPid 0x%02X                     got %d want %d\n", got==k.want?"PASS":"FAIL", k.pid, got, k.want); } }
  // --- hexAfter: freeze frame replies (spaces already stripped by ELMduino)
  { uint8_t b[4]; bool ok;
    ok = hexAfter("420C001AF8", "420C00", 2, b) && ((b[0]<<8|b[1])/4) == 1726;
    if(!ok) fails++; printf("%s hexAfter freeze-frame RPM\n", ok?"PASS":"FAIL");
    ok = hexAfter("SEARCHING...4105B4", "4105", 1, b) && b[0]==0xB4;
    if(!ok) fails++; printf("%s hexAfter with SEARCHING prefix\n", ok?"PASS":"FAIL");
    ok = !hexAfter("420C001A", "420C00", 2, b);
    if(!ok) fails++; printf("%s hexAfter short reply rejected\n", ok?"PASS":"FAIL");
    ok = !hexAfter("NODATA", "420200", 2, b);
    if(!ok) fails++; printf("%s hexAfter missing header rejected\n", ok?"PASS":"FAIL");
    ok = hexAfter("4100BE3EB811", "4100", 4, b) && b[0]==0xBE && b[3]==0x11;
    if(!ok) fails++; printf("%s hexAfter 4-byte support mask\n", ok?"PASS":"FAIL"); }
  // --- slopePerMin: trans rising 2 C/min, sampled every 2.5 s, with +/-1 C integer noise
  { uint32_t t[40]; float v[40];
    for (int i=0;i<40;i++){ t[i]=100000+i*2500; v[i]=roundf(90 + 2.0f*(i*2.5f/60) + ((i%3)-1)); }
    float r = slopePerMin(t,v,40); bool ok = fabsf(r-2.0f) < 0.3f; if(!ok) fails++;
    printf("%s slopePerMin rising 2 C/min           got %.2f\n", ok?"PASS":"FAIL", r);
    for (int i=0;i<40;i++) v[i]=95; r = slopePerMin(t,v,40); ok = fabsf(r) < 0.01f; if(!ok) fails++;
    printf("%s slopePerMin steady                   got %.2f\n", ok?"PASS":"FAIL", r);
    for (int i=0;i<40;i++) v[i]=110 - 1.0f*(i*2.5f/60); r = slopePerMin(t,v,40); ok = fabsf(r+1.0f) < 0.05f; if(!ok) fails++;
    printf("%s slopePerMin cooling 1 C/min          got %.2f\n", ok?"PASS":"FAIL", r);
    uint32_t tw[3] = {0xFFFFF000u, 0xFFFFFFFFu, 0x00000FFFu}; float vw[3] = {100,101,102};   // millis() wraparound
    r = slopePerMin(tw,vw,3); ok = r > 0; if(!ok) fails++;
    printf("%s slopePerMin across millis() rollover got %.1f\n", ok?"PASS":"FAIL", r); }
  // --- parseCodes must NOT report "no codes" for anything that isn't a real answer (review M1)
  { struct { const char *p, *id; } bad[] = { {"43017100000000","47"} /* stored frame, asked for pending */,
      {"7F0312","43"}, {"","43"}, {"LVRESET","43"}, {"BUFFERFULL","43"}, {"4301","43"}, {"SEARCHING...7F0712","47"}, {"?","43"} };
    for (auto &k : bad) { String out[MAX_CODES]; int n = 99; bool ok = !parseCodes(k.p, k.id, out, n); if(!ok) fails++;
      printf("%s parseCodes rejects [%s] as %s\n", ok?"PASS":"FAIL", k.p, k.id); } }
  // --- clearConfirmed: only a real "44" counts as cleared (review M2)
  { struct { const char *p; bool want; } c[] = { {"44",true},{"SEARCHING...44",true},{"BUSINIT:...OK44",true},
      {"7F0422",false},{"",false},{"?",false},{"NODATA",false} };
    for (auto &k : c) { bool got = clearConfirmed(k.p); if (got != k.want) fails++;
      printf("%s clearConfirmed [%s] got %d want %d\n", got==k.want?"PASS":"FAIL", k.p, got, k.want); } }
  // --- decodeReply: header-checked decode for every reading (review C2, M6)
  { struct { const char *name; uint8_t fmt; const char *hdr; int n; const char *p; int want; float v; } c[] = {
      {"coolant 83 C",            F_TEMP,  "4105", 1, "41057B",              1,  83},
      {"coolant after SEARCHING", F_TEMP,  "4105", 1, "SEARCHING...41057B",  1,  83},
      {"coolant gets RPM frame",  F_TEMP,  "4105", 1, "410C0C80",            0,   0},
      {"coolant gets '?'",        F_TEMP,  "4105", 1, "?",                   0,   0},
      {"coolant gets LVRESET",    F_TEMP,  "4105", 1, "LVRESET",             0,   0},
      {"coolant gets BUFFERFULL", F_TEMP,  "4105", 1, "BUFFERFULL",          0,   0},
      {"speed gets coolant frame",F_RAW,   "410D", 1, "41057B",              0,   0},
      {"speed 60",                F_RAW,   "410D", 1, "410D3C",              1,  60},
      {"speed, late RPM glued on",F_RAW,   "410D", 1, "410C410D410D3C",      0,   0},
      {"speed, late coolant first",F_RAW,  "410D", 1, "41057B410D3C",        0,   0},
      {"speed from two ECUs",     F_RAW,   "410D", 1, "410D3C410D3C",        1,  60},
      {"speed after BUS INIT",    F_RAW,   "410D", 1, "BUSINIT:...OK410D3C", 1,  60},
      {"speed with echo on",      F_RAW,   "410D", 1, "010D1410D3C",         0,   0},
      {"speed frame too long",    F_RAW,   "410D", 1, "410D3C00",            0,   0},
      {"rpm, late reply first",   F_RPM,   "410C", 2, "410D3C410C1AF8",      0,   0},
      {"speed, refusal first",    F_RAW,   "410D", 1, "7F0112410D3C",        1,  60},
      {"speed, refusal after",    F_RAW,   "410D", 1, "410D3C7F0112",        1,  60},
      {"speed, refusal only",     F_RAW,   "410D", 1, "7F0112",              0,   0},
      {"speed, cut-off refusal",  F_RAW,   "410D", 1, "7F01410D3C",          0,   0},
      {"rpm 1726",                F_RPM,   "410C", 2, "410C1AF8",            1, 1726},
      {"rpm cut short",           F_RPM,   "410C", 2, "410C1A",              0,   0},
      {"trans 100 C",             F_TRANS, "41B4", 1, "41B48C",              1, 100},
      {"trans raw 00 = no data",  F_TRANS, "41B4", 1, "41B400",             -1,   0},
      {"LTFT +10.2%",             F_TRIM,  "4107", 1, "41078D",              1, 10.16f},
      {"throttle 100%",           F_PCT,   "4111", 1, "4111FF",              1, 100},
      {"volts 12.6",              F_VOLTS, "",     0, "12.6V",               1, 12.6f},
      {"volts with echo",         F_VOLTS, "",     0, "ATRV14.1V",           1, 14.1f},
      {"volts gets '?'",          F_VOLTS, "",     0, "?",                   0,   0},
      {"volts gets empty",        F_VOLTS, "",     0, "",                    0,   0},
      {"volts gets late PID",     F_VOLTS, "",     0, "410C1AF8",            0,   0},
      {"volts without V",         F_VOLTS, "",     0, "12.6",                0,   0} };
    for (auto &k : c) { float v = -1; int got = decodeReply(k.fmt, k.hdr, k.n, k.p, v);
      bool ok = got == k.want && (got != 1 || fabsf(v - k.v) < 0.05f); if(!ok) fails++;
      printf("%s decodeReply %-24s got %d (%.2f) want %d (%.2f)\n", ok?"PASS":"FAIL", k.name, got, got==1?v:0, k.want, k.v); } }
  // --- newPress: one held press = one tap (review C1)
  { uint32_t seen = 0; bool down = false; int taps = 0;
    for (uint32_t t = 1000; t < 3000; t += 10) taps += newPress(true, t, seen, down);          // held 2 s
    bool ok = taps == 1; if(!ok) fails++; printf("%s newPress: 2 s hold = %d tap(s), want 1\n", ok?"PASS":"FAIL", taps);
    for (uint32_t t = 3000; t < 3030; t += 10) taps += newPress(false, t, seen, down);         // 30 ms dropout
    for (uint32_t t = 3030; t < 3300; t += 10) taps += newPress(true, t, seen, down);          // still the same press
    ok = taps == 1; if(!ok) fails++; printf("%s newPress: brief dropout mid-press = %d tap(s), want 1\n", ok?"PASS":"FAIL", taps);
    for (uint32_t t = 3300; t < 3420; t += 10) taps += newPress(false, t, seen, down);         // lifted 120 ms
    for (uint32_t t = 3420; t < 3500; t += 10) taps += newPress(true, t, seen, down);          // second press
    ok = taps == 2; if(!ok) fails++; printf("%s newPress: lift + press again = %d tap(s), want 2\n", ok?"PASS":"FAIL", taps); }
  // --- nearbyLine: the Bluetooth scan list fits the 320 px screen (53 chars at size 1)
  { struct { const char *n, *a, *want; } c[] = {
      {"OBDII", "00:1D:A5:12:34:56", "OBDII  00:1D:A5:12:34:56"},
      {"", "00:1D:A5:12:34:56", "(no name)  00:1D:A5:12:34:56"},
      {"A Very Long Bluetooth Device Name", "00:1D:A5:12:34:56", "A Very Long Bluetooth D~  00:1D:A5:12:34:56"} };
    for (auto &k : c) { std::string got = nearbyLine(k.n, k.a).s; bool ok = got == k.want && got.size() <= 53; if(!ok) fails++;
      printf("%s nearbyLine [%s] (%zu chars)\n", ok?"PASS":"FAIL", got.c_str(), got.size()); } }
  // --- isObdName: finds the VP11 whatever its capitals, never the FM transmitter
  { struct { const char *n; bool want; } c[] = { {"OBDII",true},{"OBDii",true},{"obdii",true},{"VEEPEAK",true},{"OBD2",true},
      {"FMtrans",false},{"",false},{"OBDII-2",false},{"My OBDII",false} };
    for (auto &k : c) { bool got = isObdName(k.n); if (got != k.want) fails++;
      printf("%s isObdName [%s] got %d want %d\n", got==k.want?"PASS":"FAIL", k.n, got, k.want); } }
  // --- pickRowAt: taps on the Bluetooth pick list land on the right row (rows y 34-75, 80-121, ...)
  { struct { int y, count, want; } c[] = { {20,2,-1},{34,2,0},{75,2,0},{77,2,-1},{80,2,1},{121,2,1},{130,2,-1},{130,3,2},{213,4,3},{230,4,-1} };
    for (auto &k : c) { int got = pickRowAt(k.y, k.count); if (got != k.want) fails++;
      printf("%s pickRowAt y=%d of %d rows got %d want %d\n", got==k.want?"PASS":"FAIL", k.y, k.count, got, k.want); } }
  // --- Smooth font: colour blend, glyph lookup, and widths that must fit the cards
  { struct { uint16_t bg, fg; int a; uint16_t want; } c[] = { {0x0000,0xFFFF,0,0x0000},{0x0000,0xFFFF,15,0xFFFF},
      {0x0000,0xFFFF,7,(uint16_t)((14<<11)|(29<<5)|14)},{0xF800,0x001F,-3,0xF800},{0x10C4,0xF7BF,20,0xF7BF} };
    for (auto &k : c) { uint16_t got = blend565(k.bg, k.fg, k.a); if (got != k.want) fails++;
      printf("%s blend565 %04X->%04X a=%d got %04X want %04X\n", got==k.want?"PASS":"FAIL", k.bg, k.fg, k.a, got, k.want); } }
  { bool ok = glyphFor(FONT_SMALL,'a') == glyphFor(FONT_SMALL,'A') && glyphFor(FONT_SMALL,'A')
              && !glyphFor(FONT_BIG,'Z') && glyphFor(FONT_MED,'\xb0') && glyphFor(FONT_BIG,'\xb0') && !glyphFor(FONT_MED,0);
    if (!ok) fails++; printf("%s glyphFor: lower case maps to capitals, degree sign present, missing chars null\n", ok?"PASS":"FAIL"); }
  { const SFont *f[2] = { &FONT_MED, &FONT_MED }; const char ch[2] = { 'C', 'F' }; bool ok = true;   // units after a hero temp
    for (int i = 0; i < 2; i++) if (!glyphFor(*f[i], ch[i])) ok = false;
    if (!ok) fails++; printf("%s glyphFor: FONT_MED has C and F for the temperature unit\n", ok?"PASS":"FAIL"); }
  { struct { const SFont *f; const char *s; int track, want; } c[] = { {&FONT_MED,"8",0,10},{&FONT_MED,"88",0,20},
      {&FONT_MED,"88",2,22},{&FONT_MED,"",0,0},{&FONT_BIG,"Z",0,48/3} };
    for (auto &k : c) { int got = smoothWidth(*k.f, k.s, k.track); if (got != k.want) fails++;
      printf("%s smoothWidth [%s] track %d got %d want %d\n", got==k.want?"PASS":"FAIL", k.s, k.track, got, k.want); } }
  // hero number area is 122 px from the pen start; strip cells 70 px
  { const char *hero[] = { "150", "-40", "302", "N/A", "--" };
    for (auto s : hero) { int w = smoothWidth(FONT_BIG, s, 0) + 3 + smoothWidth(FONT_MED, "\xb0" "F", 0); bool ok = w <= 122; if (!ok) fails++;
      printf("%s hero temp [%s] with unit is %d px (max 122)\n", ok?"PASS":"FAIL", s, w); }
    const char *trim[] = { "-25.0", "+99.2", "-100" }   /* formatValue drops the decimal at +-100 */;
    for (auto s : trim) { int w = smoothWidth(FONT_BIG, s, 0); bool ok = w <= 122; if (!ok) fails++;
      printf("%s hero trim [%s] is %d px (max 122)\n", ok?"PASS":"FAIL", s, w); }
    const char *strip[] = { "-100%", "-99.9%", "6999", "18.0", "-40\xb0", "N/A", "100%" };
    for (auto s : strip) { int w = smoothWidth(FONT_MED, s, 0); bool ok = w <= 70; if (!ok) fails++;
      printf("%s strip [%s] is %d px (max 70)\n", ok?"PASS":"FAIL", s, w); } }
  // --- rainbowRGB: colour wheel for the back light (6 s cycle, full and night brightness)
  { struct { uint32_t ms; uint8_t lvl, r, g, b; } c[] = { {0,255,255,0,0},{1000,255,255,255,0},{2000,255,0,255,0},
      {3000,255,0,255,255},{4000,255,0,0,255},{5000,255,255,0,255},{6000,255,255,0,0},{500,255,255,127,0},
      {2000,40,0,40,0},{4294967295u,255,255,0,180} /* 2^32-1 ms = 5295 ms into the cycle */ };
    for (auto &k : c) { uint8_t r, g, b; rainbowRGB(k.ms, 6000, k.lvl, r, g, b);
      bool ok = abs(r - k.r) <= 1 && abs(g - k.g) <= 1 && abs(b - k.b) <= 1 && (r + g + b > 0); if (!ok) fails++;
      printf("%s rainbowRGB %ums lvl %d got %d,%d,%d want %d,%d,%d\n", ok?"PASS":"FAIL", k.ms, k.lvl, r, g, b, k.r, k.g, k.b); } }
  // --- MAF reading: (256A + B) / 100 g/s
  { float v = -1; int got = decodeReply(F_MAF, "4110", 2, "41100190", v); bool ok = got == 1 && fabsf(v - 4.0f) < 0.001f; if(!ok) fails++;
    printf("%s decodeReply MAF 0x0190 = 4.00 g/s     got %d (%.2f)\n", ok?"PASS":"FAIL", got, v);
    got = decodeReply(F_MAF, "4110", 2, "411001", v); ok = got == 0; if(!ok) fails++;
    printf("%s decodeReply MAF cut short rejected    got %d\n", ok?"PASS":"FAIL", got); }
  // --- Toyota 21D9 trans temps: data bytes after 61D9, E,F = pan, G,H = converter, C = value/256 - 40
  { struct { const char *name, *p; int want; float pan, tc; } c[] = {
      {"pan 79.5, converter 89.9","61D900000000780082800000", 2, 79.467f, 89.920f},
      {"after SEARCHING",         "SEARCHING...61D90000000078008280", 2, 79.467f, 89.920f},
      {"short reply: pan only",   "61D9000000007800",         1, 79.467f, 0},
      {"converter all zero",      "61D9000000007800000000",   1, 79.467f, 0},
      {"pan all zero = no data",  "61D9000000000000",         -1, 0, 0},
      {"refusal 7F2112",          "7F2112",                   0, 0, 0},
      {"mode 01 reply",           "41B48C",                   0, 0, 0},
      {"too short for pan",       "61D900000000",             0, 0, 0},
      {"empty",                   "",                         0, 0, 0} };
    for (auto &k : c) { float pan = -999, tc = -999; int got = decodeToyotaExt(k.p, 4, 6, pan, tc);
      bool ok = got == k.want && (got < 1 || fabsf(pan - k.pan) < 0.01f) && (got < 2 || fabsf(tc - k.tc) < 0.01f); if(!ok) fails++;
      printf("%s decodeToyotaExt %-24s got %d (%.1f, %.1f) want %d\n", ok?"PASS":"FAIL", k.name, got, got>0?pan:0, got>1?tc:0, k.want); }
    // The decode equals the published Torque formula, F = ((E*256+F)*7/100-400)/10, converted to C;
    // the one-source value/256 - 40 variant stays within 1 C of it from 0 to 160 C
    bool ok = true, near = true; for (int raw = 40*256; raw <= 200*256; raw += 37) {
      char p[32]; snprintf(p, sizeof p, "61D900000000%04X0000", raw); float pan, tc; decodeToyotaExt(p, 4, 6, pan, tc);
      float tf = (raw * 7.0f / 100 - 400) / 10; if (fabsf((tf - 32) * 5 / 9 - pan) > 0.01f) ok = false;
      if (fabsf(raw / 256.0f - 40 - pan) > 1.0f) near = false; }
    if(!ok) fails++; printf("%s 21D9 decode = Torque F formula in C (0-160 C)\n", ok?"PASS":"FAIL");
    if(!near) fails++; printf("%s 21D9 /256 - 40 variant within 1 C of it\n", near?"PASS":"FAIL"); }
  // --- isCanAny: any ISO 15765 protocol
  { struct { const char *p; bool want; } c[] = { {"A6",true},{"7",true},{"A9",true},{"8",true},{"A3",false},{"5",false},{"0",false},{"A",false},{"66",false} };
    for (auto &k : c) { bool got = isCanAny(k.p); if (got != k.want) fails++;
      printf("%s isCanAny [%s] got %d want %d\n", got==k.want?"PASS":"FAIL", k.p, got, k.want); } }
  // --- isCan11: ATDPN replies
  { struct { const char *p; bool want; } c[] = { {"A6",true},{"6",true},{"A8",true},{"8",true},{"A3",false},{"3",false},
      {"A7",false},{"5",false},{"",false},{"A",false},{"61",false},{"?",false} };
    for (auto &k : c) { bool got = isCan11(k.p); if (got != k.want) fails++;
      printf("%s isCan11 [%s] got %d want %d\n", got==k.want?"PASS":"FAIL", k.p, got, k.want); } }
  // --- OBDLink names match by prefix
  { struct { const char *n; bool want; } c[] = { {"OBDLink LX",true},{"obdlink",true},{"OBDLINK MX+",true},{"OBDLIN",false},{"My OBDLink",false} };
    for (auto &k : c) { bool got = isObdName(k.n); if (got != k.want) fails++;
      printf("%s isObdName [%s] got %d want %d\n", got==k.want?"PASS":"FAIL", k.n, got, k.want); } }
  // --- Units
  { struct { const char *name; double got, want, tol; } c[] = {
      {"cToF 105 C = 221 F",       cToF(105), 221, 0.01},  {"cToF -40 = -40", cToF(-40), -40, 0.01},
      {"cToF 120 C = 248 F",       cToF(120), 248, 0.01},
      {"kmToMi 100 km/h = 62.14",  kmToMi(100), 62.137, 0.01}, {"kmToMi 0", kmToMi(0), 0, 0.0001},
      {"150,000 mi typed, shown back", (double)metresToUnits(150000 * 1609.344, true), 150000, 0},
      {"1,608 m = 0 mi",           (double)metresToUnits(1608, true), 0, 0},
      {"150,001 mi saved as rounded m", (double)metresToUnits(lround(150001 * 1609.344), true), 150001, 0},
      {"1,234,567 m = 1,234 km",   (double)metresToUnits(1234567, false), 1234, 0},
      {"999,999 mi fits a uint32 m", (double)metresToUnits((uint32_t)lround(999999 * 1609.344), true), 999999, 0},
      {"oil 8,047 km = 5,000 mi",  (double)kmToUnits(8047, true), 5000, 0},
      {"oil 300 km left = 186 mi", (double)kmToUnits(300, true), 186, 0},
      {"overdue -300 km = -186 mi",(double)kmToUnits(-300, true), -186, 0},
      {"km stay km",               (double)kmToUnits(500, false), 500, 0} };
    for (auto &k : c) { bool ok = fabs(k.got - k.want) <= k.tol; if (!ok) fails++;
      printf("%s %-34s got %.3f want %.3f\n", ok?"PASS":"FAIL", k.name, k.got, k.want); } }
  // --- Fuel economy
  { struct { const char *name; double got, want, tol; } c[] = {
      {"10 g/s MAF = 3.31 L/h",          fuelRateLph(10), 10.0 / 14.7 / 739.3 * 3600, 0.001},
      {"3.31 L/h at 100 km/h = 3.31 L/100", lPer100(fuelRateLph(10), 100), 3.3124, 0.001},
      {"stopped: no L/100",              lPer100(2.0f, 0), -1, 0},
      {"10 L/100 km = 23.52 mpg",        l100ToMpg(10), 23.5215, 0.001},
      {"no L/100 = 0 mpg",               l100ToMpg(-1), 0, 0},
      // The textbook formula MPG = 7.107 x km/h / MAF (g/s) uses the same 14.7 and 6.17 lb/gal
      {"matches MPG = 7.107 x VSS / MAF", l100ToMpg(lPer100(fuelRateLph(25), 90)), 7.107 * 90 / 25, 0.03},
      {"4.5 L V8 idling-ish 5 g/s = 1.66 L/h", fuelRateLph(5), 1.656, 0.005} };
    for (auto &k : c) { bool ok = fabs(k.got - k.want) <= k.tol; if (!ok) fails++;
      printf("%s %-36s got %.4f want %.4f\n", ok?"PASS":"FAIL", k.name, k.got, k.want); } }
  // --- New things that must fit on screen
  { struct { const SFont *f; const char *s; int track, max; } c[] = {
      {&FONT_MED,"120",0,70} /* mph in the strip */, {&FONT_MED,"248\xb0",0,70} /* F in the strip */, {&FONT_MED,"99.9",0,70},
      {&FONT_SMALL,"KM/H",1,70},{&FONT_SMALL,"MPH",1,70},{&FONT_SMALL,"T/C",1,70},{&FONT_SMALL,"LTFT B1",1,70},{&FONT_SMALL,"LOAD",1,70},
      {&FONT_SMALL,"GX470",2,70},{&FONT_SMALL,"TACOMA",2,70},{&FONT_SMALL,"4RUNNER",2,70},{&FONT_SMALL,"LC80",2,70} };
    for (auto &k : c) { int w = smoothWidth(*k.f, k.s, k.track); bool ok = w <= k.max; if (!ok) fails++;
      printf("%s fits [%s] %d px (max %d)\n", ok?"PASS":"FAIL", k.s, w, k.max); }
    // hero number + unit: volts and fuel economy (122 px from the pen start)
    int w = smoothWidth(FONT_BIG, "15.9", 0) + 3 + smoothWidth(FONT_MED, "V", 0); bool ok = w <= 122; if (!ok) fails++;
    printf("%s hero volts [15.9V] is %d px (max 122)\n", ok?"PASS":"FAIL", w);
    w = smoothWidth(FONT_BIG, "99.9", 0); ok = w <= 122; if (!ok) fails++;
    printf("%s hero economy [99.9] is %d px (max 122)\n", ok?"PASS":"FAIL", w);
    // hero top line: label on the left, trip distance on the right, 116 px between them
    w = smoothWidth(FONT_SMALL, "TRIP AVG", 1) + 8 + smoothWidth(FONT_SMALL, "9999 MI", 1); ok = w <= 116; if (!ok) fails++;
    printf("%s hero top [TRIP AVG .. 9999 MI] is %d px (max 116)\n", ok?"PASS":"FAIL", w);
    w = smoothWidth(FONT_SMALL, "L/100 KM", 1); ok = w <= 116; if (!ok) fails++;
    printf("%s hero top [L/100 KM] is %d px (max 116)\n", ok?"PASS":"FAIL", w); }
  printf("%d failure(s)\n", fails);
  return fails;
}

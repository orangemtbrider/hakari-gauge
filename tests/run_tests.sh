#!/bin/zsh
# Host-side regression tests: trouble-code parser (incl. refusals and junk),
# clear confirmation, header-checked reading decoder, PID support mask,
# freeze-frame byte reader, trans trend slope, touch press detection and the
# smooth-font helpers (colour blend, glyph lookup, text widths that must fit),
# unit conversion, fuel economy, Toyota 21D9 trans temp and the CAN protocol check.
# Pulls the real decodeDtc/hexByte/parseCodes out of the sketch, compiles them
# on the Mac with a tiny String stand-in, and checks sample ECU replies.
# Every test runs even if an earlier one fails; the exit code is 1 if any failed.
set -e
HERE="${0:A:h}"
bad=0
SKETCH="$HERE/../FourRunnerDash/FourRunnerDash.ino"
BUILD=$(mktemp -d)
grep '^enum ReplyFmt' "$SKETCH" > "$BUILD/fns.inc"     # one-line enum
grep '^const char \*OBD_NAMES' "$SKETCH" >> "$BUILD/fns.inc"
grep '^const int PICK_Y0' "$SKETCH" >> "$BUILD/fns.inc"
# Toyota mode 21 request/reply strings (decodeToyotaExt), as the default profile sets them
printf '#ifndef TOYOTA_EXT_PID\n#define TOYOTA_EXT_PID "D9"\n#endif\n' >> "$BUILD/fns.inc"
grep -E '^#define TOYOTA_EXT_(REQ|ECHO) ' "$SKETCH" >> "$BUILD/fns.inc"
# One-line helpers and constants (units, fuel economy)
grep -E '^(float cToF|float kmToMi|long metresToUnits|long kmToUnits|const float AFR_PETROL|const float FUEL_G_PER_L|float fuelRateLph|float lPer100|float l100ToMpg)' "$SKETCH" >> "$BUILD/fns.inc"
for f in '^String decodeDtc' '^uint8_t hexByte' '^String replyHex' '^bool parseCodes' '^bool clearConfirmed' \
         '^bool maskHasPid' '^bool hexAfter' '^bool framedReply' '^bool parseVolts' '^int decodeReply' '^float slopePerMin' '^bool newPress' '^String nearbyLine' '^bool isObdName' '^int pickRowAt' \
         '^uint16_t blend565' '^const SGlyph \*glyphFor' '^int smoothWidth' '^void rainbowRGB' \
         '^int decodeToyotaExt' '^bool isCan11' '^bool isCanAny'; do
  awk "/$f/,/^}/" "$SKETCH" >> "$BUILD/fns.inc"
done
cp "$HERE/test_dash_logic.cpp" "$HERE/../FourRunnerDash/font_smooth.h" "$BUILD/"
c++ -std=c++17 -Wall -o "$BUILD/test" "$BUILD/test_dash_logic.cpp"
"$BUILD/test" || bad=1

# Wired link: allowlist, refusals, AT replies. Every hex request string in the sketch
# (quoted, starting 01-0F or 20-2F: OBD modes and Toyota's 21) must pass the allowlist.
W="$HERE/../FourRunnerDash/src/wired"
grep -oE '"(0[1-9A-F]|2[0-9A-F])[0-9A-F]{0,12}"' "$SKETCH" | sort -u | sed 's/$/,/' > "$BUILD/dash_requests.inc"
c++ -std=c++17 -Wall -DHAKARI_HOST -I "$HERE/../tools/stress/stubs" -I "$W" -I "$BUILD" \
  -o "$BUILD/test_wired" "$HERE/test_wired.cpp" "$W/kline.cpp" "$W/can_isotp.cpp" "$W/wired_elm.cpp"
"$BUILD/test_wired" || bad=1

# Trans byte-layout self-check, the learned thermostat threshold, checked flash records, car power
for t in trans_check thermo_learn saved_block power_guard; do
  c++ -std=c++17 -Wall -I "$HERE/../FourRunnerDash" -o "$BUILD/test_$t" "$HERE/../tools/test/${t}_test.cpp"
  "$BUILD/test_$t" || bad=1
done
# The OBD capture recorder (needs the stress harness's Arduino stubs for Stream)
c++ -std=c++17 -Wall -I "$HERE/../tools/stress/stubs" -I "$HERE/../FourRunnerDash" -o "$BUILD/test_obd_capture" "$HERE/../tools/test/obd_capture_test.cpp"
"$BUILD/test_obd_capture" || bad=1
(( bad )) && echo "SOME TESTS FAILED" || echo "ALL TESTS PASSED"
exit $bad

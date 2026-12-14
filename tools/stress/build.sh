#!/bin/zsh
# Builds the stress harness for one vehicle profile: the sketch's real code, the
# sketch's copy of the ELMduino library and the real GFX library, compiled for the Mac with
# AddressSanitizer + UndefinedBehaviorSanitizer (memory errors and bad maths stop
# the run with a report). Bluetooth, the adapter, touch and flash are fakes the
# harness controls (tools/stress/stubs). Nothing here goes onto the board.
#
#   tools/stress/build.sh PROFILE [plain] [wired]
#     PROFILE  a file name in FourRunnerDash/profiles without .h (e.g. gx470)
#     plain    no sanitizers (faster; used for the heap-growth count)
#     kwp      a 2003-04 truck (ISO/KWP, trans via B4) for TOYOTA_EXT profiles
#     wired    the wired build (OBD_LINK_WIRED): the dash's K-line + CAN code in
#              FourRunnerDash/src/wired against fake trucks on the wire
#   ORDER_CONFIG=FILE  build with a real order's local_config.h (units, speed
#              correction, layout, invert...) instead of the plain profile; the
#              PROFILE argument must be the profile that file includes. ORDER_UNIT=ID
#              sets the unit ID it reports. Output gets "_order" in its name.
# Output: tools/stress/build/stress_PROFILE[_kwp][_wired][_order][_plain]
set -e
HERE="${0:A:h}"
ROOT="${HERE:h:h}"
PROFILE="${1:?profile name}"
MODE=asan; WIRED=0; KWP=0
for a in "${@:2}"; do
  case "$a" in plain) MODE=plain ;; wired) WIRED=1 ;; kwp) KWP=1 ;; *) echo "unknown option $a"; exit 1 ;; esac
done
SUFFIX=""; (( KWP )) && SUFFIX="_kwp"; (( WIRED )) && SUFFIX="${SUFFIX}_wired"
if [[ -n "$ORDER_CONFIG" ]]; then
  [[ -f "$ORDER_CONFIG" ]] || { echo "no file $ORDER_CONFIG"; exit 1; }
  grep -q "profiles/$PROFILE.h" "$ORDER_CONFIG" || { echo "$ORDER_CONFIG does not include profiles/$PROFILE.h"; exit 1; }
  SUFFIX="${SUFFIX}_order"
fi
[[ "$MODE" == plain ]] && SUFFIX="${SUFFIX}_plain"
SKETCH="$ROOT/FourRunnerDash"
[[ -f "$SKETCH/profiles/$PROFILE.h" ]] || { echo "no profile $PROFILE"; exit 1; }
LIBS=~/.arduino-fourrunner/user/libraries
GFX=$(find $LIBS -maxdepth 1 -name 'GFX_Library_for_Arduino' | head -1)/src
[[ -f "$GFX/Arduino_GFX.cpp" ]] || { echo "GFX library not found"; exit 1; }
INC=(-I "$HERE/stubs" -I "$GFX")
SAN=()
[[ "$MODE" == plain ]] || SAN=(-fsanitize=address,undefined,float-divide-by-zero -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
CXX=(c++ -std=c++17 -O1 -w)

# GFX library: compiled once, no sanitizers (its drawing is already clipped)
LIB="$HERE/build/lib"
mkdir -p "$LIB"
for f in Arduino_G.cpp Arduino_GFX.cpp Arduino_DataBus.cpp Arduino_TFT.cpp display/Arduino_ILI9341.cpp; do
  o="$LIB/${f:t:r}.o"
  [[ -f "$o" && "$o" -nt "$HERE/stubs/Arduino.h" ]] || "${CXX[@]}" "${INC[@]}" -c "$GFX/$f" -o "$o"
done

# A copy of the sketch with this profile picked (the real local_config.h is never used)
B="$HERE/build/$PROFILE$SUFFIX"
mkdir -p "$B/FourRunnerDash"
rsync -a --delete --exclude '._*' --exclude 'local_config.h' --exclude 'CLAUDE.md' "$SKETCH/" "$B/FourRunnerDash/"
if [[ -n "$ORDER_CONFIG" ]]; then
  cp "$ORDER_CONFIG" "$B/FourRunnerDash/local_config.h"
  printf '\n// added by tools/stress/build.sh\n#undef BOOT_ANIMATION\n#define BOOT_ANIMATION false\n#define UNIT_ID "%s"\n' "${ORDER_UNIT:-TEST00}" >> "$B/FourRunnerDash/local_config.h"
else
cat > "$B/FourRunnerDash/local_config.h" <<EOF
// written by tools/stress/build.sh
#define BOOT_ANIMATION false
#include "profiles/$PROFILE.h"
EOF
fi
# Wired: as the carrier board, with the battery divider on (pin 1 is the harness's fake ADC)
(( WIRED )) && printf '#define OBD_LINK OBD_LINK_WIRED\n#define WIRED_VBAT_PIN 1\n' >> "$B/FourRunnerDash/local_config.h"
HOSTDEF=(-DHAKARI_HOST)
(( KWP )) && HOSTDEF+=(-DSTRESS_TRUCK_CAN=0)
~/.arduino-fourrunner/acli compile --fqbn esp32:esp32:esp32:PartitionScheme=no_fs --preprocess "$B/FourRunnerDash" \
  | grep -v '^#line' > "$B/sketch.cpp"
cp "$HERE/stress.cpp" "$B/"
"${CXX[@]}" "${SAN[@]}" "${INC[@]}" "${HOSTDEF[@]}" -I "$B/FourRunnerDash" -I "$B" -DPROFILE_NAME_SHORT="\"$PROFILE\"" -c "$B/stress.cpp" -o "$B/stress.o"
# ELMduino: the sketch's own patched copy (FourRunnerDash/src/ELMduino), as on the board
"${CXX[@]}" "${SAN[@]}" "${INC[@]}" -c "$B/FourRunnerDash/src/ELMduino/ELMduino.cpp" -o "$B/ELMduino.o"
# The wired link (built in both modes, as on the board; only the wired build uses it)
WOBJ=()
for f in kline can_isotp wired_elm; do
  "${CXX[@]}" "${SAN[@]}" "${INC[@]}" "${HOSTDEF[@]}" -c "$B/FourRunnerDash/src/wired/$f.cpp" -o "$B/$f.o"
  WOBJ+=("$B/$f.o")
done
OUT="$HERE/build/stress_$PROFILE$SUFFIX"
c++ "${SAN[@]}" -o "$B/stress.new" "$B/stress.o" "$B/ELMduino.o" "${WOBJ[@]}" "$LIB"/*.o
mv -f "$B/stress.new" "$OUT"
echo "Built $OUT"

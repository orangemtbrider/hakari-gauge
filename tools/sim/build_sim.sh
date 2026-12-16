#!/bin/zsh
# Builds the dash simulator: the sketch's real drawing code + the real GFX
# library, compiled for the Mac (Bluetooth, OBD and touch are stand-ins that do
# nothing). Used by the look customizer and for before/after screen checks.
#
#   tools/sim/build_sim.sh [fixed|runtime] [sketch-folder] [output-binary]
#     fixed   (default) uses the sketch's own theme.h, exactly as the board would
#     runtime reads the look from a theme file each run (--theme FILE), so the
#             customizer can redraw instantly without recompiling
# Needs arduino-cli (~/.arduino-fourrunner/acli, for the Arduino prototype step)
# and the Mac's c++ compiler.
set -e
HERE="${0:A:h}"
MODE="${1:-fixed}"
SKETCH="${2:-$HERE/../../FourRunnerDash}"
SKETCH="${SKETCH:A}"
OUT="${3:-$HERE/build/dash_sim_$MODE}"
GFX=$(find ~/.arduino-fourrunner/user/libraries -maxdepth 1 -name 'GFX_Library_for_Arduino' | head -1)/src
[[ -f "$GFX/Arduino_GFX.cpp" ]] || { echo "GFX Library for Arduino not found"; exit 1; }
CXX=(c++ -std=c++17 -O1 -w -I "$HERE/stubs" -I "$GFX")

# The GFX library, compiled once and kept
LIB="$HERE/build/lib"
mkdir -p "$LIB"
for f in Arduino_G.cpp Arduino_GFX.cpp Arduino_DataBus.cpp Arduino_TFT.cpp display/Arduino_ILI9341.cpp; do
  o="$LIB/${f:t:r}.o"
  [[ -f "$o" && "$o" -nt "$HERE/stubs/Arduino.h" && "$o" -nt "$HERE/stubs/Arduino_GFX_Library.h" ]] || "${CXX[@]}" -c "$GFX/$f" -o "$o"
done

# The sketch as Arduino builds it (adds function prototypes), next to the theme to use
BUILD=$(mktemp -d)
trap 'rm -rf "$BUILD"' EXIT
~/.arduino-fourrunner/acli compile --fqbn esp32:esp32:esp32:PartitionScheme=no_fs --preprocess "$SKETCH" > "$BUILD/sketch.cpp"
grep -v '^#line' "$BUILD/sketch.cpp" > "$BUILD/s2.cpp" && mv "$BUILD/s2.cpp" "$BUILD/sketch.cpp"
EXTRA=()
if [[ "$MODE" == runtime ]]; then
  cp "$HERE/theme_runtime.h" "$BUILD/theme.h"
  EXTRA=(-DTHEME_RUNTIME)
elif [[ -f "$SKETCH/theme.h" ]]; then
  cp "$SKETCH/theme.h" "$BUILD/theme.h"
fi
cp "$SKETCH"/*.h "$BUILD/" 2>/dev/null || true   # font_smooth.h and other sketch headers
[[ -d "$SKETCH/profiles" ]] && cp -R "$SKETCH/profiles" "$BUILD/"   # vehicle profiles
[[ "$MODE" == runtime ]] && cp "$HERE/theme_runtime.h" "$BUILD/theme.h"
cp "$HERE/dash_sim.cpp" "$BUILD/"
mkdir -p "${OUT:h}"
# HAKARI_HOST: leave out the board-only parts (core dump, reset-reason checks), as the stress build does
"${CXX[@]}" "${EXTRA[@]}" -DHAKARI_HOST -I "$BUILD" -c "$BUILD/dash_sim.cpp" -o "$BUILD/dash_sim.o"
# Link to a new file, then move it in place: macOS kills a binary overwritten in place
c++ -o "$BUILD/dash_sim" "$BUILD/dash_sim.o" "$LIB"/*.o
mv -f "$BUILD/dash_sim" "$OUT"
echo "Built $OUT"

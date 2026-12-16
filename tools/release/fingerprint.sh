#!/bin/zsh
# Prints one SHA-256 over everything that decides what a unit's firmware does:
#  - the sketch (every .ino/.h/.cpp under FourRunnerDash: profiles, patched ELMduino)
#  - the order's own sketch-extra files (local_config.h, boot video)
#  - the simulator (so a weaker test can't stamp old results) and these release tools
#    (hakari_unit.py holds the board settings / partition scheme)
#  - the Arduino libraries the build links and the ESP32 core version
# Same inputs = same print. FP_ROOT=repo folder overrides which checkout is printed
# (hakari_unit.py passes the one it builds from). HAKARI_UNITS overrides the units folder.
#   tools/release/fingerprint.sh ORDER
set -e
ORDER="${1:?order name, e.g. smith-tx}"
ROOT="${FP_ROOT:-${0:A:h:h:h}}"
EXTRA="${HAKARI_UNITS:-$HOME/.hakari/units}/$ORDER/sketch-extra"
LIBS=~/.arduino-fourrunner/user/libraries
CORE=~/.arduino-fourrunner/data/packages/esp32/hardware/esp32
[[ -d "$EXTRA" ]] || { echo "no unit folder $EXTRA" >&2; exit 1; }
[[ -d "$ROOT/FourRunnerDash" ]] || { echo "no sketch in $ROOT" >&2; exit 1; }
{
  cd "$ROOT"
  find FourRunnerDash tools/stress tools/release -type f \( -name '*.ino' -o -name '*.h' -o -name '*.c' -o -name '*.cpp' -o -name '*.sh' -o -name '*.py' \) \
       ! -name '._*' ! -path '*/build/*' ! -name 'stress_run_*.sh' | LC_ALL=C sort | while read -r f; do shasum -a 256 "$f"; done
  cd "$EXTRA"
  find . -type f ! -name '._*' | LC_ALL=C sort | while read -r f; do shasum -a 256 "$f"; done
  cd "$LIBS"
  find . -type f \( -name '*.h' -o -name '*.c' -o -name '*.cpp' -o -name 'library.properties' \) ! -name '._*' | LC_ALL=C sort | while read -r f; do shasum -a 256 "$f"; done
  echo "esp32 core: $(ls "$CORE" | LC_ALL=C sort | tr '\n' ' ')"
} | shasum -a 256 | cut -d' ' -f1

#!/bin/zsh
# CI only: installs the same Arduino toolchain the Mac builds with, in the same place
# (~/.arduino-fourrunner), so tools/stress/build.sh and the release tools work unchanged.
# Versions pinned here must match the Mac's (they are part of every order's fingerprint).
set -e
ESP32_CORE=3.3.13
LIBS=("GFX Library for Arduino@1.7.0" "XPT2046_Touchscreen@1.4")   # ELMduino: the sketch's own patched copy
D=~/.arduino-fourrunner
mkdir -p $D/data $D/user/libraries $D/staging
cat > $D/arduino-cli.yaml <<YAML
board_manager:
  additional_urls:
    - https://espressif.github.io/arduino-esp32/package_esp32_index.json
directories:
  data: $D/data
  downloads: $D/staging
  user: $D/user
library:
  enable_unsafe_install: false
YAML
printf '#!/bin/zsh\nexec arduino-cli --config-file "$HOME/.arduino-fourrunner/arduino-cli.yaml" "$@"\n' > $D/acli
chmod +x $D/acli
$D/acli core update-index
$D/acli core install "esp32:esp32@$ESP32_CORE"
for l in $LIBS; do $D/acli lib install "$l"; done
$D/acli core list; $D/acli lib list

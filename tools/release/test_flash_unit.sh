#!/bin/zsh
# Tests tools/release/flash_unit.sh without a board: a fake esptool keeps a fake flash
# chip in a folder, and a made-up order lives in a temporary units folder. Nothing
# here opens a serial port.
#   tools/release/test_flash_unit.sh [FLASH_UNIT_SCRIPT]
# FLASH_UNIT_SCRIPT defaults to the flash_unit.sh next to this file; give a copy with a
# planted bug to prove the test catches it (it must then FAIL). Work folder:
# tools/stress/build/flashtest (git-ignored).
HERE="${0:A:h}"
SCRIPT="${1:-$HERE/flash_unit.sh}"; SCRIPT="${SCRIPT:A}"
SROOT="${SCRIPT:h:h:h}"                       # the checkout that script belongs to
W="$HERE/../stress/build/flashtest"; rm -rf "$W"; mkdir -p "$W"; W="${W:A}"
export TMPDIR="$W/tmp"; mkdir -p "$TMPDIR"
fails=0; runs=0
check() { runs=$((runs+1)); if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; fails=$((fails+1)); fi; }

# ---- fake esptool: flash chip = $FAKE_CHIP/<offset>.bin ----
mkdir -p "$W/bin"
cat > "$W/bin/esptool" <<'EOF'
#!/bin/zsh
# FAKE_MAC: the board's MAC. FAKE_CORRUPT=write: write-flash says "verified" but the chip
# holds one changed app byte. FAKE_CORRUPT=read: the chip is right, but read-flash returns
# one changed app byte. FAKE_CORRUPT=shift: the app is written 0x1000 too far on.
args=("$@"); cmd=""
for a in "$@"; do case "$a" in read-mac|write-flash|read-flash|version) cmd=$a ;; esac; done
flip() { python3 - "$1" <<'PY'
import sys; p = sys.argv[1]; b = bytearray(open(p, "rb").read()); b[len(b) // 2] ^= 0x01; open(p, "wb").write(b)
PY
}
mkdir -p "$FAKE_CHIP"
case $cmd in
  version) echo "esptool v5.3.1 (fake, test_flash_unit.sh)";;
  read-mac) echo "MAC: ${FAKE_MAC:-aa:bb:cc:00:11:22}";;
  write-flash)
    i=${args[(i)write-flash]}; rest=("${args[@]:$i}")
    while (( ${#rest} >= 2 )); do
      off=$((rest[1])); f="${rest[2]}"; rest=("${rest[@]:2}")
      [[ "$FAKE_CORRUPT" == shift && $off == $((0x10000)) ]] && off=$((off + 0x1000))
      cp "$f" "$FAKE_CHIP/$off.bin"
      [[ "$FAKE_CORRUPT" == write && $off == $((0x10000)) ]] && flip "$FAKE_CHIP/$off.bin"
      echo "Hash of data verified."
    done;;
  read-flash)
    i=${args[(i)read-flash]}; off=$((args[i+1])); size=$((args[i+2])); out="${args[i+3]}"
    if [[ -f "$FAKE_CHIP/$off.bin" ]]; then head -c $size "$FAKE_CHIP/$off.bin" > "$out"; else head -c $size /dev/zero | tr '\0' '\377' > "$out"; fi
    [[ "$FAKE_CORRUPT" == read && $off == $((0x10000)) ]] && flip "$out"
    echo "Read $size bytes";;
  *) echo "fake esptool: unknown command $*"; exit 2;;
esac
EOF
chmod +x "$W/bin/esptool"
export HAKARI_ESPTOOL="$W/bin/esptool"

# ---- a made-up order, published like hakari_unit.py does ----
ORDER=zz-gatetest
export HAKARI_UNITS="$W/units" HAKARI_SITE_UNITS="$W/site"
U="$HAKARI_UNITS/$ORDER"; mkdir -p "$U/sketch-extra" "$HAKARI_SITE_UNITS/u/f00d"
echo '#include "profiles/gx470.h"' > "$U/sketch-extra/local_config.h"
echo '{"unit_id": "ZZTEST", "key": "not-a-real-key"}' > "$U/unit.json"
D="$HAKARI_SITE_UNITS/u/f00d"
python3 - "$D" <<'PY'
import hashlib, json, os, sys
d = sys.argv[1]; parts = []
for name, off, size in (("bootloader", 0x1000, 17000), ("partitions", 0x8000, 3072), ("boot_app0", 0xE000, 8192), ("app", 0x10000, 300000)):
    data = os.urandom(size); fn = f"{name}-9.9.9.bin"
    open(os.path.join(d, fn), "wb").write(data)
    parts.append({"name": name, "file": fn, "offset": off, "size": size, "sha256": hashlib.sha256(data).hexdigest()})
json.dump({"schema": 1, "unit": "ZZTEST", "version": "9.9.9", "parts": parts}, open(os.path.join(d, "manifest.json"), "w"))
PY
APP_SHA=$(shasum -a 256 "$D/app-9.9.9.bin" | cut -d' ' -f1)
FP=$("$SROOT/tools/release/fingerprint.sh" "$ORDER")
echo "$FP 2026-12-15T00:00 gx470 29-runs" > "$U/verified.txt"
echo "PASS drive7 (12 checks)" > "$U/verify-results.txt"
echo "$FP $APP_SHA 9.9.9" > "$U/built-from.txt"
flash() { FAKE_CHIP="$W/chip-$1" FAKE_CORRUPT="$2" FAKE_MAC="${3:-aa:bb:cc:00:11:22}" "$SCRIPT" "$ORDER" /dev/null.fake $4 > "$W/out-$1.txt" 2>&1; }
records() { local r=("$U"/release-*.json(N)); echo ${#r}; }

# 1. A good flash: all five gates pass, MAC saved, release record written
flash good "" "" --first-board; rc=$?
check "good flash passes all five gates" '(( rc == 0 )) && grep -q "^FLASHED" "$W/out-good.txt"'
check "board MAC saved" '[[ "$(cat $U/board-mac.txt)" == aa:bb:cc:00:11:22 ]]'
check "release record written" '(( $(records) == 1 ))'
REC=("$U"/release-*.json(N)); REC="${REC[-1]}"
check "release record holds fingerprint, commit, libraries, core, esptool, MAC, 4 read-back parts, simulator results" \
  'python3 - "$REC" "$FP" "$APP_SHA" <<PY
import json, sys
r = json.load(open(sys.argv[1])); fp, app = sys.argv[2:4]
assert r["fingerprint"] == fp and r["board_mac"] == "aa:bb:cc:00:11:22" and r["fw_version"] == "9.9.9"
assert len(r["git"]["commit"]) == 40 and isinstance(r["git"]["clean"], bool)
assert r["toolchain"]["installed_libraries"] and r["toolchain"]["installed_esp32_cores"] and "esptool" in r["toolchain"]["esptool"]
assert len(r["parts"]) == 4 and all(p["match"] and p["sha256"] == p["readback_sha256"] for p in r["parts"])
assert [p for p in r["parts"] if p["name"] == "app"][0]["readback_sha256"] == app
assert r["simulator"]["verified"].startswith(fp) and r["simulator"]["results"]
assert r["bench_tests"] == []
PY'
sleep 1
# 2. Later bench results go into the newest record
echo "board test log" > "$W/bt.log"
HAKARI_UNITS="$HAKARI_UNITS" python3 "$SROOT/tools/release/release_record.py" add-test "$ORDER" boardtest-15 PASS --log "$W/bt.log" > /dev/null
check "add-test adds a bench result to the newest record" 'python3 -c "import json,sys; t=json.load(open(sys.argv[1]))[\"bench_tests\"]; assert t[0][\"name\"]==\"boardtest-15\" and t[0][\"result\"]==\"PASS\" and t[0][\"log_sha256\"]" "$REC"'

# 3. Gate 5: the board says "verified" but holds a changed byte -> refused, no record
flash badwrite write; rc=$?
check "gate 5: a changed byte on the board is refused" '(( rc != 0 )) && grep -q "board does not hold the tested image" "$W/out-badwrite.txt"'
check "gate 5: no release record for a refused flash" '(( $(records) == 1 ))'
check "gate 5: the mismatch is logged" 'grep -q "READBACK-MISMATCH: app" "$U/flash-log.txt"'
# 4. Gate 5: the board is right but the readback differs -> refused (never assume)
flash badread read; rc=$?
check "gate 5: a readback that differs is refused" '(( rc != 0 )) && grep -q "readback differs" "$W/out-badread.txt"'
# 5. Gate 5: the app went to the wrong offset -> refused
flash shift shift; rc=$?
check "gate 5: an app written to the wrong place is refused" '(( rc != 0 )) && grep -q "readback differs" "$W/out-shift.txt"'
# 6. Gates 1-3 still refuse (and write no record)
flash wrongmac "" "de:ad:be:ef:00:00"; rc=$?
check "gate 3: a different board is refused" '(( rc != 0 )) && grep -q "Wrong gauge" "$W/out-wrongmac.txt"'
cp "$U/verified.txt" "$W/verified.bak"; echo "0000 x gx470 1-runs" > "$U/verified.txt"
flash stale; rc=$?
check "gate 1: a stale simulator pass is refused" '(( rc != 0 )) && grep -q "source changed since the last simulator pass" "$W/out-stale.txt"'
cp "$W/verified.bak" "$U/verified.txt"
cp "$D/app-9.9.9.bin" "$W/app.bak"; head -c 300000 /dev/urandom > "$D/app-9.9.9.bin"
flash swapped; rc=$?
check "gate 2: a published app that isn't the built one is refused" '(( rc != 0 )) && grep -q "manifest" "$W/out-swapped.txt"'
cp "$W/app.bak" "$D/app-9.9.9.bin"
check "no record from any refused flash" '(( $(records) == 1 ))'
# 7. And a good reflash still works afterwards
sleep 1; flash good2; rc=$?
check "a good reflash after refusals passes" '(( rc == 0 )) && (( $(records) == 2 ))'

echo "flash_unit: $runs checks, $fails failed (script: $SCRIPT)"
(( fails == 0 ))

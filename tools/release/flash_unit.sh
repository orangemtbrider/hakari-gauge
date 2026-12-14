#!/bin/zsh
# Flashes one order's published firmware, with the gates that keep an unchecked
# build off a customer's gauge:
#   1. verified: tools/stress/verify_order.sh passed on the exact source as it is
#      now (fingerprint match: sketch, order config, simulator, libraries, core).
#   2. built from it: hakari_unit.py build recorded that same fingerprint and the
#      app image's SHA-256 (built-from.txt), and the published image still has it.
#   3. right board: the board's MAC matches the one saved for this order.
#      --first-board: no MAC saved yet (save this one). --new-board: replace it
#      (a swapped board). Either flag must be given on purpose.
#   4. written right: all four parts report "Hash of data verified".
#   tools/release/flash_unit.sh ORDER PORT [--first-board|--new-board]
set -e
ORDER="${1:?order}"; PORT="${2:?serial port, e.g. /dev/cu.usbserial-140}"; FLAG="$3"
ROOT="${0:A:h:h:h}"
U=~/.hakari/units/$ORDER
ESPTOOL=~/.arduino-fourrunner/data/packages/esp32/tools/esptool_py/5.3.1/esptool
SITE_UNITS="${HAKARI_SITE_UNITS:-/Volumes/TOSHIBA EXT/Hakari Gauge/site/units-out}"
stop() { echo "STOP: $*"; exit 1; }
[[ -f "$U/unit.json" ]] || stop "no unit $ORDER"
UNIT=$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['unit_id'])" "$U/unit.json")

# 1. verified on the source as it is now
FP=$("$ROOT/tools/release/fingerprint.sh" "$ORDER")
[[ -f "$U/verified.txt" ]] || stop "$ORDER has no simulator pass. Run tools/stress/verify_order.sh first."
[[ "$(cut -d' ' -f1 "$U/verified.txt")" == "$FP" ]] || stop "source changed since the last simulator pass. Rerun verify_order.sh."

# 2. the published image came from exactly that source
[[ -f "$U/built-from.txt" ]] || stop "no build record. Run hakari_unit.py build $ORDER (from this checkout)."
read -r BFP BAPP BVER < "$U/built-from.txt"
[[ "$BFP" == "$FP" ]] || stop "the published image was built from different source. Rebuild from this checkout."
PLAN=$(python3 - "$SITE_UNITS" "$UNIT" "$BAPP" <<'PY'
import json, os, sys, glob, hashlib
site, unit, want = sys.argv[1:4]
hits = []
for m in glob.glob(os.path.join(site, "u", "*", "manifest.json")):
    try: j = json.load(open(m))
    except Exception: continue
    if j.get("unit") == unit: hits.append((m, j))
if len(hits) != 1: sys.exit(f"found {len(hits)} published builds for {unit}")
m, j = hits[0]; d = os.path.dirname(m)
for p in j["parts"]:
    f = os.path.join(d, p["file"])
    if hashlib.sha256(open(f, "rb").read()).hexdigest() != p["sha256"]: sys.exit(f"{p['file']} doesn't match its manifest")
    if p["name"] == "app" and p["sha256"] != want: sys.exit("published app image isn't the one built from the verified source")
    print(hex(p["offset"]), f)
PY
) || stop "$PLAN"
(( $(print -r -- "$PLAN" | wc -l) == 4 )) || stop "expected 4 parts, got: $PLAN"

# 3. right board
MAC=$("$ESPTOOL" --chip esp32 --port "$PORT" read-mac 2>&1 | awk '/MAC:/{print $2; exit}') || true
[[ -n "$MAC" ]] || stop "no board answered on $PORT"
SAVED=$(cat "$U/board-mac.txt" 2>/dev/null || true)
if [[ -z "$SAVED" && "$FLAG" != "--first-board" ]]; then stop "no board saved for $ORDER (board here: $MAC). Confirm it's $ORDER's gauge, then add --first-board."; fi
if [[ -n "$SAVED" && "$SAVED" != "$MAC" && "$FLAG" != "--new-board" ]]; then stop "board on $PORT is $MAC but $ORDER's board is $SAVED. Wrong gauge plugged in? (--new-board only if it was swapped)"; fi

# 4. flash and check every part
ARGS=(); for line in "${(@f)PLAN}"; do ARGS+=("${line%% *}" "${line#* }"); done   # offset, path (paths have spaces)
OUT=$("$ESPTOOL" --chip esp32 --port "$PORT" --baud 460800 write-flash "${ARGS[@]}" 2>&1) || true
OK=$(print -r -- "$OUT" | grep -c "Hash of data verified" || true)
(( OK == 4 )) || { print -r -- "$OUT" | tail -15; stop "only $OK of 4 parts verified"; }
echo "$MAC" > "$U/board-mac.txt"
echo "$(date '+%Y-%m-%dT%H:%M') $UNIT $MAC $FP" >> "$U/flash-log.txt"
echo "FLASHED $ORDER ($UNIT) on $MAC: 4/4 parts verified, simulator-verified source $FP"

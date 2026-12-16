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
#   5. reads back right: every part is read back from the board (read-flash) and its
#      SHA-256 must equal the published, tested part. The app's must also equal the
#      one the simulator-verified build recorded.
# After all five: the board's MAC is saved, flash-log.txt gets a line, and a release
# record (tools/release/release_record.py) is written to the unit folder.
#   tools/release/flash_unit.sh ORDER PORT [--first-board|--new-board]
# HAKARI_UNITS overrides the units folder (default ~/.hakari/units). HAKARI_ESPTOOL
# overrides esptool: for tools/release/test_flash_unit.sh only, and it says so.
set -e
ORDER="${1:?order}"; PORT="${2:?serial port, e.g. /dev/cu.usbserial-140}"; FLAG="$3"
ROOT="${0:A:h:h:h}"
UNITS="${HAKARI_UNITS:-$HOME/.hakari/units}"
U="$UNITS/$ORDER"
ESPTOOL="${HAKARI_ESPTOOL:-$HOME/.arduino-fourrunner/data/packages/esp32/tools/esptool_py/5.3.1/esptool}"
[[ -n "$HAKARI_ESPTOOL" ]] && echo "NOTE: esptool overridden ($HAKARI_ESPTOOL): test run, not a real flash"
SITE_UNITS="${HAKARI_SITE_UNITS:-/Volumes/TOSHIBA EXT/Hakari Gauge/site/units-out}"
stop() { echo "STOP: $*"; exit 1; }
[[ -f "$U/unit.json" ]] || stop "no unit $ORDER"
UNIT=$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['unit_id'])" "$U/unit.json")

# 1. verified on the source as it is now
FP=$(HAKARI_UNITS="$UNITS" "$ROOT/tools/release/fingerprint.sh" "$ORDER")
[[ -f "$U/verified.txt" ]] || stop "$ORDER has no simulator pass. Run tools/stress/verify_order.sh first."
[[ "$(cut -d' ' -f1 "$U/verified.txt")" == "$FP" ]] || stop "source changed since the last simulator pass. Rerun verify_order.sh."

# 2. the published image came from exactly that source
[[ -f "$U/built-from.txt" ]] || stop "no build record. Run hakari_unit.py build $ORDER (from this checkout)."
read -r BFP BAPP BVER < "$U/built-from.txt"
[[ "$BFP" == "$FP" ]] || stop "the published image was built from different source. Rebuild from this checkout."
# One line per part: offset<TAB>name<TAB>sha256<TAB>size<TAB>path (paths have spaces)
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
    h = hashlib.sha256(open(f, "rb").read()).hexdigest()
    if h != p["sha256"]: sys.exit(f"{p['file']} doesn't match its manifest")
    if p["name"] == "app" and h != want: sys.exit("published app image isn't the one built from the verified source")
    print(f"{hex(p['offset'])}\t{p['name']}\t{h}\t{os.path.getsize(f)}\t{f}")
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
ARGS=(); for line in "${(@f)PLAN}"; do f=("${(@ps:\t:)line}"); ARGS+=("${f[1]}" "${f[5]}"); done   # offset, path
OUT=$("$ESPTOOL" --chip esp32 --port "$PORT" --baud 460800 write-flash "${ARGS[@]}" 2>&1) || true
OK=$(print -r -- "$OUT" | grep -c "Hash of data verified" || true)
(( OK == 4 )) || { print -r -- "$OUT" | tail -15; stop "only $OK of 4 parts verified"; }

# --- gate 5: golden-image readback ---
# Read each part back from the board (a fresh connection, after the write's reset) and
# compare its SHA-256 with the tested part. Catches a write that reported success but
# left other bytes, a board that changed after writing, or a write to the wrong place.
RB=$(mktemp -d "${TMPDIR:-/tmp}/hakari-readback.XXXXXX")
trap 'rm -rf "$RB"' EXIT
: > "$RB/parts.tsv"
BADRB=""
for line in "${(@f)PLAN}"; do
  f=("${(@ps:\t:)line}")   # offset name sha size path
  OUTR=$("$ESPTOOL" --chip esp32 --port "$PORT" --baud 460800 read-flash "${f[1]}" "${f[4]}" "$RB/${f[2]}.bin" 2>&1) || true
  GOT=$( [[ -f "$RB/${f[2]}.bin" ]] && shasum -a 256 "$RB/${f[2]}.bin" | cut -d' ' -f1 || echo "unread")
  [[ "$GOT" == "${f[3]}" ]] || BADRB="$BADRB ${f[2]}"
  [[ "${f[2]}" == app && "$GOT" != "$BAPP" ]] && BADRB="$BADRB app(not-the-verified-build)"
  printf '%s\t%s\t%s\t%s\t%s\n' "${f[1]}" "${f[2]}" "${f[3]}" "$GOT" "${f[5]}" >> "$RB/parts.tsv"
done
if [[ -n "$BADRB" ]]; then
  echo "$(date '+%Y-%m-%dT%H:%M') $UNIT $MAC $FP READBACK-MISMATCH:$BADRB" >> "$U/flash-log.txt"
  stop "board does not hold the tested image (readback differs:$BADRB). Don't ship it: reflash, and if it repeats, swap the board."
fi
# --- end gate 5 ---

echo "$MAC" > "$U/board-mac.txt"
echo "$(date '+%Y-%m-%dT%H:%M') $UNIT $MAC $FP" >> "$U/flash-log.txt"
REC=$(HAKARI_UNITS="$UNITS" python3 "$ROOT/tools/release/release_record.py" write "$ORDER" --root "$ROOT" --mac "$MAC" --fp "$FP" \
      --version "$BVER" --esptool "$ESPTOOL" --parts "$RB/parts.tsv") || stop "flashed and read back OK, but the release record failed: $REC"
echo "FLASHED $ORDER ($UNIT) on $MAC: 4/4 parts verified and read back, simulator-verified source $FP"
echo "Release record: $REC"

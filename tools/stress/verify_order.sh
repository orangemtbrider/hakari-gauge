#!/bin/zsh
# The full simulated suite for one order, built from that order's real config.
# All checks pass = writes ~/.hakari/units/ORDER/verified.txt with the source
# fingerprint (tools/release/fingerprint.sh). tools/release/flash_unit.sh refuses
# to flash unless that file matches the source as it is now: no flash without a
# full pass on the exact code going onto the board.
#   tools/stress/verify_order.sh ORDER PROFILE      e.g. smith-tx gx460
set -e
ORDER="${1:?order}"; PROFILE="${2:?profile}"
HERE="${0:A:h}"; ROOT="${HERE:h:h}"
U="${HAKARI_UNITS:-$HOME/.hakari/units}/$ORDER"
export ORDER_CONFIG="$U/sketch-extra/local_config.h"
export ORDER_UNIT=$(python3 -c "import json,sys;print(json.load(open(sys.argv[1]))['unit_id'])" "$U/unit.json")
FP_BEFORE=$("$ROOT/tools/release/fingerprint.sh" "$ORDER")
rm -f "$U/verified.txt" "$U/verify-results.txt.new"
"$HERE/build.sh" "$PROFILE" | tail -1
"$HERE/build.sh" "$PROFILE" plain | tail -1
R="$HERE/build/results-$ORDER"; rm -rf "$R"; mkdir -p "$R/render"
B="$HERE/build/stress_${PROFILE}_order"
run() { local n=$1; shift; "$@" > "$R/$n.txt" 2>&1; echo "exit $?" >> "$R/$n.txt"; }
run drive7  $B drive --days 7 --log "$R/drive7.serial" &
run drive52 $B drive --days 52 &
run fuzz1 $B fuzz --loops 2000000 --seed 1 &
run fuzz2 $B fuzz --loops 2000000 --seed 2 &
run fuzz3 $B fuzz --loops 2000000 --seed 3 &
run churn $B churn --cycles 1000 &
run touch $B touch --minutes 60 &
run rollover $B rollover &
wait
run values $B values &
run parked $B parked &
run elmcrash $B elmcrash &
run render $B render "$R/render" &
run transcheck $B transcheck &
run thermolearn $B thermolearn &
run trip $B trip &
run power $B power &
run link $B link &
for c in 0 1 2 3 4 5 6 7 8 9 10 11; do run nvs$c $B nvs --case $c & done
run heap ${B}_plain drive --days 4 &
wait
bad=0; n=0
rm -f "$U/verify-results.txt"
for f in "$R"/*.txt; do
  n=$((n+1))
  # A run passes only if it exited 0, reported at least one passing check, and nothing failed
  if grep -q "^RESULT FAIL\|runtime error\|ERROR: AddressSanitizer" "$f" || ! grep -q "^exit 0" "$f" || ! grep -q "^RESULT PASS" "$f"; then line="FAIL ${f:t:r}"; bad=1; else line="PASS ${f:t:r} ($(grep -c '^RESULT PASS' "$f") checks)"; fi
  echo "$line"; echo "$line" >> "$U/verify-results.txt.new"
  grep -h "^RESULT KNOWN" "$f" | sed "s/^/  (known finding) /" || true
done
FP_AFTER=$("$ROOT/tools/release/fingerprint.sh" "$ORDER")
if [[ "$FP_BEFORE" != "$FP_AFTER" ]]; then echo "SOURCE CHANGED DURING THE RUN: not stamped"; exit 1; fi
if (( bad )); then echo "NOT VERIFIED ($n runs)"; exit 1; fi
printf '%s %s %s %d-runs\n' "$FP_AFTER" "$(date '+%Y-%m-%dT%H:%M')" "$PROFILE" "$n" > "$U/verified.txt"
mv -f "$U/verify-results.txt.new" "$U/verify-results.txt"   # per-run results, for the release record
echo "VERIFIED $ORDER ($n runs): $FP_AFTER"

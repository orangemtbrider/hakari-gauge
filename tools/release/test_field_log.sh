#!/bin/zsh
# Tests tools/release/field_log.py on a temporary log and units folder (made-up orders).
#   tools/release/test_field_log.sh [FIELD_LOG_PY]
HERE="${0:A:h}"; PY="${1:-$HERE/field_log.py}"
W="$HERE/../stress/build/fieldlogtest"; rm -rf "$W"; mkdir -p "$W/units/zz-a" "$W/units/zz-b"; W="${W:A}"
export HAKARI_FIELD_LOG="$W/field-log.jsonl" HAKARI_UNITS="$W/units"
echo "abc123 2026-12-15T00:00 gx460 29-runs" > "$W/units/zz-a/verified.txt"
echo '{"fw_version": "1.1.0", "fingerprint": "abc123", "simulator": {"verified": "abc123 2026-12-15T00:00 gx470 29-runs"}}' > "$W/units/zz-b/release-20261215-000000.json"
fails=0; runs=0
check() { runs=$((runs+1)); if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; fails=$((fails+1)); fi; }
python3 "$PY" report > "$W/r0.txt"; r0=$?
check "empty log: report is clean" '(( r0 == 0 ))'
python3 "$PY" add zz-a trans-na-after-start "trans tile N/A after a cold start" --source email > "$W/a1.txt"
check "first entry keyed by profile from verified.txt" 'grep -q "F1: trans-na-after-start on zz-a (fw unknown, gx460)" "$W/a1.txt"'
python3 "$PY" report > "$W/r1.txt"; r1=$?
check "seen once: not flagged" '(( r1 == 0 )) && ! grep -q NEEDS "$W/r1.txt"'
python3 "$PY" add zz-b trans-na-after-start "same on another truck" > "$W/a2.txt"
check "second entry keyed by fw version and profile from the release record" 'grep -q "F2: trans-na-after-start on zz-b (fw 1.1.0, gx470)" "$W/a2.txt"'
check "second sighting prints the rule" 'grep -q "^RULE:" "$W/a2.txt"'
python3 "$PY" report > "$W/r2.txt"; r2=$?
check "seen twice, no test: flagged and exit 1" '(( r2 == 1 )) && grep -q "trans-na-after-start: 2x on 2 unit(s); fw 1.1.0, unknown; gx460, gx470  NEEDS REGRESSION TEST" "$W/r2.txt"'
python3 "$PY" link trans-na-after-start "stress transcheck: cold start on a 2010+ truck" > /dev/null
python3 "$PY" report > "$W/r3.txt"; r3=$?
check "linked test clears it" '(( r3 == 0 )) && ! grep -q NEEDS "$W/r3.txt" && grep -q "test: stress transcheck" "$W/r3.txt"'
python3 "$PY" add zz-a "Bad Tag!" "x" > /dev/null 2>&1; rb=$?
check "a free-text symptom is refused (tags must group)" '(( rb != 0 ))'
python3 "$PY" add zz-nobody some-thing "x" > /dev/null 2>&1; rn=$?
check "an unknown order is refused" '(( rn != 0 ))'
check "nothing private leaves the temp folder" '[[ ! -e "$HOME/.hakari/field-log.jsonl" ]] || ! grep -q zz-a "$HOME/.hakari/field-log.jsonl"'
echo "field_log: $runs checks, $fails failed"
(( fails == 0 ))

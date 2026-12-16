#!/bin/zsh
# Runs the whole stress suite: every scenario on every vehicle profile.
#   tools/stress/run_all.sh [quick] [wired]
#     quick  shorter runs, for after a change (~30 min for every profile on an 8-core Mac)
#     wired  the wired build (K-line + CAN fake trucks) instead of Bluetooth
# Writes tools/stress/build/results[_wired]/*.txt and prints a summary. Exit code 1 if
# any check FAILs that isn't a known, reported finding (see KNOWN below).
# STRESS_LIST=1: build and run nothing; print the builds and jobs instead (run_fast.sh runs
# the same list on all cores). Without it, this script behaves as it always has.
HERE="${0:A:h}"
QUICK=""; WIRED=""
for a in "$@"; do case "$a" in quick) QUICK=1 ;; wired) WIRED=wired ;; *) echo "unknown option $a"; exit 1 ;; esac; done
SUF=""; [[ -n "$WIRED" ]] && SUF="_wired"
R="$HERE/build/results$SUF"; mkdir -p "$R"
PROFILES=("$HERE"/../../FourRunnerDash/profiles/*.h(:t:r))
LIST="$STRESS_LIST"
build() {  # log-name profile options...
  local log=$1; shift
  if [[ -n "$LIST" ]]; then print -r -- "@build $log $*"; return; fi
  "$HERE/build.sh" "$@" > "$R/$log.log" 2>&1
}
for p in $PROFILES; do build build_$p $p $WIRED || { echo "build failed: $p"; exit 1; }; done
if [[ -n "$QUICK" ]]; then DAYS=2; FUZZ=500000; CYC=140; MIN=15; else DAYS=7; FUZZ=2000000; CYC=1000; MIN=60; fi
run() {  # profile name scenario args...
  local p=$1 n=$2; shift 2
  if [[ -n "$LIST" ]]; then print -r -- "${(q):-${p}__$n} ${(q):-$HERE/build/stress_$p$SUF} ${(q)@}"; return; fi
  "$HERE/build/stress_$p$SUF" "$@" > "$R/${p}__$n.txt" 2>&1
  echo "exit $?" >> "$R/${p}__$n.txt"
}
for p in $PROFILES; do
  run $p drive drive --days $DAYS &
  run $p fuzz1 fuzz --loops $FUZZ --seed 1 &
  run $p fuzz2 fuzz --loops $FUZZ --seed 2 &
  run $p churn churn --cycles $CYC &
  run $p touch touch --minutes $MIN &
  run $p rollover rollover &
  run $p values values &
  run $p parked parked &
  run $p movetruck movetruck &
  run $p transcheck transcheck &
  run $p thermolearn thermolearn &
  wait
  for c in 0 1 2 3 4 5 6 7 8 9 10 11; do run $p nvs$c nvs --case $c & done
  mkdir -p "$R/render"; run $p render render "$R/render" &
  [[ -z "$WIRED" ]] && run $p elmcrash elmcrash &   # adapter text faults: Bluetooth only
  run $p trip trip "$R/render" &   # also saves the TRIP page pictures (golden.sh)
  run $p power power &
  wait
done
# Record and replay (Bluetooth: the recorder sits on the adapter link): the round trip on
# gx470, then every real capture in tools/stress/captures on the profile it names
if [[ -z "$WIRED" ]]; then
  if [[ -n "$LIST" ]]; then print -r -- "gx470__replaytest zsh ${(q):-$HERE/test_replay.sh} gx470"
  else zsh "$HERE/test_replay.sh" gx470 > "$R/gx470__replaytest.txt" 2>&1; fi
  for c in "$HERE"/captures/*.cap.txt(N); do
    cprof=$(sed -n 's/^# profile: *\([^ ]*\).*/\1/p' "$c" | head -1)
    run ${cprof:-unknown} replay_${c:t:r} replay "$c"
  done
fi
[[ -z "$QUICK" ]] && run 4runner_3rdgen_auto drive52 drive --days 52    # crosses the 49.7-day millis() wrap
# 2003-04 trucks (ISO/KWP, trans via mode 01 PID B4) on the TOYOTA_EXT profiles:
# the trans self-check and the connection faults, against a K-line truck
for p in $PROFILES; do
  grep -q 'TRANS_SOURCE *TRANS_TOYOTA_EXT' "$HERE/../../FourRunnerDash/profiles/$p.h" || continue
  build build_${p}_kwp $p kwp $WIRED || { echo "build failed: $p kwp"; exit 1; }
  run ${p}_kwp transcheck transcheck &
  run ${p}_kwp churn churn --cycles $CYC &
  wait
done
# Summary
KNOWN=()
if [[ -n "$LIST" ]]; then for k in $KNOWN; do print -r -- "@known $k"; done; exit 0; fi
bad=0
for f in "$R"/*.txt; do
  n="${f:t:r}"
  if grep -q "^RESULT FAIL\|runtime error\|ERROR: AddressSanitizer" "$f" || ! grep -q "^exit 0" "$f"; then
    known=0; for k in $KNOWN; do [[ "$n" == *__$k ]] && known=1; done
    if (( known )); then echo "KNOWN  $n"; else echo "FAIL   $n"; bad=1; fi
  fi
done
echo "Results in $R"
exit $bad

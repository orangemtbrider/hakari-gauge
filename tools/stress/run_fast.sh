#!/bin/zsh
# The same suite as run_all.sh (it asks run_all.sh for the list: STRESS_LIST=1, so the
# two can never drift apart) and the same pass/fail rules, scheduled for speed:
#   - the builds run in parallel (each is mostly one compile plus arduino-cli's
#     preprocess, which sits idle; build.sh caches the preprocess)
#   - every job goes into ONE queue, longest first, on all cores (run_all.sh waits for
#     the slowest scenario of each profile before it starts the next profile)
#   - each job's time is saved, so the next run starts the slow ones first
#
#   tools/stress/run_fast.sh [quick] [wired]      same options as run_all.sh
#   JOBS=N   parallel jobs (default: number of cores); BUILD_JOBS=N parallel builds (default 4)
#   MIXED=1  drive, parked and values (~75% of the CPU) run on plain builds, ~3.5x faster;
#            everything else keeps ASan/UBSan. For the edit-test loop only: CI, releases
#            and verify_order.sh run with every sanitizer.
# Results: the same folder and file names as run_all.sh. Exit 1 if any check FAILs that
# isn't a KNOWN finding in run_all.sh, or any build fails.
zmodload zsh/datetime
HERE="${0:A:h}"
for a in "$@"; do case "$a" in quick|wired) ;; *) echo "unknown option $a"; exit 1 ;; esac; done
SUF=""; (( ${@[(Ie)wired]} )) && SUF="_wired"
R="$HERE/build/results$SUF"
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}
T0=$EPOCHREALTIME

LISTF="$HERE/build/joblist$SUF.txt"; mkdir -p "$HERE/build"
STRESS_LIST=1 zsh "$HERE/run_all.sh" "$@" > "$LISTF" || { echo "run_all.sh could not list the jobs"; exit 1; }
rm -rf "$R"; mkdir -p "$R/render"
KNOWN=(${(f)"$(sed -n 's/^@known //p' "$LISTF")"})
LONG=(drive parked values)    # the time-based scenarios MIXED=1 moves to plain builds

# 1. The builds, BUILD_JOBS at a time (default 4: each sanitizer build takes ~1 GB, and
#    13 at once thrashed an 8 GB Mac), plus plain twins for MIXED=1
typeset -A BUILT
BL="$HERE/build/buildlist$SUF.txt"; : > "$BL"
while read -r tag log args; do
  [[ "$tag" == @build ]] || continue
  BUILT[$log]=1; print -r -- "$log $args" >> "$BL"
  [[ -n "$MIXED" ]] && print -r -- "${log}_plain $args plain" >> "$BL"
done < "$LISTF"
tr '\n' '\0' < "$BL" | HERE="$HERE" R="$R" xargs -0 -P "${BUILD_JOBS:-4}" -n 1 zsh -c '
  set -- ${=1}; log=$1; shift; zsh "$HERE/build.sh" "$@" > "$R/$log.log" 2>&1' _
for log in ${(k)BUILT}; do
  grep -q '^Built' "$R/$log.log" || { echo "build failed: $log (see $R/$log.log)"; exit 1; }
  [[ -z "$MIXED" ]] || grep -q '^Built' "$R/${log}_plain.log" || { echo "build failed: ${log}_plain"; exit 1; }
done
printf 'builds    %6.1f s (%d)\n' $(( EPOCHREALTIME - T0 )) ${#BUILT}

# 2. The queue, longest first by the last run's times (jobs with no time yet go first)
Q="$HERE/build/queue$SUF.txt"
grep -v '^@' "$LISTF" > "$Q"
TIMES="$HERE/build/job_times${SUF}${${(M)@:#quick}:+_quick}${MIXED:+_mixed}.txt"; touch "$TIMES"
awk 'FILENAME==ARGV[1] { t[$1]=$2; next } { print (($1 in t) ? t[$1] : 99999) "\t" $0 }' "$TIMES" "$Q" \
  | sort -t$'\t' -k1,1 -rn | cut -f2- > "$Q.sorted"

# 3. Run it. A line is "result-name command args..." in shell quoting (paths have spaces).
T1=$EPOCHREALTIME
tr '\n' '\0' < "$Q.sorted" | MIXED="$MIXED" LONG="$LONG" R="$R" \
  xargs -0 -P "$JOBS" -n 1 zsh -c 'zmodload zsh/datetime
  eval "set -- $1"; n=$1; shift
  if [[ -n "$MIXED" && " $LONG " == *" ${n##*__} "* ]]; then 1="${1}_plain"; fi
  s=$EPOCHREALTIME
  "$@" > "$R/$n.txt" 2>&1; echo "exit $?" >> "$R/$n.txt"
  printf "%s %.1f\n" "$n" $(( EPOCHREALTIME - s )) >> "$R/.times.new"' _
printf 'jobs      %6.1f s on %d cores (%d jobs)\n' $(( EPOCHREALTIME - T1 )) $JOBS $(wc -l < "$Q.sorted")
mv -f "$R/.times.new" "$TIMES" 2>/dev/null
sort -k2 -rn "$TIMES" | head -3 | sed 's/^/  slowest: /'

# 4. Summary: the same rule as run_all.sh
bad=0; n=0
for f in "$R"/*.txt; do
  n=$((n+1)); name="${f:t:r}"
  if grep -q "^RESULT FAIL\|runtime error\|ERROR: AddressSanitizer" "$f" || ! grep -q "^exit 0" "$f"; then
    known=0; for k in $KNOWN; do [[ "$name" == *__$k ]] && known=1; done
    if (( known )); then echo "KNOWN  $name"; else echo "FAIL   $name"; bad=1; fi
  fi
done
(( n == $(wc -l < "$Q") )) || { echo "expected $(wc -l < "$Q") results, found $n"; bad=1; }
printf 'total     %6.1f s; %d results in %s%s\n' $(( EPOCHREALTIME - T0 )) $n "$R" "${MIXED:+ (MIXED: not a release check)}"
exit $bad

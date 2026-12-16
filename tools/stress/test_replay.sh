#!/bin/zsh
# Record and replay, end to end, on one profile: the dash's own recorder ("capture on")
# records the fake truck; the capture must replay cleanly with the same results twice;
# a malformed line, an unknown expectation, a wrong expectation and another profile's
# capture must each fail.
# Simulator recordings are for testing replay only (never truck data).
#   tools/stress/test_replay.sh PROFILE     (after tools/stress/build.sh PROFILE)
HERE="${0:A:h}"; P="${1:?profile}"; B="$HERE/build/stress_$P"; W="$HERE/build/replaytest_$P"
rm -rf "$W"; mkdir -p "$W"
bad=0
res() { if eval "$2"; then echo "RESULT PASS | $1"; else echo "RESULT FAIL | $1"; bad=1; fi; }
"$B" record "$W/sim.cap.txt" --minutes 10 > "$W/record.txt"; rc0=$?
res "replay: the dash's recorder writes a capture" '(( rc0 == 0 )) && [[ $(grep -vc "^#" "$W/sim.cap.txt") -gt 100 ]]'
"$B" replay "$W/sim.cap.txt" > "$W/r1.txt"; rc1=$?
"$B" replay "$W/sim.cap.txt" > "$W/r2.txt"
res "replay: a recorded capture replays with every check passing" '(( rc1 == 0 )) && ! grep -q "^RESULT FAIL" "$W/r1.txt"'
res "replay: same RESULT lines on a second run" 'diff -q <(grep "^RESULT" "$W/r1.txt") <(grep "^RESULT" "$W/r2.txt") > /dev/null'
awk 'NR==300{$0="1\t010C\tx\t41 0C\t"}1' "$W/sim.cap.txt" > "$W/bad.cap.txt"
"$B" replay "$W/bad.cap.txt" > "$W/bad.txt"
res "replay: a malformed line is refused with its line number" 'grep -q "^RESULT FAIL | replay: the capture file is well-formed.*line 300" "$W/bad.txt"'
sed 's/^# expect: no-alarm/# expect: no-alrm/' "$W/sim.cap.txt" > "$W/typo.cap.txt"; "$B" replay "$W/typo.cap.txt" > "$W/typo.txt"
res "replay: an unknown expectation is refused" 'grep -q "^RESULT FAIL | replay: every expectation is understood" "$W/typo.txt"'
sed -E 's/^# expect: range COOLANT .*/# expect: range COOLANT 150 160/' "$W/sim.cap.txt" > "$W/wrong.cap.txt"; "$B" replay "$W/wrong.cap.txt" > "$W/wrong.txt"
res "replay: a shown value outside the expected range fails" 'grep -q "^RESULT FAIL | replay: shown values stay in the capture" "$W/wrong.txt"'
awk 'NR==300{sub(/\t[^\t]*$/, "\ttruncated")}1' "$W/sim.cap.txt" > "$W/cut.cap.txt"; "$B" replay "$W/cut.cap.txt" > "$W/cut.txt"
res "replay: a line the recorder cut off is refused" 'grep -q "^RESULT FAIL | replay: the capture file is well-formed.*line 300.*cut this exchange off" "$W/cut.txt"'
sed -E 's/^# profile: .*/# profile: not_this_one/' "$W/sim.cap.txt" > "$W/other.cap.txt"; "$B" replay "$W/other.cap.txt" > "$W/other.txt"
res "replay: a capture from another profile is refused" 'grep -q "^RESULT FAIL | replay: the capture file is well-formed.*recorded on profile" "$W/other.txt"'
echo "exit $bad"
exit $bad

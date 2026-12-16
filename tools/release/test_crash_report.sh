#!/bin/zsh
# Tests tools/release/crash_report.py decode against a real ESP32 build's ELF: addresses
# taken from that ELF's own symbol table must come back as those functions, and a crash
# report from another build (different elf=) must be refused.
#   tools/release/test_crash_report.sh ELF
# ELF: e.g. the FourRunnerDash.ino.elf of any arduino-cli build of this sketch.
ELF="${1:?ELF file from an ESP32 build of the sketch}"
HERE="${0:A:h}"
NM=$(ls ~/.arduino-fourrunner/data/packages/esp32/tools/esp-x32/*/bin/xtensa-esp32-elf-nm | tail -1)
addr() { "$NM" -C "$ELF" | awk -v f="$1" '$3 == f && ($2 == "T" || $2 == "t") { print $1; exit }'; }
fails=0; runs=0
check() { runs=$((runs+1)); if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; fails=$((fails+1)); fi; }
A1=$(addr "maybeSaveMaint()"); A2=$(addr "loop()"); A3=$(addr "tripSaveNow()")
check "symbols found in the ELF" '[[ -n "$A1" && -n "$A2" && -n "$A3" ]]'
SHA8=$(shasum -a 256 "$ELF" | cut -c1-8)
hex() { printf '0x%08x' $(( 16#$1 + 4 )); }
LINE="DIAG crash=task=loopTask pc=$(hex $A1) bt=$(hex $A1),$(hex $A3),$(hex $A2) elf=$SHA8"
OUT=$(print -r -- "$LINE" | python3 "$HERE/crash_report.py" decode --elf "$ELF"); rc=$?
check "decode names the crashing function first" '(( rc == 0 )) && print -r -- "$OUT" | sed -n 2p | grep -q "maybeSaveMaint"'
check "decode names every backtrace frame" 'print -r -- "$OUT" | grep -q "tripSaveNow" && print -r -- "$OUT" | grep -q "loop"'
check "decode gives a source line" 'print -r -- "$OUT" | grep -q "FourRunnerDash.ino:[0-9]"'
BAD="${LINE% elf=*} elf=00000000"
OUT2=$(print -r -- "$BAD" | python3 "$HERE/crash_report.py" decode --elf "$ELF"); rc2=$?
check "a crash from another build is refused" '(( rc2 != 0 )) && print -r -- "$OUT2" | grep -q "^REFUSED"'
OUT3=$(echo "DIAG crash=none" | python3 "$HERE/crash_report.py" decode --elf "$ELF"); rc3=$?
check "no crash saved is reported as such" '(( rc3 == 0 )) && print -r -- "$OUT3" | grep -q "No crash saved"'
SP="${LINE/task=loopTask/task=Tmr Svc}"
OUT4=$(print -r -- "$SP" | python3 "$HERE/crash_report.py" decode --elf "$ELF"); rc4=$?
check "a task name with a space still decodes" '(( rc4 == 0 )) && print -r -- "$OUT4" | grep -q "task Tmr Svc" && print -r -- "$OUT4" | grep -q "maybeSaveMaint"'
OUT5=$(print -r -- "${LINE% elf=*}" | python3 "$HERE/crash_report.py" decode --order no-such-order 2>&1); rc5=$?
check "no elf= with --order asks for --elf" '(( rc5 != 0 )) && print -r -- "$OUT5" | grep -q "pass --elf"'
print -r -- "$OUT"
echo "crash_report: $runs checks, $fails failed"
(( fails == 0 ))

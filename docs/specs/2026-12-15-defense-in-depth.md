# Defense in depth for flashing and releasing gauges (2026-12-15)

Status: in progress on branch `flash-defense-in-depth` (cut from `gx460-support`).
Overall tier: **T2** (firmware that runs in customers' trucks, saved customer data, the flash gate).

## Why

The 2026-12-13 trans-temp audit showed that a gauge can leave the bench with a bug the
tests never reached. The flash gate (`verify_order.sh`, then `flash_unit.sh`) now stops
unchecked source. This work adds the next layers: the gauge protects its own saved data
when the truck's power is bad, it keeps evidence when it crashes, every release leaves a
record, the image on the board is read back and compared, and the tests are tested.

## Out of scope

- Opening a serial port or flashing any board (the bench steps are written down for Alex).
- Pushing, opening a PR, or changing ruleset 29545057 (each needs Alex's yes).
- Buying the bench supply for items 1 and 7 (about CA$60-90).
- Re-verifying or reflashing existing orders.

## Release impact (read before any reflash)

Items 1, 2 and 4 change the firmware, and every file under `FourRunnerDash`,
`tools/stress` and `tools/release` is part of the source fingerprint. Once this branch
is merged, **every existing order needs `tools/stress/verify_order.sh ORDER PROFILE`
again before any reflash**; `flash_unit.sh` will refuse until it has passed.
`FW_VERSION` goes to 1.1.0 so the field log (item 10) can tell the two apart.

Saved data: 1.1.0 reads everything 1.0.0 saved (single values unchanged; the trip,
PID-mask and thermostat records are moved into checked records on first boot). Rolling
a gauge back to 1.0.0 keeps the odometer, oil and heat counters, settings, trans layout
and adapter address, which stay plain NVS entries. It does not keep what changed under
1.1.0 in the moved records: 1.0.0 sees the trips, PID mask and thermostat samples as they
were before the update (stale but valid; a SCAN TRUCK refreshes the mask).

## Items

### 1. Car power (T2)

The CYD's 3.3 V regulator is fed from the truck through a USB adapter. A crank dip or a
slow sag can reset the ESP32 (brownout) or cut power during a flash write.

Build:
- A reset log in flash (CRC-protected, item 2): counts per reset kind (power-on,
  brownout, watchdog, crash, other) and the last 8 reasons. Shown on the INFO page and
  printed by the `diag` serial command.
- A supply guard: routine saves (odometer, heat, trip at a stop) wait while the
  truck's battery reading is low (< 11.0 V) or just moved by 1.0 V or more between two
  readings. They are deferred, not dropped: the next good reading lets them through.
  Saves the owner asks for (settings, odometer entry) are never blocked. With no
  battery reading at all (wired board without a divider) nothing is blocked. A reading
  older than 30 s no longer holds saves, except a low one, which holds for 5 minutes of
  silence (the adapter often drops out during a deep crank or on a dying battery).
- `docs/bench-power-test.md`: crank dips, slow sag and on/off cycling on a bench supply.
- Stress scenario `power`: a crank dip at a stop (no routine save during the dip, the
  save happens after), and power cut during a save (torn write) followed by a reboot.

Acceptance:
- `tools/test/power_guard_test` passes; it fails with the guard's thresholds removed.
- Stress `power` passes on every profile; it fails when the guard is bypassed.
- Reset log counts a simulated brownout boot (stress `power`) and survives reboots.

### 2. NVS checksums (T2)

ESP-IDF's NVS already checksums each entry and keeps the old value until a new one is
complete. Our own record adds what NVS can't know: the layout version, the length, and a
second copy, so a record that is complete but wrong (bit rot, a half-updated struct, an
old layout of the same size) is caught and an older good copy is used.

Build:
- `FourRunnerDash/saved_block.h`: a record = version, sequence number, length, data,
  CRC-32. Two slots per block (A and B); each save writes the older slot. Load = newest
  slot with a good CRC, else the other slot, else the old keys (as 1.0.0 wrote them,
  sanitised as before), else defaults.
- Blocks (as built): `tL`/`tC` last and current trip, `pm` supported-PID mask, `th`
  thermostat samples, `rl` reset log (new, item 1). Single values (odometer, oil, heat,
  settings, trans layout, adapter address) stay plain NVS entries: NVS already
  checksums each entry and swaps it atomically, so a second copy adds nothing there,
  and leaving them alone keeps them readable by 1.0.0.
- Migration: the 1.0.0 keys (`trL`, `trC`, `pidMask`, `thS`) are read only when no
  checked record exists, and are no longer written.

Acceptance:
- `tools/test/saved_block_test` passes: good round trip, every single-byte change in a
  record is caught, torn write falls back to the older slot, both slots bad falls back
  to legacy then defaults, sequence wrap at 255. It fails on a planted bug (CRC check
  skipped).
- New stress `nvs` cases 8-11: torn record that still parses, bit flip in the newest
  slot, both slots bad, new firmware on 1.0.0 flash (migration). Old cases 0-7 still pass.

### 3. CI on the public repo (T1)

Build:
- `.github/workflows/checks.yml`: on every pull request and push to main, run
  `tests/run_tests.sh` (unit tests, all `tools/test` tests) and the quick stress suite.
- `docs/proposals/2026-12-15-required-ci-check.md`: how to make that check required in
  ruleset 29545057. **Alex approves and makes that change; this work does not.**

Acceptance: the steps the workflow runs pass locally on this branch (CI itself can only
run once the branch is pushed, which needs Alex's yes).

### 4. Core dumps (T2)

Finding: the ESP32 core this project builds with (3.3.13) already has
`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y` (ELF, CRC-32), and the `no_fs` partition table
already has a 64 KB `coredump` partition at 0x3F0000. Shipped gauges already save a
dump when they crash; nothing reads it.

Build:
- Firmware: at boot, check the saved dump (`esp_core_dump_image_check`); if there is
  one, keep its summary (task, PC, backtrace) for the INFO page and the `diag` serial
  command. Serial `crash clear` erases it. Host builds compile it out.
- `tools/release/crash_report.py`: turns `diag` output or a raw partition read into
  function names with the build's ELF (`addr2line` from the installed toolchain), and
  `--read PORT` reads the partition with esptool (for Alex at the bench).

Acceptance:
- The firmware compiles for the ESP32 (arduino-cli, build folder on the Toshiba drive).
- `crash_report.py` names the right function for an address taken from a real ELF's
  symbol table, and refuses an ELF from another build.
- On-board check (Alex, bench): `diag` shows "no crash saved" on a healthy board.

### 5. Record and replay (T1)

Build:
- `docs/obd-capture-format.md`: one line per exchange (time, command, latency, raw
  reply, timeout flag), a header naming the profile, truck and adapter, and expectations
  taken from the truck's own gauges.
- Recorder on the gauge (`obd_capture.h`): serial `capture on` / `capture off`. It sits
  between the ELM code and the link and only listens.
- Stress `record FILE`: the dash's own recorder against the fake truck, for testing
  replay only (marked as simulator data, never committed as a seed).
- Stress scenario `replay FILE`: plays a capture as the adapter's answers and runs every
  always-on safety check against it.
- Seeds: only real captures that already exist. If none exist, the folder stays empty
  and the report says so. No invented data.

Acceptance: a replay run on a capture produces the same RESULT lines twice; a capture
with a malformed line is refused with the line number; a capture from another profile
is refused (`tools/stress/test_replay.sh`).

### 6. Mutation testing (T1)

Build: `tools/test/mutate.py`: applies one deliberate bug at a time to a copy of
`trans_check.h` and the alarm logic in the sketch, runs the tests, and lists any bug the
tests did not catch ("survivors"). Also covers the new checked records and power guard.

Acceptance: every mutant is killed, or each survivor is listed in this spec with the test
that was added or the reason it can't be.

### 7. Heat and cold soak procedure (T0, docs)

`docs/soak-test.md`: sun box, freezer, then the 15-check board test, with pass/fail lines.

### 8. Per-unit release record (T1)

Build: `flash_unit.sh` writes `~/.hakari/units/ORDER/release-<time>.json` on every
successful flash: fingerprint, git commit (and whether the tree was clean), library and
core versions, esptool version, board MAC, every part's SHA-256, the readback result,
the simulator results from `verify_order.sh`. `tools/release/release_record.py add-test`
adds later bench results (board test, soak) to the newest record.

Acceptance: the flash-gate test (below) finds a complete record after a good flash and
none after a refused one.

### 9. Golden-image readback (T2)

Build: gate 5 in `flash_unit.sh`: after writing, read every part back from the board with
esptool `read-flash` and compare its SHA-256 to the published (tested) part. Any mismatch
stops with "board does not hold the tested image" and no release record is written.

Acceptance: `tools/release/test_flash_unit.sh` drives `flash_unit.sh` with a fake esptool:
good flash passes; a board that returns one changed byte on readback is refused; and the
same test fails when gate 5 is removed from a copy of the script (planted bug).

### 10. Field feedback log (T1)

Build: `docs/field-feedback.md` (format and the rule) and `tools/release/field_log.py`:
`add` appends an issue to `~/.hakari/field-log.jsonl` (private), keyed by order,
firmware version and truck profile (taken from the newest release record); `report`
groups by symptom and marks any symptom seen twice without a linked regression test.

Rule: **a symptom seen a second time gets a regression test before any fix ships.**

Acceptance: `report` flags a repeated symptom without a test and clears it once a test
is linked (checked on a temporary log).

## Rollback

Every item is in its own commit on this branch. Firmware: flash the previous image from
the update page (see Release impact for what 1.0.0 keeps). Tools: revert the commit.

## Results

Checks run on the Mac (stress builds and the ESP32 compile on the Toshiba drive). "Plant"
= a deliberate bug put into a copy, to prove the check fails when the code is wrong.
Nothing here ran on a board: no serial port was opened and nothing was flashed.

| Item | Check | Result | Plant |
|---|---|---|---|
| 1 Car power | `power_guard_test` | 27/27 | low-volt check removed: 5 fail; jump check removed: 1 fails; the 30 s rule for a low reading (before review): 2 fail |
| 1 | stress `power` (crank dip, recovery, torn save + reboot, brownout count) | pass | guard always "steady": 3 checks fail (dip holds, no writes during the dip, trip save waits) |
| 1 | bench procedure `docs/bench-power-test.md` | written | needs the bench supply (Alex) |
| 2 Flash records | `saved_block_test` | 21/21 | CRC check removed: 4 fail |
| 2 | stress `nvs` 0-11 (8-11 new), `trip` fallback | pass | CRC skipped: nvs 8, `power` torn write and trip fallback fail |
| 3 CI | `.github/workflows/checks.yml` parses; the two jobs' commands pass locally except the known wired finding | done | not run on GitHub (needs a push) |
| 3 | required-check proposal `docs/proposals/2026-12-15-required-ci-check.md` | written | ruleset unchanged (Alex) |
| 4 Core dumps | ESP32 compile (gx460, no boot video) | 1,274,218 B (62%), +7,296 B over base | |
| 4 | the image's embedded ELF hash (offset 0xb0) equals the SHA-256 of the kept ELF, so `elf=` finds the right file | match | |
| 4 | `test_crash_report.sh` against a real ELF (incl. a task name with a space, a report without elf=) | 8/8 | ELF check removed: 1 fails; old task regex: 1 fails |
| 5 Replay | `test_replay.sh gx470`: round trip, same RESULT lines twice, bad line (line number), unknown and wrong expectation, other profile, a cut-off line | 8/8 | replay range check disabled: 1 fails |
| 5 | `obd_capture_test` (the recorder: pass-through, sync, timeout, cut-off reply and command) | 8/8 | recorder before review (no `truncated` flag): 2 fail |
| 5 | real captures | none exist yet | first one needs a truck (Alex) |
| 6 Mutation | `mutate.py`, 24 mutants | first run 20/24; survivors T10, A2/A5 (warnings late), A4, A6, A7 got tests (see commit 203c2cf); rerun after the fixes: all 24 killed (T, S, P in the second full run; A1-A8 rerun on the final code, 8/8) | each new test checked against its plant by hand first |
| 7 Soak | `docs/soak-test.md` | written | docs only |
| 8 Release record | `test_flash_unit.sh` (record written only when all 4 parts read back) | 15/15 | readback bypassed: 7 fail |
| 9 Readback gate | same test, gate 5 | 15/15 | as above |
| 10 Field log | `test_field_log.sh` | 10/10 | repeat flag removed: 1 fails |
| all | `tests/run_tests.sh` | all pass except 2 known | |
| all | quick stress suite (`run_all.sh quick`), every profile incl. 2003-04 KWP and the replay round trip, on the final code | 252 runs, 1,123 checks, 0 failures, 31 min | |

Code review (fresh, high effort, on the 8 commits of this branch): 8 findings, all fixed.
CI timeout raised to 180 min with the measured time (the quick suite takes ~30 min on an
8-core Mac); crash_report.py decodes task names with a space and says to use --elf for a
report without elf=; the recorder marks a cut-off command or reply `truncated` and replay
refuses it; a low battery reading now holds saves for 5 min of silence, not 30 s (the
adapter often drops out in a deep crank); the capture doc says recording slows polling
a little; the release record names its toolchain fields `installed_*`.

Known, not fixed here (a product decision, PR #12's code): `test_wired` fails "sketch
request 21 / 2182 is in the allowlist". The wired allowlist allows only 21 D9 on 7E0,
so a GX460's 21 82 is refused on wired builds and trans shows N/A (fails closed). This
also keeps the CI `unit-tests` job red until it is decided.

Found while building: `tests/run_tests.sh` didn't compile on main since the GX460 commit
(TOYOTA_EXT_REQ/ECHO not extracted). Fixed in 470da60.

Not verified on hardware: the gate-5 readback of the bootloader at 0x1000, the
`crash_report.py read` path, the `diag`/RESTARTS screens, and the recorder on a truck.

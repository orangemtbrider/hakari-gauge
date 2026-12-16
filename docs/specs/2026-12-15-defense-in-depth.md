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

Saved data stays compatible both ways: the new firmware still writes every old flash
key, so rolling a gauge back to 1.0.0 from the update page keeps its odometer,
settings and trips.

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
  battery reading at all (wired board without a divider) nothing is blocked.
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
- Blocks: `mt` odometer/oil/heat, `st` settings, `pm` supported-PID mask, `th`
  thermostat samples, `ex` trans layout check, `tL`/`tC` trips, `ob` adapter address,
  `rl` reset log (new, item 1).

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
- `docs/obd-capture-format.md`: one line per exchange (time, command, raw reply).
- Stress scenario `replay FILE`: plays a capture as the adapter's answers and runs every
  always-on safety check against it.
- Seeds: only real captures that already exist. If none exist, the folder stays empty
  and the report says so. No invented data.

Acceptance: a replay run on a capture produces the same RESULT lines twice; a capture
with a malformed line is refused with the line number.

### 6. Mutation testing (T1)

Build: `tools/test/mutate.sh`: applies one deliberate bug at a time to a copy of
`trans_check.h` and the alarm logic in the sketch, runs the tests, and lists any bug the
tests did not catch ("survivors").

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
the update page (saved data stays readable, see above). Tools: revert the commit.

## Results

Filled in as each item lands (see the end of this file).

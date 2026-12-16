# Continuous improvement: every gauge makes the next one safer

Each flash and each new vehicle model should leave the project knowing more than before:
a profile confirmed on a real truck, a real capture in the stress suite, a test for a
problem that came back. This page is the loop. The tools it uses already exist; this
says when to use them.

## The three loops

### 1. Every order (before it ships)

1. `tools/stress/verify_order.sh ORDER PROFILE` passes on the source as it is now.
2. `tools/release/flash_unit.sh ORDER PORT`: all five gates (fingerprint, build, board,
   write, readback). It writes the release record.
3. The 15-check board test, then
   `release_record.py add-test ORDER board-test PASS|FAIL --log FILE`.
4. Anything odd on the bench (a gate that stopped once, a retry, a slow pairing):
   `field_log.py add ORDER <symptom-tag> "<what happened>" --source bench`. Small things
   count. A symptom only becomes a pattern if each one is written down.

### 2. The first gauge for a vehicle model (a profile marked "No" in the table)

Most profiles in `FourRunnerDash/profiles/README.md` are still unconfirmed on a truck.
The first gauge that ships to one is the chance to confirm it. Ask the owner (or do it at
install) for a 10-minute session with a laptop on the gauge's USB:

1. Key on, engine cold: `capture on`. Start, idle 2 minutes, drive or idle to warm,
   `capture off`. Note the truck's own gauge readings (coolant; trans if it has one).
2. Turn it into a capture (`docs/obd-capture-format.md`), with those readings as
   expectations, and add it to `tools/stress/captures/`. From then on, every stress run
   replays that real truck on that profile.
3. Run `diag` and save the output with the release record (`add-test ORDER diag PASS --log`).
4. If the trans value matched the truck's gauge (or a scan tool), update the profile's
   row to **Yes (year)** and cite the capture. If it didn't, that's a field-log entry and
   the profile stays "No" (or goes to `TRANS_NONE`) until it's understood.

No capture, no "Yes". A profile is confirmed by a recording, never by a guess.

### 3. Review (every 5 orders, or monthly, whichever is first)

Fifteen minutes, from the private units folder:

- `field_log.py report`: any repeated symptom without a regression test? Write the test
  first, then fix (the rule in `docs/field-feedback.md`). Target: zero.
- `flash-log.txt` across units: any `READBACK-MISMATCH`? Two on the same board means
  swap the board; two across boards means look at the cable, the hub or esptool.
- `diag` from gauges that come back: brownouts or crashes in the RESTARTS counts? A
  crash goes through `crash_report.py decode --order ORDER`, and the fix gets a test.
- Profiles table: how many are confirmed on a truck now?
- One line per finding in the lessons list below, with the commit or test that closed it.

## What to watch (the numbers that should improve)

| Measure | Where it comes from | Direction |
|---|---|---|
| Profiles confirmed on a real truck | profiles README table | up |
| Real captures in the stress suite | `tools/stress/captures/*.cap.txt` | up |
| Orders that passed every gate on the first try | `flash-log.txt` | up |
| Readback mismatches | `flash-log.txt` (`READBACK-MISMATCH`) | zero |
| Repeated symptoms without a test | `field_log.py report` | zero |
| Field issues per shipped gauge | field log / release records | down |

## Lessons (newest first)

One line each: date, what happened, what changed (commit, test or profile row).

- 2026-12-16: an overnight test run died when the Mac's battery ran out. Long runs now
  go under `caffeinate -i` on AC power.
- 2026-12-16: mutation testing found 7 alarm and trans-check bugs the tests would have
  missed (e.g. trans never going critical). Each now has a test (203c2cf).
- 2026-12-15: `tests/run_tests.sh` had not compiled since the GX460 commit. CI now runs
  it on every PR.

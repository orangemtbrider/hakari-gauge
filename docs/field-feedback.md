# Field feedback log

Every problem a customer reports (or Alex sees on a shipped gauge) gets one entry, keyed
by the gauge's firmware version and the truck it's in. The point is to see when the same
symptom comes back, on the same truck or across trucks, and to stop fixing it by hand
each time.

## The rule

**A symptom seen a second time gets a regression test before any fix ships.**

A regression test is an automated check that fails on the bug and passes after the fix:
a simulator scenario in `tools/stress/stress.cpp`, a unit test in `tools/test/` or
`tests/`, or a replay of a recorded truck capture (`docs/obd-capture-format.md`). Link
it in the log with `field_log.py link`. Then fix, then `verify_order.sh` for every order
on that profile before reflashing any of them.

## Where it lives

`~/.hakari/field-log.jsonl`, one JSON object per line. Private: it holds order names.
Never in this repo. `tools/release/field_log.py` writes and reads it.

Each entry:

| Field | From |
|---|---|
| `id` | assigned (F1, F2, ...) |
| `at` | when it was logged |
| `order` | the order name |
| `fw_version`, `fingerprint` | the order's newest release record (what's on the gauge) |
| `profile` | the truck profile the gauge was verified for |
| `symptom` | a short, normalised tag, e.g. `trans-na-after-start`, `bt-drop-highway`, `screen-dark-hot` |
| `detail` | what the customer said / saw, in plain words (no personal details) |
| `source` | email, facebook, call, bench, ... |
| `test` | the regression test that covers it, once there is one |

Use the same `symptom` tag for the same problem; `field_log.py report` groups on it.

## Commands

    python3 -I tools/release/field_log.py add ORDER SYMPTOM "what happened" [--source email]
    python3 -I tools/release/field_log.py link SYMPTOM "tools/stress stress_gx460 transcheck: <check name>"
    python3 -I tools/release/field_log.py report

`report` lists each symptom with how many times, on which firmware versions and
profiles, and marks **NEEDS REGRESSION TEST** on any symptom seen twice or more with no
linked test. Its exit code is 1 while any such symptom is open, so it can sit in a
checklist step ("report must be clean before a release").

## Before every release

1. `field_log.py report`: no NEEDS REGRESSION TEST lines.
2. The release notes name every symptom the release fixes, with its test.

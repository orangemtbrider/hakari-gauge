# Stress tests

Runs the dash's real `setup()` and `loop()` on the Mac for simulated days, weeks and months, against fakes for everything outside the board:

- a fake truck (engine, trans and coolant that warm up, climbs that heat the trans, key off/on)
- a fake ELM327 adapter whose replies are parsed by the **real ELMduino library** (the sketch's own patched copy in `FourRunnerDash/src/ELMduino`)
- fake Bluetooth (drops, adapter unplugged, slow or silent adapter)
- a fake touch screen, fake flash storage (counts every write) and a simulated clock (`millis()` can start just before it wraps at 49.7 days)

Everything is compiled with AddressSanitizer and UndefinedBehaviorSanitizer, so a memory error or undefined maths stops the run with the line that caused it. Findings are written up in `docs/stress-test-2026-12.md`.

## Run

```bash
tools/stress/run_all.sh quick
```

`quick` takes about 30 minutes. Without it, the full suite takes longer: every scenario on all 9 vehicle profiles, plus 52 days of driving on the default profile, which crosses the `millis()` wrap. Results go to `tools/stress/build/results/`, one file per profile and scenario. The script exits with 1 if any check fails, except known findings that are listed in `KNOWN`.

Faster, same checks:

```bash
tools/stress/run_fast.sh quick            # same jobs and pass rule as run_all.sh, on all cores
tools/stress/run_fast.sh quick wired      # the wired build, likewise
MIXED=1 tools/stress/run_fast.sh quick    # edit-test loop only: drive/parked/values without sanitizers
tools/stress/golden.sh                    # every page, TRIP included, vs. the reference pictures
```

`run_fast.sh` gets its job list from `run_all.sh` itself (`STRESS_LIST=1 run_all.sh` prints the builds and jobs instead of running them), so the two always run the same checks. It runs the builds 4 at a time (`BUILD_JOBS`; more thrashes an 8 GB Mac) and then every job from one queue, longest first, using the times saved by the last run. Results land in the same folder with the same names. Measured on an 8-core M2 with 8 GB (2026-12-16, 252 jobs, 9 profiles): `run_all.sh quick` 31.4 min; `run_fast.sh quick` 17.0 and 24.6 min on two runs, with the same 252 results and pass counts. The floor is the CPU work, about 6,200 CPU-seconds / 8 cores = 13 min, and the slowest single job (transcheck, 6-9 min) sets the shortest possible run. The repo sitting in an iCloud-synced folder slows every run and can leave duplicate result files ("name 2.txt"); keep checkouts out of iCloud.

`build.sh` caches arduino-cli's preprocess step in `build/pp/`, keyed by a hash of the whole sketch copy (its `local_config.h` included) and the ESP32 core version.

`golden.sh` compares the pictures from `render` and `trip` (234 pages: 9 profiles x 6 pages x 4 extremes, plus 2 TRIP pictures each) with `golden/pages.sha256`. The pictures are deterministic, so any changed pixel shows up. After a deliberate change to the screen, look at the changed pictures, then `golden.sh update`.

One scenario on one profile:

```bash
tools/stress/build.sh gx470
tools/stress/build/stress_gx470 fuzz --loops 2000000 --seed 3
```

### Wired build

`wired` builds the dash with `OBD_LINK_WIRED`: its own K-line and CAN code (`FourRunnerDash/src/wired`) instead of Bluetooth, against fake trucks on the wire. K-line profiles get an ISO 9141-2 engine computer that checks the 5-baud wake-up timing, checksums and the 55 ms gap between requests. CAN profiles (TOYOTA_EXT) get an engine and a transmission computer with multi-frame (ISO-TP) replies. Both answer from the same truck model as the Bluetooth adapter, and every request that reaches the truck goes through the same read-only check.

```bash
tools/stress/run_all.sh quick wired
tools/stress/build.sh gx470 wired
tools/stress/build/stress_gx470_wired churn --cycles 100
```

For wired, the adapter's faults mean: unplugged / out of range = the OBD wires are disconnected, silent = the ECUs don't answer, slow = late replies (some past the protocol limits), fuzz = corrupt frames (flipped bits, lost checksums, junk, broken multi-frame replies, "response pending", other CAN traffic). `elmcrash` is Bluetooth-only. The fake board has the battery divider fitted (`WIRED_VBAT_PIN`), as the carrier board will.

| Scenario | What it attacks |
|---|---|
| `drive --days N` | Daily driving and parking, walking through every units / LED / screen mode. Checks live readings, flash writes per hour and the odometer |
| `fuzz --loops N` | Adapter replies of garbage, truncated, oversized, error messages, odd-length hex, wrong headers and broken multi-frame replies |
| `churn --cycles N` | Bluetooth drops (including mid-reply), adapter unplugged, key off/on, stalls, silent or slow adapter. Checks it recovers each time |
| `touch --minutes N` | Random taps, holds and off-screen presses on every page, with units flipped mid-reading |
| `rollover` | Starts 20 minutes before `millis()` wraps, with confirms, the keypad and the trend fit running across the wrap |
| `values` | Alarm hysteresis near a limit, the trend estimate on flat/noisy/falling temps, fuel economy edge cases, extreme raw values, sensor dropout, stop-and-go flash writes. Regression tests for M2 (chirp cooldown) and L1 (one save per stop) |
| `nvs --case 0..7` | Start-up with missing, wrong-type or nonsense saved values |
| `parked` | Key off for 4 hours with the dash still powered. Regression test for M1: slow probing, grey `KEY OFF?`, dim screen, LED off, quick recovery on key-on or a tap, and a silent ECU with the engine running stays red |
| `movetruck` | The dash moves from a 4-cyl (no bank 2) to a V6 and back without a restart. Regression test for the sticky PID scan: bank 2 fuel trims must show on the V6, and the saved answer is only rewritten when it changes |
| `trip` | The TRIP page's summary: an engine and trans warning are counted, the hottest temps and the background code check fill in, the trip is saved at stops and warnings (not every second), it becomes the last trip after a power loss and after key-off with the dash still on, and a bad saved record is ignored. `trip OUTDIR` also saves PPMs of the page |
| `render OUTDIR` | Extreme values on every page, saved as PPM pictures |
| `transcheck` | Trans self-check on TOYOTA_EXT profiles (build with `kwp` for a 2003–04 B4 truck): a cold start confirms the reading, switches to a truck using one byte earlier (21D9 only), fails to N/A + badge (no alarm) on a truck neither fits, recovers, survives a reboot, and a warm start decides nothing |
| `thermolearn` | Learned thermostat threshold: manual value until 8 good trips, learned and capped at the range top, catches a truck stuck below its normal level, frozen after, failing trips aren't samples, never below the manual, a towing outlier doesn't move it, survives a reboot. Profiles without `THERMO_OK_MAX_C`: unchanged plain check |
| `elmcrash` | Regression test for finding E1: malformed and 256-character multi-line replies must not crash ELMduino |

Common options: `--seed N`, `--start-ms N` (the clock at power-on), `--log FILE` (the dash's serial output).

Checks that run on every pass of `loop()`:

- **Read-only:** every command sent is a read. Mode 04 is allowed only after two separate taps on CLEAR/CONFIRM. 21D9 is only sent on CAN `TRANS_TOYOTA_EXT` trucks with header 7E0. No-trans profiles never ask for trans temp.
- **On screen:** no reading is NaN or infinite, and no text shows `nan`, `inf` or an overflowed number.
- **State:** the page, connection state, code counts and 21D9 step stay valid.
- **Watchdog:** the longest gap between watchdog feeds stays under the 90 s limit.

The plain build (`build.sh PROFILE plain`) has no sanitizers and counts heap memory, for leak checks:

```bash
build/stress_4runner_3rdgen_auto_plain drive --days 4
```

# Firmware audit: smoothness, accuracy, reliability (2026-12-16)

Read-only audit of the whole firmware (sketch, patched ELMduino, wired K-Line/CAN stack)
on both paths: Bluetooth ELM327 (VP11) and the wired build. Nothing was changed.
Figures are labelled: **[code]** read in the source, **[std]** from SAE J1979 / ISO
9141-2 / ISO 14230 / ISO 15765-4, **[sim]** from the stress harness (its fake adapter
answers in 25-70 ms on CAN and 90-160 ms on K-Line: a model, not a truck), **[est]**
an estimate. **No real truck timing exists yet**; the first `capture on` recording
replaces every [est] below.

## The short answer: 100x isn't available in any of the three, and here's why

| Factor | Today | Realistic best | Multiple | What sets the ceiling |
|---|---|---|---|---|
| Smoothness: K-Line | ~1.0 s per temp/speed, ~0.33 s RPM [est] | ~0.45 s speed, ~0.25 s RPM | 1.2-1.5x overall (2-3x for speed/RPM by reweighting) | ISO 9141-2: 55 ms minimum gap between requests + ECU answer window = ~118 ms per reading (~8.5/s) [std], shared by every value |
| Smoothness: Bluetooth CAN | ~0.43 s per value, ~0.15 s RPM [est] | ~0.2 s / ~0.08 s | 2-3x | Bluetooth round trip + ELM processing, ~20-40 ms per exchange [est] |
| Smoothness: wired CAN | ~0.13 s per value [est] | ~25-35 ms cycle | 4-6x | ECU answer time and its own update rate; keeping diagnostic load on the truck's bus small; people can't read digits faster than ~3-5 changes/s |
| Accuracy: raw values | coolant/IAT 1 °C, speed 1 km/h, RPM 0.25 [std] | same | 1x | The truck sends whole steps (quantisation). Formulas already match J1979 and display rounds correctly [code]. Showing more digits would invent data |
| Accuracy: odometer/trip | ~2-3% (tyre wear, build-time correction) [est] | ~0.2-0.3% | ~10x | Can only match the truck's own speed sensor; 1 km odometer resolution over the calibration distance |
| Accuracy: fuel economy | ~5-10% [est] | ~1-2% | ~5x | MAF sensor accuracy, fuel blend and density, pump shut-off repeatability |
| Reliability: wrong/stale value shown as live | a few known holes | 10-50x fewer | 10-50x | K-Line's 8-bit checksum lets ~1 in 256 corrupted frames through [std]; plausibility checks catch most of the rest |
| Reliability: UI freezes | up to ~20 s during Bluetooth connect [sim] | ~10x shorter | ~10x | |
| Reliability: time without data after a crank | ~40-60 s [est] | ~15-20 s | 2-3x | Bluetooth reconnect + ELM init, or the K-Line 5-baud wake (~2.5 s) [std]; the CYD has no power hold-up, so a deep crank (ISO 16750-2 goes to ~6 V) resets it whatever the firmware does |

The display is never the limit: a big number redraws in ~3 ms over the 40 MHz bus
[code + arithmetic]. The way past the power and Bluetooth ceilings is hardware: the
wired carrier board with a buck converter and hold-up capacitor.

## Verified findings (checked in the code, not just reported)

1. **Replies are read one character per loop pass** (FourRunnerDash.ino:1921 calls
   `get_response()` once; ELMduino.cpp:2460-2468 reads one byte). A mode 01 reply is ~11
   characters, a 21D9 reply ~50, so every exchange is stretched by (characters - 1) x
   loop time. Free speed-up on every path.
2. **The trans request `21D9` has no reply count** (line 146), so wired CAN waits an
   extra 50 ms after every complete trans reply (can_isotp.cpp:7, :99) and the ELM waits
   its own timeout for more ECUs.
3. **A failed or junk speed reply throws away distance** (`breakPairs` :1752 resets
   `lastSpeedMs`): the stretch around every failure isn't counted, so the odometer and
   trip read low by ~2x the speed-failure rate [est].
4. **An adapter that reboots behind a live Bluetooth link is never set up again**
   (CS_RUNNING leaves only on `!linkUp()`, :4209). Its settings (echo, spaces, header)
   go back to defaults and the screen blames the ECU.

## Ranked roadmap

### Tier 1: cheap, low risk, do first (each with a stress test that fails on today's code)
| # | Change | Factor | Gain |
|---|---|---|---|
| 1 | Read every waiting byte per pass | smooth | 1.2-1.4x on wired CAN, less elsewhere [est] |
| 2 | Keep distance across a single failed speed reply (the 5 s gap rule alone decides) | accurate | removes the ~2x-failure-rate odometer leak |
| 3 | Staleness per reading: speed and RPM 3 s, temps 10 s (today 10 s for all) | accurate | a 9 s old speed no longer looks live |
| 4 | Re-initialise the adapter after ~3 timeouts in a row or an "ELM327"/"STOPPED" banner; say "ADAPTER NOT RESPONDING" | reliable | adapter resets recovered in ~12 s instead of never [est] |
| 5 | Strict reply framing: header only at a byte boundary at the start of a frame | reliable | closes a wrong-value-as-live path |
| 6 | Heap numbers (free, largest block) in `diag` | reliable | turns the String/fragmentation question into a measurement |
| 7 | Harness: model Bluetooth's slow disconnect (~20 s supervision timeout), adapter reboot with the link up, ELM "STOPPED" | all | the tests then cover what trucks actually do |

#### Tier 1 as built (branch `firmware-tier1`)
Each check below failed on the code before the change and passes after it
(`tools/stress/build/stress_gx470_plain link`, Bluetooth, and `..._wired_plain`).
Measured in the harness (fake truck and adapter, not a real truck).

| # | What was built | Before | After |
|---|---|---|---|
| 1 | `pollStep` reads every waiting byte (bounded by the buffer size) | 25.1 ms from a reply's prompt to the next request; 9,420 exchanges in 10 min (BT) | 2.6 ms; 14,549 exchanges (+54%). Longest gap between speed readings 865 → 597 ms (BT), 573 → 327 ms (wired) |
| 2 | `breakPairs` no longer resets the speed pair; `addDistance`'s 5 s rule decides | km count -11.3% (BT), -9.5% (wired) with 5% of replies lost | -0.01% / +0.00%; clean link -0.02% either way |
| 3 | `formatValue` shows `--` for speed and RPM once overdue by 3 of their usual gaps (at least 3 s). The usual gap is a slow average that counts a long gap as at most twice the usual one, and time spent in a blocking code job isn't counted. Display only: trip, km and alarms still see the reading until `STALE_MS` | a speed that stopped coming showed for 9.9 s (BT) / 10.0 s (wired) | `--` within the 3 s limit |
| 4 | `adapterTrouble`: 3 timeouts/STOPPED/overflows in a row, 8 unreadable replies in a row, or a reply that echoes the command or carries the "ELM327" banner, sets the adapter up again (CS_ELM_INIT, the power-on path, without the splash or beep). After 2 ECU timeouts the adapter is asked its own question (ATRV): if it answers, the ECU is just quiet (key off, or an ECU fault) and its silence stops counting, so a K-line adapter whose key-off bus search outlasts the timeout isn't taken for dead. Nothing counts before the ECU's first answer. Status line: `ADAPTER SILENT` (wired `OBD LINK SILENT`, no wider than `ECU NOT RESPONDING`) after 2 timeouts in a row; `KEY OFF?` comes first. STOPPED counts as a timeout, not an instant re-init: the ELM says it whenever it's interrupted, which isn't a reset | adapter rebooted with the link up: never set up again (echo stayed on); status said nothing for 24.4 s of a slow Bluetooth drop | set up again (ATE0 resent) and live within 15 s, no beep; status within 12 s; 10 min key off with every bus search past the timeout: no restart |
| 5 | `framedReply` for mode 01: after any adapter text, only whole frames of exactly header + n bytes (two ECUs answering still decode); another module's refusal (`7F xx xx`) is skipped. Freeze frame, scan and 21D9 keep `hexAfter` | a late RPM reply glued in front read the speed as 65 km/h (true 60) for 3.8 s over 5 tries | never; 11 new unit cases in `tests/test_dash_logic.cpp` |
| 6 | `diag` prints `heap_free`, `heap_min`, `heap_block`, `loop_max_ms` (longest gap between two loop passes while running, code jobs included; connecting and adapter set-up aren't counted) and `adapter_restarts` | not reported | reported (host build prints fixed heap numbers) |
| 7 | Harness: ELM echo state (ATE0/ATE1, reset by ATZ/ATD), `adReboot()` (defaults + unsolicited banner), Bluetooth supervision timeout (`supervisionMs`, link looks up with no data, a short power blip still kills it), `garble` and `dropPct` faults (a lost reply never hits the same request twice in a row), a slow key-off bus search, the truck's true distance, and the new `link` scenario (in `run_all.sh` and `verify_order.sh`) | | |

ESP32 build: 1,270,622 → 1,272,486 bytes (+1,864), RAM +32 bytes.

Checks run on the final code: unit tests (all pass but the two known wired allowlist
ones, "sketch request 21/2182 is in the allowlist"); quick stress suite, Bluetooth: 261
runs, 1,285 checks passed, 0 failed (36 min); wired: 251 runs, 1,319 passed, 122 failed,
every failing check also failing on the code before tier 1 (below); the dash simulator's
9 screens pixel-identical before and after; plants (the old beep, the old key-off
counting) caught by their checks. A code review found 3 important and 4 minor issues,
all fixed above (mid-drive re-init no longer shows the splash or beeps; key-off K-line
searches don't count; refusal frames are skipped; loop time counts running passes only;
the usual gap can't be stretched by an outage; code jobs don't make speed overdue; the
status text no wider than before).

Found along the way, not fixed here:
- **Wired, pre-existing:** `movetruck` fails on 9 wired profiles ("bank 2 trims show after
  the adapter moves to a V6": LTFT2 `onTruck=0`), identically on the code before tier 1.
  Not yet investigated. The other wired failures are the known 21 / 2182 / 7E1 allowlist
  finding (PR #12); because of it, gx460 wired never reaches live readings, so its `link`
  checks (and most of its scenarios) don't run on wired.
- **Pre-existing, fixed on this branch:** the dash simulator (`tools/sim`, used by the look
  customizer) stopped building with PR #13's crash reports (`esp_core_dump.h`) and the
  saved-block `Preferences::isKey`. It now builds with `HAKARI_HOST`, and its sample
  readings are fresh so speed and RPM don't preview as `--`.
- ELMduino drops the first reply after a K-line `BUS INIT: ...OK` (the ':' sends it down
  the multi-line parser, which takes both lines for headers). One reply per connect; same
  before and after.

### Tier 2: real gains, need a decision or a bench check
| # | Change | Factor | Gain | Why it needs you |
|---|---|---|---|---|
| 8 | Hold a "lost while hot" warning when a trans/coolant alarm's data disappears | reliable | the warning survives a drop on a hot climb | Today's rule (a stale reading drops its alarm, tested since this morning) is deliberate; this adds a separate marker that never raises a new alarm. Your call on how it looks |
| 9 | Odometer calibration on MAINT (type the truck's odometer at the start and after 300+ km) | accurate | ~10x on distance | A new owner-facing screen |
| 10 | Fill-up calibration for fuel economy; count zero fuel in decel fuel-cut | accurate | ~5x on economy | A new owner-facing step |
| 11 | `21D91` (one reply) for trans | smooth | ~1.6x cycle on wired CAN | Safety-critical path; a clone adapter might cut a multi-frame reply short: needs one GX470 bench capture |
| 12 | Weight the MAIN poll list to what's on screen (speed/RPM more, temps capped at 2 s) | smooth | 2.2x speed on K-Line | Temps slow from ~1.0 s to ~1.4 s: a trade-off |
| 13 | Faster key-on: drop six fixed 100 ms delays, remember the protocol | smooth | 2-4 s sooner first reading on K-Line [est] | Patches the ELMduino copy |
| 14 | Move Bluetooth connect into its own task | reliable | no more ~20 s UI freeze while searching | Adds concurrency (medium-high risk) |
| 15 | Wired: K-Line keep-alive when idle, probe back-off, CAN driver restart checks | reliable | fewer 2.3 s wired freezes, no stuck "CAN ERROR" | Wired build only |
| 16 | Wired allowlist: 2182 and 7E1 (read-only) | accurate | GX460 trans on wired | Same decision as PR #12's known finding |

### Tier 3: largest gains, highest risk (only after real captures)
| # | Change | Gain | Risk |
|---|---|---|---|
| 17 | Several readings per CAN request (J1979 allows up to 6) | 2-2.5x on CAN | New parser, allowlist change, clone-adapter behaviour |
| 18 | OBD and drawing in separate tasks | touch stays live on wired K-Line | Shared readings need locking |
| 19 | Settle the Toyota trans scale (7/1800 vs 1/256; differ by up to ~0.9 °C) | accuracy of trans | Needs one hot comparison against Techstream |

Checked and not worth doing: a faster display bus (beyond the ILI9341's rating, saves
~1.5 ms), more ELM adaptive-timing tweaks once reply counts are in.

## What would turn estimates into measurements
1. One `capture on` recording on a CAN truck and one on a K-Line truck (exchange timing,
   real reply shapes).
2. A loop-time counter in `diag` (several fixes depend on the real loop time). Built in
   tier 1 (`loop_max_ms`); still needs reading off a real unit after a drive.
3. The bench crank test (docs/bench-power-test.md) for the reconnect numbers.

Every change here touches the OBD path or alarms: tier T2 under the engineering
playbook (failure-mode table, a stress test that fails first, review, `verify_order.sh`).

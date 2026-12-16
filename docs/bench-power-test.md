# Bench power test: crank dips, slow sag, on/off cycling

What it proves: a gauge survives the truck's bad power without losing or garbling
what it saved (odometer, oil, settings, trips), and every brownout restart is counted.
Run it on one board per hardware batch (new board seller, new USB adapter, new cable)
and after any firmware change to saving or start-up. Firmware 1.1.0 or later (it has
the `diag` command and the restart log).

Needs Alex's yes before buying: an adjustable bench supply, 0-30 V / 5 A with an output
on/off button (about CA$60-90). The simulator already checks the same rules
(`tools/stress/stress_PROFILE power`, `nvs --case 8..11`); this is the real hardware.

## Set-up

- Supply → the 12 V-to-USB adapter the customer gets → USB cable → gauge. Never 12 V
  straight into the board.
- Laptop on the gauge's USB only for the `diag` reads between steps, not powering it
  (use a USB data-only cable or read `diag` after each step with the supply on).
  *A laptop on USB powers the board and hides the dip.* If the board has only one USB
  port, unplug the laptop during each dip and plug it back in to read `diag`.
- Optional: an OBD-II female breakout on the same supply with the customer's VP11
  plugged in. Only then does the gauge see a battery reading and hold its routine saves
  during a dip (the saves wait for the truck's reading; on a bench without the adapter
  there is no reading, so nothing is held, by design).
- Before starting: set the odometer to 123456 km and the oil reminder on the MAINT page,
  pick NIGHT screen mode and F/MPH on INFO. Write down what INFO shows for RESTARTS.
  Send `diag` and save the output as `bench-power-before.txt`.

## 1. Crank dips (20 times)

Each dip: 12.6 V → as low as stated → back to 12.6 V. Turn the knob fast (well under
1 s) or use a preset.

| # | Dip to | Hold | Repeat |
|---|---|---|---|
| 1a | 10.5 V | 1 s | 10 times, 30 s apart |
| 1b | 9.0 V | 1 s | 5 times, 30 s apart |
| 1c | 6.0 V (cold crank) | 0.2-0.5 s | 5 times, 60 s apart |

Pass:
- The gauge either rides through (no restart) or restarts cleanly to the boot video.
- After each restart the odometer, oil, screen mode and units are exactly as set.
- `diag` afterwards: `brownout=` went up by at most the number of dips that restarted it;
  `freeze=0`, `crash=0`, `crash=none`.
- No "Crash saved" line on INFO.

## 2. Slow sag (once)

12.6 V down to 7.0 V in 0.1 V steps every 15 s (about 14 min), then back up to 12.6 V
in one step.

Record: the supply voltage where the screen went dark, and where it came back. (That is
the USB adapter's drop-out, not the gauge's.)

Pass: same as 1; and `diag` shows at most one brownout per drop-out. Saved values intact.

## 3. On/off cycling (50 times)

Output on 20 s / off 5 s, 50 times (about 21 min). Then 10 more with the gauge on the
TRIP page while the fake truck or a real VP11 is connected, so trips are being saved.

Pass:
- 50/50 cold starts reach the main page.
- Odometer, oil, settings unchanged; TRIP shows a last trip or nothing, never garbage.
- `diag`: `power-on=` went up by the number of cycles; `flash_records_bad=` may be above 0
  (that is the checked records catching a save cut off mid-write and using the older
  copy), but no setting or trip shows wrong values.

## Record the result

    python3 -I tools/release/release_record.py add-test ORDER bench-power PASS --log bench-power-after.txt \
        --note "dips 20/20, sag: dark at X.X V back at Y.Y V, cycles 50/50"

A FAIL stops shipping that board/adapter combination until the cause is understood.
Write the finding into the field log (docs/field-feedback.md) and add a simulator case
before any fix.

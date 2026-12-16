# Heat and cold soak test

What it proves: a gauge that sat in a parked truck in summer sun, or overnight in a
prairie winter, still starts, reads and saves correctly. Run it on one board per
hardware batch and before advertising any temperature claim. It is a written
procedure only: no tooling, no firmware change.

Known limits (research/temperature-rating-2026-12-14.md, private): the CYD board's seller
rates it -20 to 70 °C operating and -30 to 80 °C storage; the ESP32 module and ILI9341
driver chip are -40 to 85 °C; the LCD panel is the weak link. Dashboards in direct sun
measured about 69 °C after an hour, sometimes over 74 °C. So the sun box goes a little
past the board's operating limit on purpose and stays under its storage limit.

## Equipment

- A thermometer with a probe (or a cheap thermocouple meter) taped next to the gauge.
- Sun box: a dark closed box (or the truck's own dashboard) in direct sun, gauge face up.
- Freezer: a household chest or upright freezer (usually -18 to -20 °C), a zip bag with
  a silica pack around the gauge so it doesn't frost.
- The gauge, its USB adapter and cable, the laptop with the board test script.

## Before

1. Flash with `tools/release/flash_unit.sh` as normal (all five gates).
2. Run the 15-reset board test and the 8-minute soak at room temperature. It must pass.
3. Set the odometer and oil, pick NIGHT and F/MPH (so lost settings are obvious).
4. Send `diag`, save it as `soak-before.txt`.

## Heat

1. Gauge off, in the sun box. Wait until the probe reads **70-75 °C** and holds it for
   **1 hour**. Do not go past 80 °C (storage limit).
2. Power the gauge from its USB adapter **while still hot**. Pass: it starts to the main
   page within 30 s. Note if the LCD is dark, washed out or slow, and how long until it
   looks normal (a hot LCD going dark and then recovering is a known LCD behaviour, not a
   failure; not recovering after it cools is).
3. Leave it on in the box for **30 minutes**. Pass: no restart, readings keep updating
   (with the fake truck or a VP11), the heartbeat dot keeps flipping.
4. Take it out, let it cool to room temperature, then the **15-reset board test**.
   Pass: 15/15 clean, soak PASS.

## Cold

1. Gauge off, in the bag, in the freezer for **at least 4 hours** (probe at -18 to -20 °C).
2. Take it out and power it **within 1 minute** (before it warms). Pass: it starts; note
   how slow or dim the LCD is and how long until it's normal.
3. Leave it on at room temperature with condensation wiped from the outside only
   (do not open the bag until it's above the dew point, about 30 min).
4. **15-reset board test** once it is at room temperature. Pass: 15/15 clean, soak PASS.

## After

- Send `diag`; compare with `soak-before.txt`. Pass: `crash=none`, `freeze=` and
  `crash=` unchanged, `brownout=` unchanged (a brownout here means the adapter or cable
  struggled, which is a finding), odometer/oil/settings unchanged.
- Record it:

      python3 -I tools/release/release_record.py add-test ORDER soak-heat PASS --log heat-boardtest.log --note "75 C 1 h, LCD normal after 40 s"
      python3 -I tools/release/release_record.py add-test ORDER soak-cold PASS --log cold-boardtest.log --note "-19 C 4 h, slow LCD 2 min"

## What not to claim from it

One board passing is a check, not a rating. Don't advertise "automotive rated" or a
temperature range beyond the parts' own ratings above.

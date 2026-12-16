# Real truck captures

Recorded OBD traffic from real trucks, for `stress_PROFILE replay FILE`
(format and rules: `docs/obd-capture-format.md`).

**None yet.** As of 2026-12-15 no real OBD traffic had been recorded: the logs in the
order folders are bench boots with no truck attached. Nothing here may be made up or
edited to look like a truck; simulator recordings (`stress_PROFILE record`) are only for
testing replay and live in `tools/stress/build/`, never here.

Adding one (no VINs, names, Bluetooth addresses or MACs in it):

1. Record with `capture on` / `capture off` over USB (115200 baud) and save the serial text.
2. Turn it into a capture:

       { echo '# hakari-capture 1'; grep '^# ' serial.txt | grep -v '^# hakari-capture'; \
         grep $'^CAP\t' serial.txt | cut -f2-; } > gx460-coldstart-2026-12-20.cap.txt

3. Fill in the `# truck:`, `# adapter:` and `# recorded:` lines, and add `# expect:` lines
   for what the truck's own gauges showed.
4. `tools/stress/build/stress_gx460 replay tools/stress/captures/gx460-coldstart-2026-12-20.cap.txt`
   must pass before it's committed. Then it runs in `run_all.sh` on its profile.

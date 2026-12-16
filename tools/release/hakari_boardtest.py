#!/usr/bin/env python3
"""Bench test for one flashed Hakari board, over its USB serial port.

One script for every unit: what the board must report comes from the order's
build record (~/.hakari/units/<order>/build.json, written by
`hakari_unit.py build`), or from --expect.

  hakari_boardtest.py --order ORDER --port /dev/cu.usbserial-XXXX [--resets 15] [--soak 480]
  hakari_boardtest.py --expect "HAKARI fw=1.0.0 unit=ABC123 profile=..." --port ...
  hakari_boardtest.py --order ORDER --replay board-serial.txt     # re-check a saved log, no board

What it checks:
  - each reset: exactly one boot (one ROM "rst:0x" banner), the identity line
    matches EXACTLY, the boot finished (the "Vehicle profile:" line, plus the
    "Boot video:" line when --video is set, with fps not below --min-fps), and
    no fault text (Guru Meditation, Backtrace, panic, brownout, watchdog...).
  - soak: one boot and no faults for --soak seconds.
Each reset stops listening as soon as the boot is confirmed and --settle seconds
have passed with no fault (the old per-unit scripts always waited 12 s).

It only toggles DTR/RTS to reset the board. It never writes flash, never sends
anything to the truck side, and opens nothing but the port it is given.
"""
import argparse, json, os, re, sys, time

FAULT = re.compile(r"Guru Meditation|Backtrace|abort\(\)|panic|Brownout|TG1WDT|RTCWDT|assert failed|"
                   r"Boot video skipped|Restarted after a fault")
IDENT = re.compile(r"HAKARI fw=\S+ unit=\S+ profile=[^\r\n]*")
BANNER = re.compile(r"rst:0x[0-9a-f]+ \(")
VIDEO = re.compile(r"Boot video: (\d+) frames in (\d+) ms \(([\d.]+) fps\)")
DONE = re.compile(r"Vehicle profile: [^\r\n]+\r?\n")


def expected_identity(a):
    if a.expect is not None:
        if not a.expect.strip().startswith("HAKARI fw="):
            sys.exit('--expect must be the whole identity line, e.g. "HAKARI fw=1.1.0 unit=ABC123 profile=..."')
        return a.expect.strip()
    units = a.units or os.environ.get("HAKARI_UNITS") or os.path.expanduser("~/.hakari/units")
    p = os.path.join(units, a.order, "build.json")
    if not os.path.exists(p):
        sys.exit(f"No build record {p}. Build the order with hakari_unit.py build first, or pass --expect.")
    with open(p) as f:
        b = json.load(f)
    return f"HAKARI fw={b['version']} unit={b['unit']} profile={b['profile']}"


def check_boot(text, want, video, min_fps):
    """Judge one reset's serial output. Returns (ok, done, detail)."""
    m = BANNER.search(text)
    seg = text[m.start():] if m else text          # ignore leftovers from before the reset
    boots = len(BANNER.findall(seg))
    idents = IDENT.findall(seg)
    fault = FAULT.search(seg)
    vid = VIDEO.search(seg)
    done = bool(DONE.search(seg)) and (vid is not None or not video)
    problems = []
    if boots != 1: problems.append(f"boots={boots}")
    if not idents: problems.append("identity missing")
    elif any(i.strip() != want for i in idents): problems.append(f"identity WRONG: {idents[0].strip()!r}")
    if fault: problems.append(f"fault: {fault.group(0)}")
    if video:
        if not vid: problems.append("boot video line missing")
        elif float(vid.group(3)) < min_fps: problems.append(f"video {vid.group(3)} fps < {min_fps}")
    if not done and not fault: problems.append("boot did not finish")
    detail = (vid.group(0)[12:] if vid else "") + ("; " + ", ".join(problems) if problems else "")
    return not problems, done or bool(fault) or boots > 1, detail.strip("; ")


class Port:
    BIS, BIC, RTS, DTR = 0x8004746C, 0x8004746B, 4, 2   # macOS TIOCMBIS / TIOCMBIC

    def __init__(self, path, log):
        import termios
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        t = termios.tcgetattr(self.fd)
        t[0] = 0; t[1] = 0; t[2] = termios.CS8 | termios.CREAD | termios.CLOCAL; t[3] = 0
        t[4] = t[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, t)
        self.log = log

    def reset(self):
        import fcntl, struct
        fcntl.ioctl(self.fd, self.BIC, struct.pack("I", self.DTR))
        fcntl.ioctl(self.fd, self.BIS, struct.pack("I", self.RTS)); time.sleep(0.15)
        fcntl.ioctl(self.fd, self.BIC, struct.pack("I", self.RTS))

    def read_until(self, secs, stop=None, settle=0.0):
        """Read up to secs; once stop(text) is true, read settle seconds more and return."""
        end = time.monotonic() + secs; out = b""; stop_at = None
        while time.monotonic() < end and (stop_at is None or time.monotonic() < stop_at):
            try:
                out += os.read(self.fd, 4096)
            except BlockingIOError:
                time.sleep(0.02)
            if stop_at is None and stop and stop(out.decode("utf-8", "replace")):
                stop_at = time.monotonic() + settle
        t = out.decode("utf-8", "replace"); self.log.write(t); self.log.flush()
        return t


def replay_segments(path):
    text = open(path, encoding="utf-8", errors="replace").read()
    parts = re.split(r"\n===== (reset \d+|soak) =====\n", "\n" + text)
    return [(parts[i], parts[i + 1]) for i in range(1, len(parts) - 1, 2)]


def soak_verdict(t, secs):
    boots = len(BANNER.findall(t)); faults = FAULT.findall(t)
    ok = boots == 1 and not faults
    # Zero faults in T seconds only rules out fault rates above 3/T at 95% confidence
    # ("rule of three"): that is all a short soak can prove.
    bound = 3 / secs * 3600 if secs else float("inf")
    return ok, f"boots={boots} faults={len(faults)}; 0 faults in {secs:.0f} s rules out > {bound:.1f} faults/hour (95%)"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--order"); g.add_argument("--expect", help="the exact identity line")
    ap.add_argument("--units", help="private units folder (default ~/.hakari/units)")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--port"); src.add_argument("--replay", help="a saved log from this tool or the old boardtest_*.py")
    ap.add_argument("--resets", type=int, default=15)
    ap.add_argument("--soak", type=float, default=480, help="seconds; 0 skips it")
    ap.add_argument("--timeout", type=float, default=12, help="max seconds per reset")
    ap.add_argument("--settle", type=float, default=1.5, help="seconds to keep listening after the boot finished")
    ap.add_argument("--video", action="store_true", help="the image has a boot video: require its line")
    ap.add_argument("--min-fps", type=float, default=14.0)
    ap.add_argument("--log", default="boardtest.log")
    ap.add_argument("--json", help="write the result here too")
    a = ap.parse_args(argv)
    want = expected_identity(a)
    print(f"expect: {want}")
    res = {"expect": want, "resets": [], "soak": None}
    t0 = time.monotonic()

    if a.replay:
        segs = replay_segments(a.replay)
        resets = [s for s in segs if s[0].startswith("reset")]
        soak = next((t for n, t in segs if n == "soak"), None)
        for n, t in resets:
            ok, _, d = check_boot(t, want, a.video, a.min_fps)
            res["resets"].append({"ok": ok, "detail": d}); print(f"{n:>9}: {'OK  ' if ok else 'FAIL'} {d}")
        if soak is not None:
            ok, d = soak_verdict(soak, a.soak); res["soak"] = {"ok": ok, "detail": d}
            print(f"     soak: {'OK  ' if ok else 'FAIL'} {d} (soak length taken from --soak)")
    else:
        log = open(a.log, "w")
        port = Port(a.port, log)
        for i in range(a.resets):
            log.write(f"\n===== reset {i + 1} =====\n"); s = time.monotonic()
            port.reset()
            t = port.read_until(a.timeout, lambda x: check_boot(x, want, a.video, a.min_fps)[1], a.settle)
            ok, _, d = check_boot(t, want, a.video, a.min_fps)
            res["resets"].append({"ok": ok, "detail": d, "secs": round(time.monotonic() - s, 2)})
            print(f"reset {i + 1:2d}: {'OK  ' if ok else 'FAIL'} {time.monotonic() - s:4.1f}s {d}", flush=True)
        if a.soak > 0:
            log.write("\n===== soak =====\n"); port.reset()
            t = port.read_until(a.soak)
            ok, d = soak_verdict(t, a.soak); res["soak"] = {"ok": ok, "detail": d}
            print(f"soak: {'OK' if ok else 'FAIL'} {d}")

    good = sum(r["ok"] for r in res["resets"])
    passed = good == len(res["resets"]) and (res["soak"] is None or res["soak"]["ok"])
    res.update(passed=passed, secs=round(time.monotonic() - t0, 1))
    print(f"RESULT {'PASS' if passed else 'FAIL'}: resets {good}/{len(res['resets'])} clean"
          + (f"; soak {'PASS' if res['soak']['ok'] else 'FAIL'}" if res["soak"] else "") + f"; {res['secs']} s")
    if a.json:
        with open(a.json, "w") as f:
            json.dump(res, f, indent=1)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())

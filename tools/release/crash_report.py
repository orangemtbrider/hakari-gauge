#!/usr/bin/env python3
"""Reads a gauge's saved crash (core dump) and names the functions it was in.

The ESP32 core saves a core dump to the board's coredump partition (0x3F0000, 64 KB)
whenever the firmware crashes. The firmware reports a summary at power-on and on the
"diag" serial command:

    DIAG crash=task=loopTask pc=0x400d1234 bt=0x400d1234,0x400d5678 elf=1a2b3c4d

elf= is the first 8 hex characters of the SHA-256 of the crashing build's ELF file.
hakari_unit.py build keeps each build's ELF in HAKARI_ELF_DIR/<order>/
(default /Volumes/TOSHIBA EXT/Hakari Gauge/elf), named FourRunnerDash-<version>-<sha8>.elf.

  crash_report.py decode (--elf FILE | --order ORDER) [DIAG_FILE]
      Reads DIAG lines from DIAG_FILE (or stdin), checks the ELF is the crashing build's,
      and prints each address as function + file:line (addr2line from the ESP32 toolchain).
  crash_report.py read ORDER PORT
      At the bench: reads the raw coredump partition over USB with esptool into
      <units>/<order>/coredump-<time>.bin (for a full analysis with esp-coredump).
      Opens the serial port: only with the gauge on the bench, never during a flash.
"""
import argparse, datetime, glob, hashlib, os, re, subprocess, sys

TOOLS = os.path.expanduser("~/.arduino-fourrunner/data/packages/esp32/tools")
ELF_DIR = os.environ.get("HAKARI_ELF_DIR", "/Volumes/TOSHIBA EXT/Hakari Gauge/elf")
UNITS = os.environ.get("HAKARI_UNITS", os.path.expanduser("~/.hakari/units"))
ESPTOOL = os.environ.get("HAKARI_ESPTOOL", os.path.join(TOOLS, "esptool_py", "5.3.1", "esptool"))
COREDUMP_OFFSET, COREDUMP_SIZE = 0x3F0000, 0x10000
LINE_RE = re.compile(r"crash=task=(?P<task>.+?) pc=(?P<pc>0x[0-9a-fA-F]{1,8}) bt=(?P<bt>[0-9a-fA-Fx,]*)(?: elf=(?P<elf>[0-9a-fA-F]{8}))?")


def tool(name):
    hits = sorted(glob.glob(os.path.join(TOOLS, "esp-x32", "*", "bin", name)))
    if not hits:
        sys.exit(f"{name} not found under {TOOLS}/esp-x32 (is the ESP32 core installed?)")
    return hits[-1]


def sha_file(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def parse(text):
    out = []
    for m in LINE_RE.finditer(text):
        addrs = [m.group("pc")] + [a for a in m.group("bt").split(",") if a.startswith("0x")]
        out.append({"task": m.group("task"), "pc": m.group("pc"), "addrs": addrs, "elf": (m.group("elf") or "").lower()})
    return out


def find_elf(order, sha8):
    cands = sorted(glob.glob(os.path.join(ELF_DIR, order, f"*-{sha8}.elf")))
    if not cands:
        sys.exit(f"no kept ELF for {order} with elf={sha8} in {os.path.join(ELF_DIR, order)}. "
                 "Rebuild that exact version with hakari_unit.py build, then decode again.")
    return cands[-1]


def cmd_decode(a):
    text = open(a.diag).read() if a.diag else sys.stdin.read()
    crashes = parse(text)
    if not crashes:
        if "crash=none" in text:
            print("No crash saved on this gauge.")
            return 0
        sys.exit("no 'DIAG crash=task=...' line found")
    a2l = tool("xtensa-esp32-elf-addr2line")
    rc = 0
    for c in crashes:
        if not a.elf and not c["elf"]:
            sys.exit("this report has no elf= field (firmware before 1.1.0), so the build can't be looked up: "
                     "pass --elf FILE with the ELF of the exact build that crashed")
        elf = a.elf or find_elf(a.order, c["elf"])
        got = sha_file(elf)[:8]
        if c["elf"] and c["elf"] != got:
            print(f"REFUSED: the crash came from build elf={c['elf']}, but {os.path.basename(elf)} is elf={got}. "
                  "Addresses from another build would name the wrong functions.")
            rc = 1
            continue
        if not c["elf"]:
            print("NOTE: this report has no elf= field; the ELF can't be checked against the crash.")
        r = subprocess.run([a2l, "-pfiaC", "-e", elf, *c["addrs"]], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(r.stderr.strip())
        print(f"Crash in task {c['task']} (elf={got}):")
        for line in r.stdout.strip().splitlines():
            print("  " + line)
    return rc


def cmd_read(a):
    d = os.path.join(UNITS, a.order)
    if not os.path.isdir(d):
        sys.exit(f"no unit folder {d}")
    out = os.path.join(d, "coredump-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + ".bin")
    r = subprocess.run([ESPTOOL, "--chip", "esp32", "--port", a.port, "--baud", "460800", "read-flash",
                        hex(COREDUMP_OFFSET), hex(COREDUMP_SIZE), out], capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(out):
        sys.exit(r.stdout[-1500:] + r.stderr[-1500:])
    blank = open(out, "rb").read().count(b"\xff") == COREDUMP_SIZE
    print(f"Saved {out}" + (" (partition is blank: no crash saved)" if blank else ""))
    if not blank:
        print("Full analysis (needs the crashing build's ELF and the esp-coredump tool):\n"
              f"  esp-coredump info_corefile -t raw -c '{out}' <ELF>")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    d = sp.add_parser("decode")
    g = d.add_mutually_exclusive_group(required=True)
    g.add_argument("--elf"); g.add_argument("--order")
    d.add_argument("diag", nargs="?")
    r = sp.add_parser("read")
    r.add_argument("order"); r.add_argument("port")
    a = ap.parse_args()
    sys.exit({"decode": cmd_decode, "read": cmd_read}[a.cmd](a))


if __name__ == "__main__":
    main()

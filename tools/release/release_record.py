#!/usr/bin/env python3
"""Per-unit release records (bill of materials for one flash).

flash_unit.sh writes one after every flash that passed all its gates:
  <units>/<order>/release-<YYYYMMDD-HHMMSS>.json
with what went onto the board and what it was checked with: source fingerprint, git
commit (and whether the tree was clean), ESP32 core and library versions, esptool,
the board's MAC, every part's SHA-256 next to the SHA-256 read back from the board,
and the simulator results from verify_order.sh. Bench results that come later
(15-reset board test, soak, heat/cold) are added with add-test.

These files hold a board MAC and order names: they live only in the private units
folder (HAKARI_UNITS, default ~/.hakari/units), never in this repo.

  release_record.py write ORDER --root REPO --mac MAC --fp FP --version V --esptool PATH \\
                          --parts FILE (lines: offset<TAB>name<TAB>sha256<TAB>readback_sha256<TAB>path)
  release_record.py add-test ORDER NAME PASS|FAIL [--log FILE] [--note TEXT]
  release_record.py show ORDER
"""
import argparse, datetime, glob, hashlib, json, os, subprocess, sys

UNITS = os.environ.get("HAKARI_UNITS", os.path.expanduser("~/.hakari/units"))
LIBS = os.path.expanduser("~/.arduino-fourrunner/user/libraries")
CORE = os.path.expanduser("~/.arduino-fourrunner/data/packages/esp32/hardware/esp32")


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def git(root, *args):
    r = subprocess.run(["git", "-C", root, *args], capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else ""


def libraries():
    out = {}
    for p in sorted(glob.glob(os.path.join(LIBS, "*", "library.properties"))):
        kv = {}
        with open(p, encoding="utf-8", errors="replace") as f:
            for line in f:
                if "=" in line:
                    k, v = line.split("=", 1)
                    kv[k.strip()] = v.strip()
        out[kv.get("name", os.path.basename(os.path.dirname(p)))] = kv.get("version", "?")
    return out


def newest(order):
    rs = sorted(glob.glob(os.path.join(UNITS, order, "release-*.json")))
    return rs[-1] if rs else None


def cmd_write(a):
    d = os.path.join(UNITS, a.order)
    if not os.path.isdir(d):
        sys.exit(f"no unit folder {d}")
    parts = []
    with open(a.parts) as f:
        for line in f:
            if not line.strip():
                continue
            off, name, want, got, path = line.rstrip("\n").split("\t")
            parts.append({"name": name, "offset": off, "file": os.path.basename(path),
                          "sha256": want, "readback_sha256": got, "match": want == got})
    if len(parts) != 4 or not all(p["match"] for p in parts):
        sys.exit("refusing to write a release record for a flash whose readback didn't match")
    verified = open(os.path.join(d, "verified.txt")).read().strip() if os.path.exists(os.path.join(d, "verified.txt")) else ""
    results = []
    vr = os.path.join(d, "verify-results.txt")
    if os.path.exists(vr):
        results = [l.strip() for l in open(vr) if l.strip()]
    esptool_ver = ""
    try:
        r = subprocess.run([a.esptool, "version"], capture_output=True, text=True, timeout=60)
        esptool_ver = (r.stdout.strip().splitlines() or [""])[-1]
    except Exception as e:  # recorded, not fatal: the flash already passed its gates
        esptool_ver = f"unknown ({e.__class__.__name__})"
    status = git(a.root, "status", "--porcelain", "--untracked-files=no")
    rec = {
        "schema": 1,
        "order": a.order,
        "unit": json.load(open(os.path.join(d, "unit.json"))).get("unit_id", ""),
        "flashed_at": datetime.datetime.now().isoformat(timespec="seconds"),
        "fw_version": a.version,
        "fingerprint": a.fp,
        "git": {"commit": git(a.root, "rev-parse", "HEAD"), "branch": git(a.root, "rev-parse", "--abbrev-ref", "HEAD"),
                "clean": status == "", "changed_files": status.splitlines()[:20]},
        # What was installed when this board was flashed. arduino-cli builds with these
        # (one core version and the pinned libraries on Alex's Mac); the fingerprint
        # above is what pins the exact source, core and library files of the image.
        "toolchain": {"installed_esp32_cores": sorted(os.listdir(CORE)) if os.path.isdir(CORE) else [],
                      "installed_libraries": libraries(), "esptool": esptool_ver, "esptool_path": a.esptool,
                      "flash_unit_sha256": sha(os.path.join(a.root, "tools", "release", "flash_unit.sh"))},
        "board_mac": a.mac,
        "parts": parts,
        "readback": "all parts match the tested image",
        "simulator": {"verified": verified, "results": results},
        "bench_tests": [],
    }
    out = os.path.join(d, "release-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + ".json")
    tmp = out + ".tmp"
    with open(tmp, "w") as f:
        json.dump(rec, f, indent=2)
        f.write("\n")
    os.replace(tmp, out)
    print(out)


def cmd_add_test(a):
    p = newest(a.order)
    if not p:
        sys.exit(f"{a.order} has no release record yet (flash it with flash_unit.sh first)")
    rec = json.load(open(p))
    t = {"name": a.name, "result": a.result, "at": datetime.datetime.now().isoformat(timespec="seconds")}
    if a.log:
        t["log"] = os.path.abspath(a.log)
        t["log_sha256"] = sha(a.log)
    if a.note:
        t["note"] = a.note
    rec["bench_tests"].append(t)
    with open(p + ".tmp", "w") as f:
        json.dump(rec, f, indent=2)
        f.write("\n")
    os.replace(p + ".tmp", p)
    print(f"{os.path.basename(p)}: {a.name} {a.result}")


def cmd_show(a):
    p = newest(a.order)
    if not p:
        sys.exit(f"{a.order} has no release record")
    print(open(p).read())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    w = sp.add_parser("write")
    w.add_argument("order"); w.add_argument("--root", required=True); w.add_argument("--mac", required=True)
    w.add_argument("--fp", required=True); w.add_argument("--version", required=True)
    w.add_argument("--esptool", required=True); w.add_argument("--parts", required=True)
    t = sp.add_parser("add-test")
    t.add_argument("order"); t.add_argument("name"); t.add_argument("result", choices=["PASS", "FAIL"])
    t.add_argument("--log"); t.add_argument("--note")
    s = sp.add_parser("show"); s.add_argument("order")
    a = ap.parse_args()
    {"write": cmd_write, "add-test": cmd_add_test, "show": cmd_show}[a.cmd](a)


if __name__ == "__main__":
    main()

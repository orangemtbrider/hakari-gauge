#!/usr/bin/env python3
"""Per-unit update keys and firmware images for the Hakari update page.

Each sold dash gets:
  - a unit ID (6 letters/digits, not secret, shown on INFO and sent over USB),
  - an update key (16 letters/digits, printed on the card in the box),
  - a firmware image built from that order's own local_config.h (profile, boot
    screen...), published on the site in a folder named after a hash of the key.

The key itself never goes on the site. The update page hashes what the buyer
types and looks for that folder. Keys live only in the private units folder.

Usage (units: --units / HAKARI_UNITS, default ~/.hakari/units; site output:
--site-units / HAKARI_SITE_UNITS, the site's units-out folder):
  hakari_unit.py new <order>            make a unit ID + key for an order
  hakari_unit.py build <order>          compile that order's image, publish it, write build.json
  hakari_unit.py card <order>           printable card with the key and a QR code
  hakari_unit.py rotate <order>         new key (old one stops working), rebuilds
  hakari_unit.py verify <order>         rebuild from the recorded commit, compare SHA-256s
  hakari_unit.py list                   orders, unit IDs, versions (no keys)
  hakari_unit.py check                  is a key well formed? which folder? (asks for it)

Keys are never printed: they appear only on the card (card.html) and in unit.json.

Per-order inputs go in <units>/<order>/sketch-extra/: local_config.h (required)
plus any other file the sketch needs for that dash (e.g. boot_video_data.h).
Standard library only.
"""
import argparse, datetime, getpass, hashlib, json, os, re, secrets, shutil, subprocess, sys, tempfile

ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"     # Crockford base32: no I, L, O, U
KEY_BODY = 15                                    # 15 random chars = 75 bits, + 1 check char
HASH_PREFIX = "hakari-unit-v1|"                  # must match site/src/static/js/update.js
FOLDER_HEX = 32                                  # 128-bit folder name
FQBN = "esp32:esp32:esp32:PartitionScheme=no_fs"
ACLI = os.path.expanduser("~/.arduino-fourrunner/acli")
SITE = "https://hakari-gauge.netlify.app"
ORDER_RE = re.compile(r"^[a-z0-9][a-z0-9-]{0,39}$")
# Flash layout written by the update page (ESP32, Arduino core 3.x). Never a full
# erase: NVS at 0x9000-0xDFFF (odometer, oil, adapter, units) is left alone.
PARTS = [("bootloader", 0x1000, "FourRunnerDash.ino.bootloader.bin"),
         ("partitions", 0x8000, "FourRunnerDash.ino.partitions.bin"),
         ("boot_app0", 0xE000, "boot_app0.bin"),
         ("app", 0x10000, "FourRunnerDash.ino.bin")]
APP_SLOT = 2031616                                # no_fs app slot
APP_WARN = 0.87                                   # flash budget: warn above 87 % (little room left for new code)
VIDEO_MAX = 750 * 1024                            # boot video budget (BOOT_VIDEO_BYTES)
# Files that are per-dash, generated or local, so never part of "is the tree clean?"
NOT_SOURCE = ("local_config.h", "boot_video_data.h", "CLAUDE.md", ".DS_Store")


# ------------------------------------------------------------------ keys
def _check_char(body):
    s = sum((i + 1) * ALPHABET.index(c) for i, c in enumerate(body)) % 31
    return ALPHABET[s]

def new_key():
    body = "".join(secrets.choice(ALPHABET) for _ in range(KEY_BODY))
    return body + _check_char(body)

def normalize(text):
    """What the buyer typed -> 16 canonical chars, or None. Forgiving on case,
    spaces, dashes and the look-alikes O->0, I/L->1."""
    t = re.sub(r"[\s\-_.]", "", text.upper()).replace("O", "0").replace("I", "1").replace("L", "1")
    if len(t) != KEY_BODY + 1 or any(c not in ALPHABET for c in t):
        return None
    return t if _check_char(t[:KEY_BODY]) == t[KEY_BODY] else None

def pretty(key):
    return "-".join(key[i:i + 4] for i in range(0, 16, 4))

def folder_for(key):
    return hashlib.sha256((HASH_PREFIX + key).encode()).hexdigest()[:FOLDER_HEX]

def new_unit_id(taken):
    while True:
        u = "".join(secrets.choice(ALPHABET) for _ in range(6))
        if u not in taken:
            return u


# ------------------------------------------------------------------ registry
def paths(a):
    # Default: ~/.hakari/units (keys stay on the Mac's encrypted disk, outside
    # iCloud and git). The site build reads the same place for its key audit.
    units = a.units or os.environ.get("HAKARI_UNITS") or os.path.expanduser("~/.hakari/units")
    site = a.site_units or os.environ.get("HAKARI_SITE_UNITS")
    if not site:
        sys.exit("Set --site-units or HAKARI_SITE_UNITS (the site's units-out folder).")
    return units, site

def order_dir(units, order):
    if not ORDER_RE.fullmatch(order):
        sys.exit("Order names: lower-case letters, digits and dashes (no customer surnames needed).")
    return os.path.join(units, order)

def load(units, order):
    p = os.path.join(order_dir(units, order), "unit.json")
    if not os.path.exists(p):
        sys.exit(f"No unit for '{order}'. Run: new {order}")
    with open(p) as f:
        return json.load(f)

def private_dir(d):
    os.makedirs(d, mode=0o700, exist_ok=True)
    os.chmod(d, 0o700)

def private_write(path, data):
    """Write a file only this user can read (0600 from the moment it exists)."""
    tmp = path + ".tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode())
    os.chmod(tmp, 0o600)
    os.replace(tmp, path)

def save(units, order, rec):
    private_dir(units)
    d = order_dir(units, order)
    private_dir(d)
    private_write(os.path.join(d, "unit.json"), json.dumps(rec, indent=2))

def all_units(units):
    out = []
    if os.path.isdir(units):
        for o in sorted(os.listdir(units)):
            p = os.path.join(units, o, "unit.json")
            if os.path.exists(p):
                with open(p) as f:
                    out.append(json.load(f))
    return out


# ------------------------------------------------------------------ commands
def cmd_new(a):
    units, _ = paths(a)
    d = order_dir(units, a.order)
    if os.path.exists(os.path.join(d, "unit.json")):
        sys.exit(f"'{a.order}' already has a unit. Use rotate for a new key.")
    taken = {u["unit_id"] for u in all_units(units)}
    rec = {"order": a.order, "unit_id": new_unit_id(taken), "key": new_key(),
           "created": datetime.date.today().isoformat(), "history": []}
    save(units, a.order, rec)
    private_dir(os.path.join(d, "sketch-extra"))
    print(f"{a.order}: unit {rec['unit_id']} created (key saved; it's printed only on the card).")
    print(f"Put this order's local_config.h (and boot files) in {os.path.join(d, 'sketch-extra')}/, then: build {a.order}, card {a.order}")

def _sketch_version(sketch):
    with open(os.path.join(sketch, "FourRunnerDash.ino"), encoding="utf-8") as f:
        m = re.search(r'#define FW_VERSION "([0-9]+\.[0-9]+\.[0-9]+)"', f.read())
    if not m:
        sys.exit("FW_VERSION not found in the sketch.")
    return m.group(1)

def _git(sketch, *args):
    r = subprocess.run(["git", "-c", "core.fileMode=false", "-C", sketch, *args], capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None

def _source_state(sketch):
    """(commit, [changed files]) for the sketch folder. Changed = tracked edits or
    untracked files, minus the per-dash files the build brings in itself."""
    commit = _git(sketch, "rev-parse", "HEAD")
    if commit is None:
        return None, ["(not a git checkout)"]
    st = _git(sketch, "status", "--porcelain", "--untracked-files=all", "--", ".") or ""
    changed = [l[3:] for l in st.splitlines()
               if l[3:].rsplit("/", 1)[-1] not in NOT_SOURCE and "/._" not in "/" + l[3:]]
    return commit, changed

def _toolchain():
    v = subprocess.run([ACLI, "version"], capture_output=True, text=True).stdout.strip()
    core = os.path.expanduser("~/.arduino-fourrunner/data/packages/esp32/hardware/esp32")
    cores = sorted(os.listdir(core)) if os.path.isdir(core) else []
    return {"arduino_cli": v, "esp32_core": cores, "fqbn": FQBN}

def _lock(work):
    """One build at a time in the shared build folder (it is kept between builds)."""
    import fcntl
    os.makedirs(work, exist_ok=True)
    f = open(os.path.join(work, ".lock"), "w")
    fcntl.flock(f, fcntl.LOCK_EX)
    return f

def _compile(sketch, extra, unit_id, work, epoch):
    """Compile one unit's image. Returns (build folder, size line).

    Reproducible: the same commit + the same sketch-extra files give the same
    bytes (checked 2026-12-10: two clean builds, identical SHA-256). Two things
    made it differ before: the ESP32 core stamps __DATE__/__TIME__ into its
    "Software Info" report (pinned here with SOURCE_DATE_EPOCH = the commit's
    time), and the image carries a hash of the ELF, whose debug info holds the
    build folder's path (a fixed folder now, not a random temp one). The fixed
    folder also keeps compiled libraries between builds: ~60 s -> ~23 s."""
    sk = os.path.join(work, "FourRunnerDash")
    shutil.rmtree(sk, ignore_errors=True)
    # The whole sketch folder (src/ holds the patched ELMduino), minus any
    # dash-specific files lying around in the repo copy.
    shutil.copytree(sketch, sk, ignore=shutil.ignore_patterns(
        "._*", ".DS_Store", "local_config.h", "boot_video_data.h", "CLAUDE.md", "build"))
    for n in os.listdir(extra):
        if n.startswith("._") or n == ".DS_Store":
            continue
        shutil.copy2(os.path.join(extra, n), os.path.join(sk, n))
    with open(os.path.join(sk, "local_config.h"), "a", encoding="utf-8") as f:
        f.write(f'\n// Added by hakari_unit.py build\n#define UNIT_ID "{unit_id}"\n')
    bp = os.path.join(work, "build")
    # Rewrite build-machine paths (they end up in error strings) so the
    # published image doesn't carry the Mac's user name or folder layout.
    # (The flag is split on spaces, so only space-free paths can be mapped.)
    home = os.path.expanduser("~")
    pm = f"-ffile-prefix-map={home}=~" if " " not in home else ""
    props = [f"--build-property=compiler.c.extra_flags={pm}",
             f"--build-property=compiler.cpp.extra_flags={pm}"] if pm else []
    env = dict(os.environ, SOURCE_DATE_EPOCH=str(epoch))
    r = subprocess.run([ACLI, "compile", "--fqbn", FQBN, "--build-path", bp, *props, sk],
                       capture_output=True, text=True, env=env)
    if r.returncode != 0:
        print(r.stdout[-3000:], r.stderr[-3000:])
        sys.exit("Compile failed; nothing published.")
    return bp, next((l for l in r.stdout.splitlines() if l.startswith("Sketch uses")), "")

def _sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 16), b""):
            h.update(b)
    return h.hexdigest()

def _fingerprint(order, sketch):
    """tools/release/fingerprint.sh for the checkout the sketch is in."""
    tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fingerprint.sh")
    r = subprocess.run([tool, order], capture_output=True, text=True,
                       env={**os.environ, "FP_ROOT": os.path.dirname(sketch)})
    if r.returncode != 0 or len(r.stdout.strip()) != 64:
        sys.exit("Couldn't fingerprint the source; nothing published. " + r.stderr[-500:])
    return r.stdout.strip()

def cmd_build(a):
    units, site = paths(a)
    rec = load(units, a.order)
    extra = os.path.join(order_dir(units, a.order), "sketch-extra")
    cfg = os.path.join(extra, "local_config.h")
    if not os.path.exists(cfg):
        sys.exit(f"Missing {cfg}")
    with open(cfg, encoding="utf-8") as f:
        cfg_text = f.read()
    if re.search(r"#\s*define\s+UNIT_ID\b", cfg_text):
        sys.exit("local_config.h must not set UNIT_ID; the build adds it.")
    sketch = os.path.abspath(a.sketch)
    version = _sketch_version(sketch)
    fp_before = _fingerprint(a.order, sketch)
    # Reproducible builds: an image built from a commit can be rebuilt and checked
    # later (`verify`). Uncommitted changes don't stop the build (flash_unit.sh's
    # fingerprint gates still apply), but such an image can't be re-proved from git.
    commit, changed = _source_state(sketch)
    if changed:
        print("NOTE: the sketch has uncommitted changes, so `verify` can't rebuild this image later:\n  "
              + "\n  ".join(changed[:20]))
    video = re.search(r"#define\s+BOOT_VIDEO_BYTES\s+(\d+)",
                      open(os.path.join(extra, "boot_video_data.h"), encoding="utf-8", errors="replace").read(4096)) \
        if os.path.exists(os.path.join(extra, "boot_video_data.h")) else None
    video_bytes = int(video.group(1)) if video else 0
    if video_bytes > VIDEO_MAX:
        sys.exit(f"Boot video is {video_bytes} bytes, over the {VIDEO_MAX} byte budget.")

    work = a.work or os.path.join(tempfile.gettempdir(), "hakari-unit-build")
    epoch = _git(sketch, "log", "-1", "--format=%ct") or "0"
    lock = _lock(work)
    try:
        bp, size_line = _compile(sketch, extra, rec["unit_id"], work, epoch)
        sk = os.path.join(work, "FourRunnerDash")
        print(size_line)
        home = os.path.expanduser("~")

        app = os.path.join(bp, "FourRunnerDash.ino.bin")
        blob = open(app, "rb").read()
        # Belt and braces: the image must carry this unit's ID and the version.
        for needle in (rec["unit_id"].encode(), version.encode(), b"HAKARI fw="):
            if needle not in blob:
                sys.exit(f"Built image is missing {needle!r}; nothing published.")
        if home.encode() in blob or b"/Users/" in blob:
            sys.exit("Built image still contains a local path; nothing published.")
        if len(blob) > APP_SLOT * APP_WARN:
            # Not a refusal: anything that fits the slot flashes and updates fine. It means
            # the next firmware feature may not fit beside this order's boot video.
            print(f"WARNING: image uses {len(blob) / APP_SLOT:.1%} of the app slot ({(APP_SLOT - len(blob)) // 1024} KiB left).")
        profile = re.search(r'#define PROFILE_NAME "([^"]+)"', cfg_text)
        if not profile:
            inc = re.search(r'#include\s+"(profiles/[^"]+)"', cfg_text)
            if inc:
                with open(os.path.join(sk, inc.group(1)), encoding="utf-8") as f:
                    profile = re.search(r'#define PROFILE_NAME "([^"]+)"', f.read())
        profile = profile.group(1) if profile else "4Runner 3rd gen '99-'02 automatic"

        # Provenance (private, not published): which exact source this image came from,
        # so flash_unit.sh can refuse an image the simulator never checked.
        fp = _fingerprint(a.order, sketch)
        if fp != fp_before:
            sys.exit("Source changed while building; nothing published. Build again.")
        with open(os.path.join(order_dir(units, a.order), "built-from.txt"), "w") as f:
            f.write(f"{fp} {_sha(app)} {version}\n")
        # Keep the ELF: crash_report.py needs it to turn a saved crash's addresses into
        # function names. Kept beside the site, never inside it (it isn't published).
        elf = os.path.join(bp, "FourRunnerDash.ino.elf")
        elf_dir = os.path.join(os.environ.get("HAKARI_ELF_DIR", "/Volumes/TOSHIBA EXT/Hakari Gauge/elf"), a.order)
        try:
            os.makedirs(elf_dir, exist_ok=True)
            shutil.copy2(elf, os.path.join(elf_dir, f"FourRunnerDash-{version}-{_sha(elf)[:8]}.elf"))
        except OSError as e:
            print(f"warning: ELF not kept ({e}); decoding a crash from this build needs the same build again")

        dest = os.path.join(site, "u", folder_for(rec["key"]))
        # Keep the release being replaced as "previous" (one step back).
        prev_manifest = None
        cur_m = os.path.join(dest, "manifest.json")
        if os.path.exists(cur_m):
            with open(cur_m) as f:
                cur = json.load(f)
            if cur.get("version") != version or a.force_prev:
                shutil.rmtree(os.path.join(dest, "prev"), ignore_errors=True)
                os.makedirs(os.path.join(dest, "prev"))
                for p in cur["parts"]:
                    shutil.move(os.path.join(dest, p["file"]), os.path.join(dest, "prev", p["file"]))
                prev_manifest = {k: cur[k] for k in ("version", "built", "parts")}
            else:
                prev_manifest = cur.get("previous")
        os.makedirs(dest, exist_ok=True)

        parts = []
        for name, off, fn in PARTS:
            src = os.path.join(bp, fn)
            out = f"{name}-{version}.bin"
            shutil.copy2(src, os.path.join(dest, out))
            parts.append({"name": name, "file": out, "offset": off,
                          "size": os.path.getsize(src), "sha256": _sha(src)})
        man = {"schema": 1, "unit": rec["unit_id"], "version": version, "profile": profile,
               "chip": "ESP32", "built": datetime.date.today().isoformat(), "parts": parts}
        if prev_manifest:
            man["previous"] = prev_manifest
        with open(cur_m, "w") as f:
            json.dump(man, f, indent=1)
        # Private build record: what went in, what came out. The board test reads
        # the expected identity from it; `verify` rebuilds from it and compares.
        inputs = {n: _sha(os.path.join(extra, n)) for n in sorted(os.listdir(extra))
                  if not n.startswith("._") and n != ".DS_Store"}
        record = {"schema": 1, "unit": rec["unit_id"], "version": version, "profile": profile,
                  "built": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                  "git": {"commit": commit, "dirty": bool(changed), "changed": changed[:50]},
                  "source_date_epoch": int(epoch),
                  "inputs": inputs, "toolchain": _toolchain(),
                  "app_slot_pct": round(100 * len(blob) / APP_SLOT, 1), "boot_video_bytes": video_bytes,
                  "parts": parts}
        private_write(os.path.join(order_dir(units, a.order), "build.json"), json.dumps(record, indent=1))
        # Remove stale part files of older versions (not in manifest or prev/).
        keep = {p["file"] for p in parts} | {"manifest.json", "prev"}
        for n in os.listdir(dest):
            if n not in keep:
                p = os.path.join(dest, n)
                shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
        rec["version"] = version
        rec["built"] = man["built"]
        save(units, a.order, rec)
        print(f"{a.order}: unit {rec['unit_id']} v{version} published to {dest}")
        print("Rebuild the site (build.py) and deploy to make it live.")
    finally:
        lock.close()

def cmd_verify(a):
    """Rebuild an order's image from the commit in its build record and compare
    every part's SHA-256 with what was published. Publishes nothing."""
    units = a.units or os.environ.get("HAKARI_UNITS") or os.path.expanduser("~/.hakari/units")
    d = order_dir(units, a.order)
    with open(os.path.join(d, "build.json")) as f:
        b = json.load(f)
    extra = os.path.join(d, "sketch-extra")
    for n, h in b["inputs"].items():
        if _sha(os.path.join(extra, n)) != h:
            sys.exit(f"{n} has changed since the build; can't verify.")
    if b["git"]["dirty"]:
        sys.exit("That image was built from uncommitted changes, so it can't be rebuilt.")
    repo = _git(os.path.dirname(os.path.abspath(__file__)), "rev-parse", "--show-toplevel")
    src = tempfile.mkdtemp(prefix="hakari-verify-")
    try:
        r = subprocess.run(f'git -C "{repo}" archive {b["git"]["commit"]} FourRunnerDash | tar -x -C "{src}"',
                           shell=True, capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"Can't read commit {b['git']['commit']}: {r.stderr.strip()}")
        work = a.work or os.path.join(tempfile.gettempdir(), "hakari-unit-build")
        lock = _lock(work)
        try:
            # same folder layout as build, so paths in the ELF match
            bp, _ = _compile(os.path.join(src, "FourRunnerDash"), extra, b["unit"], work, b["source_date_epoch"])
            bad = 0
            for p in b["parts"]:
                fn = dict((n, f) for n, _, f in PARTS)[p["name"]]
                ok = _sha(os.path.join(bp, fn)) == p["sha256"]
                bad += not ok
                print(f"{p['name']:<11} {'same' if ok else 'DIFFERENT'}  {p['sha256'][:16]}")
        finally:
            lock.close()
    finally:
        shutil.rmtree(src, ignore_errors=True)
    if bad:
        print(f"NOT VERIFIED: {bad} part(s) differ from the rebuild of {b['git']['commit'][:10]}")
    else:
        print("VERIFIED: rebuilt from", b["git"]["commit"][:10], "byte for byte")
    sys.exit(1 if bad else 0)

def cmd_rotate(a):
    units, site = paths(a)
    rec = load(units, a.order)
    old = os.path.join(site, "u", folder_for(rec["key"]))
    rec["history"].append({"retired": datetime.date.today().isoformat(), "folder": folder_for(rec["key"])})
    rec["key"] = new_key()
    save(units, a.order, rec)
    if os.path.isdir(old):
        new = os.path.join(site, "u", folder_for(rec["key"]))
        os.replace(old, new)     # same files, new secret folder; the old key now finds nothing
    print(f"{a.order}: new key saved (unit {rec['unit_id']}). Print the new card: card {a.order}")
    print("The old key stops working once the site is rebuilt and deployed. Netlify also keeps")
    print("every earlier deploy reachable at its own address: delete the older deploys in")
    print("Netlify (Deploys) so the old key's folder is really gone.")

def _qr_png(text, out):
    swift = os.path.join(os.path.dirname(os.path.abspath(__file__)), "qr.swift")
    # The text goes in on stdin, so the key never shows in the process list.
    r = subprocess.run(["/usr/bin/swift", swift, out], input=text, capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(out):
        sys.exit("QR code failed: " + r.stderr[-500:])
    os.chmod(out, 0o600)

def cmd_card(a):
    units, _ = paths(a)
    rec = load(units, a.order)
    d = order_dir(units, a.order)
    url = f"{SITE}/update/#k={rec['key']}"   # fragment: never sent to the server
    _qr_png(url, os.path.join(d, "card-qr.png"))
    k = pretty(rec["key"])
    html = f"""<!doctype html><html lang="en"><meta charset="utf-8"><title>Hakari update card</title>
<style>
@page {{ size: 3.5in 2in; margin: 0 }}
body {{ margin: 0; font: 9pt/1.3 -apple-system, Helvetica, Arial, sans-serif; color: #111 }}
.card {{ width: 3.5in; height: 2in; box-sizing: border-box; padding: .14in .16in; display: flex; gap: .14in }}
.qr img {{ width: 1.15in; height: 1.15in; image-rendering: pixelated }}
h1 {{ font-size: 10.5pt; margin: 0 0 .04in }}
.key {{ font: 600 11.5pt/1.2 ui-monospace, Menlo, monospace; letter-spacing: .02em; margin: .05in 0 }}
.small {{ font-size: 7.5pt; color: #444 }}
</style>
<div class="card"><div class="qr"><img src="card-qr.png" alt="QR code"><div class="small">Unit {rec['unit_id']}</div></div>
<div><h1>Hakari firmware updates</h1>
<div>Your update key:</div><div class="key">{k}</div>
<div class="small">Scan the code, or open <b>hakari-gauge.netlify.app/update</b> on a computer (Chrome or Edge) and type the key.
Keep this card. Only use that address: I will never send a different update link.</div></div></div></html>"""
    p = os.path.join(d, "card.html")
    private_write(p, html)
    print(f"Card: {p} (open in a browser and print at 100%, business-card size)")

def cmd_list(a):
    units, _ = paths(a)
    for u in all_units(units):
        print(f"{u['order']:<20} unit {u['unit_id']}  v{u.get('version', '-'):<8} built {u.get('built', '-')}")

def cmd_check(a):
    k = normalize(getpass.getpass("Key (not shown): "))
    if not k:
        sys.exit("Not a valid key (wrong length, a typo, or a character that isn't used).")
    print(f"OK {pretty(k)} -> /u/{folder_for(k)}/")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--units", help="private folder with one sub-folder per order")
    ap.add_argument("--site-units", help="folder the site build copies to /u/")
    sub = ap.add_subparsers(dest="cmd", required=True)
    for n in ("new", "card", "rotate"):
        s = sub.add_parser(n); s.add_argument("order")
    b = sub.add_parser("build"); b.add_argument("order")
    b.add_argument("--sketch", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "FourRunnerDash"))
    b.add_argument("--work", default=None, help="scratch folder for the build (default: system temp)")
    b.add_argument("--force-prev", action="store_true", help="keep the current files as 'previous' even at the same version")
    v = sub.add_parser("verify"); v.add_argument("order")
    v.add_argument("--work", default=None)
    sub.add_parser("list")
    sub.add_parser("check")
    a = ap.parse_args(argv)
    {"new": cmd_new, "build": cmd_build, "card": cmd_card, "rotate": cmd_rotate,
     "list": cmd_list, "check": cmd_check, "verify": cmd_verify}[a.cmd](a)

if __name__ == "__main__":
    main()

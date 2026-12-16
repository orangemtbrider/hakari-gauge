# Release tools: per-unit update keys and images

`hakari_unit.py` gives each sold dash a unit ID, an update key and its own
firmware image, published on the site's update page (`/update/`).

How the key works:
- The key is 16 characters from `0123456789ABCDEFGHJKMNPQRSTVWXYZ` (no I, L, O, U):
  15 random (75 bits) plus one check character, so most typos are caught.
- The site never holds a key. Each unit's files sit in `/u/<first 32 hex of
  SHA-256("hakari-unit-v1|" + key)>/`. The page hashes what the buyer types and
  loads that folder's `manifest.json`. A wrong key finds nothing.
- Keys are reusable for the life of the dash. `rotate` issues a new one and the
  old one stops working at the next site deploy.
- The QR code on the card opens `/update/#k=<key>`. The part after `#` is never
  sent to the server, and the page wipes it from the address bar.

Where things live (none of it in this public repo):
- `~/.hakari/units/<order>/unit.json`: unit ID and key (private; the Mac's
  FileVault disk, outside iCloud and git).
- `~/.hakari/units/<order>/sketch-extra/`: that order's `local_config.h` and any
  boot-screen files.
- The site's `units-out/u/<hash>/`: the built images and `manifest.json`, which
  the site build copies to `/u/`. The site build stops if any key shows up in
  its output.

Typical order:

    export HAKARI_SITE_UNITS="/Volumes/TOSHIBA EXT/Hakari Gauge/site/units-out"
    python3 -I tools/release/hakari_unit.py new cameron
    # copy the order's local_config.h (+ boot files) into ~/.hakari/units/cameron/sketch-extra/
    python3 -I tools/release/hakari_unit.py build cameron
    python3 -I tools/release/hakari_unit.py card cameron    # print, put in the box

Releasing a new version: bump `FW_VERSION` in the sketch, then `build` every
order. Each unit keeps the version it replaces as "previous" for rollback.

Flashing a customer's gauge (the only way):

    tools/stress/verify_order.sh ORDER PROFILE    # full simulator suite on this exact source
    python3 -I tools/release/hakari_unit.py build ORDER
    tools/release/flash_unit.sh ORDER PORT [--first-board|--new-board]

`flash_unit.sh` refuses unless all five gates pass: (1) the simulator passed on the
source as it is now, (2) the published image was built from that source, (3) the
board's MAC is this order's, (4) esptool verified every part as written, (5) every part
read back from the board has the SHA-256 of the tested part. Then it writes a release
record, `<units>/ORDER/release-<time>.json` (private): fingerprint, git commit, ESP32
core, library and esptool versions, board MAC, every part's hash and read-back hash,
and the simulator results. Add bench results to it afterwards:

    python3 -I tools/release/release_record.py add-test ORDER boardtest-15 PASS --log board.log
    python3 -I tools/release/release_record.py add-test ORDER soak-8min PASS --log soak.log

`tools/release/test_flash_unit.sh` checks all five gates and the record with a fake
esptool (no board, no serial port). Give it a copy of `flash_unit.sh` with a gate
removed and it must fail.

## Build records, reproducible images and the bench test

`build` warns when an image uses over 87% of the app slot (room left for new
firmware code), refuses a boot video over 750 KiB, and writes a private `build.json` in the order folder: git
commit (and whether the sketch had uncommitted changes), hashes of every
sketch-extra file, toolchain, flash use and the SHA-256 of every part.

Images are reproducible: the same commit and the same sketch-extra files give
the same bytes. `verify <order>` rebuilds from the recorded commit (in a
scratch folder, publishing nothing) and compares every part's SHA-256 with the
record, so what is on a board can be proven to match the code in git (only
for images built from a clean commit). Builds
use a fixed folder in the temp directory, which also keeps compiled libraries:
a unit build takes ~20 s instead of ~60 s.

`hakari_boardtest.py` is the one bench test for every unit. It reads the
identity the board must report from `build.json`:

    python3 -I tools/release/hakari_boardtest.py --order ORDER --port /dev/cu.usbserial-XXXX --video
    python3 -I tools/release/hakari_boardtest.py --order ORDER --replay saved-log.txt   # no board

Each reset stops listening once the boot is confirmed (identity exact, one
boot, the "Vehicle profile" line, boot video fps) instead of a fixed 12 s.


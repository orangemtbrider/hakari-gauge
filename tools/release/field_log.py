#!/usr/bin/env python3
"""Field feedback log: per-unit problems keyed by firmware version and truck profile.

Rule: a symptom seen a second time gets a regression test before any fix ships
(docs/field-feedback.md). The log is private (order names):
HAKARI_FIELD_LOG, default ~/.hakari/field-log.jsonl.

  field_log.py add ORDER SYMPTOM "detail" [--source S]
  field_log.py link SYMPTOM "test that covers it"
  field_log.py report         exit 1 while a repeated symptom has no linked test
"""
import argparse, datetime, glob, json, os, re, sys
from collections import OrderedDict

LOG = os.environ.get("HAKARI_FIELD_LOG", os.path.expanduser("~/.hakari/field-log.jsonl"))
UNITS = os.environ.get("HAKARI_UNITS", os.path.expanduser("~/.hakari/units"))
TAG = re.compile(r"^[a-z0-9][a-z0-9-]{1,47}$")


def entries():
    if not os.path.exists(LOG):
        return []
    out = []
    with open(LOG) as f:
        for n, line in enumerate(f, 1):
            if line.strip():
                try:
                    out.append(json.loads(line))
                except json.JSONDecodeError:
                    sys.exit(f"{LOG} line {n} is not valid JSON; fix it by hand before adding more")
    return out


def append(obj):
    os.makedirs(os.path.dirname(LOG), exist_ok=True)
    with open(LOG, "a") as f:
        f.write(json.dumps(obj) + "\n")


def unit_facts(order):
    """Firmware version, fingerprint and profile of what's on the gauge (newest release record)."""
    facts = {"fw_version": "unknown", "fingerprint": "", "profile": "unknown"}
    recs = sorted(glob.glob(os.path.join(UNITS, order, "release-*.json")))
    if recs:
        r = json.load(open(recs[-1]))
        facts["fw_version"] = r.get("fw_version", "unknown")
        facts["fingerprint"] = r.get("fingerprint", "")
        v = r.get("simulator", {}).get("verified", "").split()
        if len(v) >= 3:
            facts["profile"] = v[2]
    else:
        v = os.path.join(UNITS, order, "verified.txt")
        if os.path.exists(v):
            parts = open(v).read().split()
            if len(parts) >= 3:
                facts["profile"] = parts[2]
    return facts


def cmd_add(a):
    if not TAG.match(a.symptom):
        sys.exit("SYMPTOM must be a short tag: lower case, digits and dashes (e.g. trans-na-after-start)")
    if not os.path.isdir(os.path.join(UNITS, a.order)):
        sys.exit(f"no unit folder for {a.order} in {UNITS}")
    es = entries()
    ids = [int(e["id"][1:]) for e in es if e.get("type", "issue") == "issue" and str(e.get("id", "")).startswith("F")]
    e = OrderedDict(type="issue", id=f"F{max(ids, default=0) + 1}", at=datetime.datetime.now().isoformat(timespec="seconds"),
                    order=a.order, symptom=a.symptom, detail=a.detail, source=a.source)
    e.update(unit_facts(a.order))
    append(e)
    seen = sum(1 for x in es if x.get("type", "issue") == "issue" and x.get("symptom") == a.symptom) + 1
    tested = any(x.get("type") == "link" and x.get("symptom") == a.symptom for x in es)
    print(f"{e['id']}: {a.symptom} on {a.order} (fw {e['fw_version']}, {e['profile']}); seen {seen} time(s)")
    if seen >= 2 and not tested:
        print(f"RULE: '{a.symptom}' has now been seen {seen} times. Write a regression test before any fix "
              f"ships, then: field_log.py link {a.symptom} \"<test>\"")


def cmd_link(a):
    es = entries()
    if not any(x.get("type", "issue") == "issue" and x.get("symptom") == a.symptom for x in es):
        sys.exit(f"no entry with symptom '{a.symptom}'")
    append({"type": "link", "at": datetime.datetime.now().isoformat(timespec="seconds"), "symptom": a.symptom, "test": a.test})
    print(f"{a.symptom} -> {a.test}")


def cmd_report(a):
    es = entries()
    groups = OrderedDict()
    tests = {}
    for e in es:
        if e.get("type") == "link":
            tests.setdefault(e["symptom"], []).append(e["test"])
            continue
        groups.setdefault(e["symptom"], []).append(e)
    if not groups:
        print("Field log is empty.")
        return 0
    open_ = 0
    for s, g in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        fws = sorted({e.get("fw_version", "?") for e in g})
        profs = sorted({e.get("profile", "?") for e in g})
        orders = sorted({e.get("order", "?") for e in g})
        flag = ""
        if len(g) >= 2 and s not in tests:
            flag = "  NEEDS REGRESSION TEST"
            open_ += 1
        print(f"{s}: {len(g)}x on {len(orders)} unit(s); fw {', '.join(fws)}; {', '.join(profs)}{flag}")
        for t in tests.get(s, []):
            print(f"    test: {t}")
    print(f"{open_} repeated symptom(s) without a regression test")
    return 1 if open_ else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("add"); p.add_argument("order"); p.add_argument("symptom"); p.add_argument("detail")
    p.add_argument("--source", default="")
    l = sp.add_parser("link"); l.add_argument("symptom"); l.add_argument("test")
    sp.add_parser("report")
    a = ap.parse_args()
    sys.exit({"add": cmd_add, "link": cmd_link, "report": cmd_report}[a.cmd](a) or 0)


if __name__ == "__main__":
    main()

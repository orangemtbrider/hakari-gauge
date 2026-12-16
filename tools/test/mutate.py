#!/usr/bin/env python3
"""Mutation testing for the trans-temp self-check and the alarm logic.

Tests that pass prove little unless they fail when the code is wrong. This puts one
deliberate bug ("mutant") at a time into a copy of the source, runs the tests, and
reports any mutant the tests did not catch (a "survivor"). A survivor means a real bug
of that shape could ship: add a test that kills it, or write down why it can't matter.

  tools/test/mutate.py [--profile gx470] [--jobs 4] [--only ID[,ID...]] [--list]

Work folder: tools/stress/build/mutate (git-ignored). Nothing in the checkout changes.
A test that already fails on the unmutated copy is ignored (listed as a baseline failure).
Exit code 1 if any mutant survived.
"""
import argparse, concurrent.futures as cf, os, re, shutil, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
WORK = os.path.join(ROOT, "tools", "stress", "build", "mutate")
TC = "FourRunnerDash/trans_check.h"
INO = "FourRunnerDash/FourRunnerDash.ino"
SB = "FourRunnerDash/saved_block.h"
PG = "FourRunnerDash/power_guard.h"

# (id, file, exact text, replacement, what the bug means)
MUTANTS = [
    ("T1", TC, "return coolant <= EXT_COLD_MAX_C &&", "return coolant >= EXT_COLD_MAX_C &&", "cold-soak test accepts a warm engine"),
    ("T2", TC, "fabsf(coolant - iat) <= EXT_COLD_IAT_GAP", "fabsf(coolant - iat) <= EXT_COLD_IAT_GAP * 4", "cold soak no longer needs intake air close to coolant"),
    ("T3", TC, "&& engineRunMs <= EXT_COLD_RUN_MS;", ";", "cold soak accepted however long the engine ran"),
    ("T4", TC, "  if (m0 && m1) return EXT_V_BOTH;\n", "", "both layouts matching picks layout 0 instead of no verdict"),
    ("T5", TC, "bool m0 = ok0 && !isnan(pan0) && fabsf(pan0 - coolant) <= EXT_MATCH_C;",
           "bool m0 = ok0 && !isnan(pan0) && fabsf(pan0 - coolant) <= EXT_MATCH_C * 4;", "layout 0 matches a far-off reading"),
    ("T6", TC, "if (c0 && !c1) return EXT_L0;", "if (c0) return EXT_L0;", "tie-break picks layout 0 when both converters match"),
    ("T7", TC, "if (misses >= EXT_FAIL_AFTER) return EXT_FAILED;", "if (misses > EXT_FAIL_AFTER) return EXT_FAILED;", "one extra cold-start miss before N/A"),
    ("T8", TC, "return (state == EXT_FAILED) ? EXT_FAILED : EXT_UNCHECKED;", "return state;", "a miss keeps a confirmed layout"),
    ("T9", TC, "return coolantOk ? v <= coolant + EXT_UNCONF_OVER_C : v < warnC;", "return coolantOk ? true : v < warnC;",
           "unconfirmed trans shown however far above coolant"),
    ("T10", TC, "return coolantOk ? v <= coolant + EXT_UNCONF_OVER_C : v < warnC;", "return coolantOk ? v <= coolant + EXT_UNCONF_OVER_C : true;",
           "unconfirmed trans shown at alarm level when there's no coolant reading"),
    ("T11", TC, "return (s == EXT_L0 || s == EXT_L1 || s == EXT_FAILED) ? s : EXT_UNCHECKED;", "return s;", "junk layout state from flash is trusted"),
    ("T12", TC, "#define EXT_CONF_OVER_C 80.0f", "#define EXT_CONF_OVER_C 200.0f", "impossible trans (far above coolant) shown on a confirmed layout"),
    ("A1", INO, "      if (extUnconfirmed()) return 0;\n", "", "TRANS? (unconfirmed bytes) can alarm"),
    ("A2", INO, "      if (v >= TRANS_WARN_C - t) return 1;", "      if (v >= TRANS_WARN_C + 10 - t) return 1;", "trans warning 10 C late"),
    ("A3", INO, "      if (v >= TRANS_WARN_C - t) return 1;", "      if (v >= TRANS_WARN_C - 15 - t) return 1;", "trans warning 15 C early (false alarm)"),
    ("A4", INO, "      if (v >= TRANS_CRIT_C - t) return 2;", "      if (v >= TRANS_CRIT_C - t) return 1;", "trans critical never goes critical"),
    ("A5", INO, "      if (v >= COOLANT_WARN_C - t) return 1;", "      if (v >= COOLANT_WARN_C + 10 - t) return 1;", "coolant warning 10 C late"),
    ("A6", INO, "  else if (hold < lvl) lvl = hold;", "  else lvl = up;", "no hysteresis: alarm flickers at the threshold"),
    ("A7", INO, "  if (!r.valid) { r.alarmLatch = 0; return 0; }", "  if (!r.valid) { return r.alarmLatch; }", "a reading that went stale keeps its alarm"),
    ("A8", INO, "bool impossible = (curPid == P_TRANS && extCheckActive() && rd[P_COOLANT].valid && v > rd[P_COOLANT].value + EXT_CONF_OVER_C);",
           "bool impossible = false;", "impossible trans reading on a confirmed layout is shown"),
    ("S1", SB, "  if (c != sbCrc32(rec, SB_HDR + len)) return -1;", "", "checked records: CRC not checked"),
    ("S2", SB, "  int target = b.slot == 0 ? 1 : 0;", "  int target = 0;", "checked records: always overwrite slot A (no last-good copy)"),
    ("P1", PG, "    if (last < SUPPLY_MIN_V) return false;", "", "power guard ignores a low battery"),
    ("P2", PG, "    if (!isnan(prev) && fabsf(last - prev) >= SUPPLY_STEP_V) return false;", "", "power guard ignores a sudden jump"),
]

# Which tests run against which file's mutants
STRESS = {TC: ["transcheck", "values"], INO: ["transcheck", "values", "trip"], SB: ["trip", "power", "nvs8"], PG: ["power"]}


def sh(cmd, cwd, log, timeout=1800):
    with open(log, "w") as f:
        try:
            return subprocess.run(["zsh", "-c", cmd], cwd=cwd, stdout=f, stderr=subprocess.STDOUT, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            f.write("\nTIMEOUT\n")
            return 124


SNAP = os.path.join(WORK, "_source")   # the checkout as it was at the start of the run


def copy_tree(dst, src=SNAP):
    """Copy the sources from src (default: the start-of-run snapshot, so edits made to
    the checkout while the run goes on can't leak into some mutants and not others)."""
    if os.path.exists(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)
    for d in ("FourRunnerDash", "tests", "tools/test", "tools/stress"):
        shutil.copytree(os.path.join(src, d), os.path.join(dst, d),
                        ignore=shutil.ignore_patterns("build", "._*", "local_config.h"))


def unit_fails(log):
    t = open(log, errors="replace").read()
    fails = set(l.strip() for l in t.splitlines() if l.startswith("FAIL"))
    if "error:" in t:
        fails.add("COMPILE ERROR")
    return fails


def stress_bad(log):
    t = open(log, errors="replace").read()
    return bool(re.search(r"^RESULT FAIL|runtime error|ERROR: AddressSanitizer|TIMEOUT", t, re.M)) or not re.search(r"^exit 0$", t, re.M)


def run_tests(tree, profile, scenarios, tag):
    """Returns (unit FAIL lines, {scenario: bad?}, build_ok)."""
    logs = os.path.join(tree, "logs"); os.makedirs(logs, exist_ok=True)
    sh("zsh tests/run_tests.sh", tree, os.path.join(logs, "unit.txt"))
    unit = unit_fails(os.path.join(logs, "unit.txt"))
    if sh(f"zsh tools/stress/build.sh {profile}", tree, os.path.join(logs, "build.txt")) != 0:
        return unit, {}, False
    bad = {}
    for s in scenarios:
        args = "nvs --case 8" if s == "nvs8" else s
        lg = os.path.join(logs, f"{s}.txt")
        sh(f"tools/stress/build/stress_{profile} {args}; echo exit $?", tree, lg)
        bad[s] = stress_bad(lg)
    return unit, bad, True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--profile", default="gx470")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--only", default="")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    ms = [m for m in MUTANTS if not a.only or m[0] in a.only.split(",")]
    if a.list:
        for m in ms:
            print(f"{m[0]:4} {m[1]}: {m[4]}")
        return 0
    for m in ms:  # every mutant must apply to exactly one place, or the run means nothing
        n = open(os.path.join(ROOT, m[1])).read().count(m[2])
        if n != 1:
            sys.exit(f"mutant {m[0]}: its text occurs {n} times in {m[1]} (the code moved: update the mutant)")
    os.makedirs(WORK, exist_ok=True)
    allsc = sorted({s for m in ms for s in STRESS[m[1]]})
    t0 = time.time()
    print(f"baseline (unmutated copy, {a.profile}: {', '.join(allsc)}) ...", flush=True)
    copy_tree(SNAP, ROOT)
    base = os.path.join(WORK, "baseline"); copy_tree(base)
    bunit, bbad, ok = run_tests(base, a.profile, allsc, "baseline")
    if not ok:
        sys.exit("baseline stress build failed: fix that first")
    if bunit:
        print("  baseline unit failures (ignored below): " + "; ".join(sorted(bunit)))
    if any(bbad.values()):
        sys.exit("baseline stress scenarios fail: " + ", ".join(s for s, b in bbad.items() if b))

    def one(m):
        mid, f, old, new, what = m
        tree = os.path.join(WORK, mid); copy_tree(tree)
        p = os.path.join(tree, f); s = open(p).read()
        open(p, "w").write(s.replace(old, new, 1))
        unit, bad, built = run_tests(tree, a.profile, STRESS[f], mid)
        killers = sorted(unit - bunit) + [f"stress {s}" for s, b in bad.items() if b]
        if not built:
            killers.append("stress build failed (compile error)")
        shutil.rmtree(os.path.join(tree, "tools", "stress", "build"), ignore_errors=True)   # keep logs, drop binaries
        return m, killers

    survivors = []
    with cf.ThreadPoolExecutor(max_workers=a.jobs) as ex:
        for m, killers in ex.map(one, ms):
            status = "killed  " if killers else "SURVIVED"
            print(f"{m[0]:4} {status} {m[4]}" + (f"  <- {killers[0]}" + (f" (+{len(killers) - 1})" if len(killers) > 1 else "") if killers else ""), flush=True)
            if not killers:
                survivors.append(m)
    print(f"{len(ms) - len(survivors)} of {len(ms)} mutants killed, {len(survivors)} survived ({time.time() - t0:.0f} s); logs in {WORK}")
    return 1 if survivors else 0


if __name__ == "__main__":
    sys.exit(main())

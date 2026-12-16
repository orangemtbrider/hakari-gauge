# Proposal: make the `checks` workflow a required status check on main

Status: **proposal, needs Alex's yes.** Nothing here has been changed on GitHub.

## What exists now

Ruleset 29545057 "Protect main" (active, default branch, no bypass actors) has three
rules: no deletion, no force-push, and changes only through a pull request (0 approvals
needed). It does not ask for any check to pass, so a PR can be merged with failing tests.

`.github/workflows/checks.yml` (this branch) runs on every pull request and push to main:

| Job | What it runs | Time (estimate) |
|---|---|---|
| `unit-tests` | `tests/run_tests.sh`: dash logic, wired link, trans layout check, thermostat learning, checked flash records, car power | about 1 min |
| `stress-quick` | `tools/stress/run_all.sh quick`: every vehicle profile, every scenario, ASan + UBSan | 30-60 min on a 3-core macOS runner (about 10-25 min on the Mac); the first run also downloads the ESP32 core (cached after) |

macOS runners are free for public repositories, and they match the Mac the orders are
built on (zsh, clang, `malloc_size`), so the same scripts run unchanged.

## The change

Add one rule to ruleset 29545057:

- Rule: **Require status checks to pass**
  - Required checks: `unit-tests` and `stress-quick` (source: GitHub Actions)
  - "Require branches to be up to date before merging": on (a PR is checked against
    the main it will land on)
- Everything else stays as it is.

Through the GitHub page: Settings → Rules → Rulesets → Protect main → Add rule →
Require status checks to pass → Add checks → `unit-tests`, `stress-quick` → Save.

Or with the API (the rules list must be sent whole):

    gh api -X PUT repos/orangemtbrider/hakari-gauge/rulesets/29545057 --input ruleset.json

where `ruleset.json` is the current ruleset plus:

    {"type": "required_status_checks",
     "parameters": {"strict_required_status_checks_policy": true,
                    "required_status_checks": [{"context": "unit-tests"}, {"context": "stress-quick"}]}}

## Before turning it on

1. Merge this workflow to main first (a required check that has never run blocks every PR).
2. `unit-tests` is red today for a reason that predates this work: the wired link's
   read-only allowlist accepts mode 21 only as `21 D9`, so the GX460's `21 82` trans
   request (PR #12) is refused on a wired build (it fails closed: trans shows N/A). Decide
   whether the wired allowlist should accept `21 82` for the GX460 profile, then the
   check goes green. Until then, making it required would block every PR.
3. Watch one green run of each job on a PR.

## Trade-offs

- A docs-only PR waits for the stress suite too (about 30 min on an 8-core Mac; likely
  1-2 hours on GitHub's 3-core macOS runners, not yet timed there). Acceptable: PRs here
  are rare and the suite is the guard. A `paths-ignore` for `docs/**` could be added later.
- Alex is the only committer, so "required" mainly stops a tired merge of a red PR; it
  doesn't replace `verify_order.sh` on each order (which also checks the order's own config).

## Rollback

Delete the rule from the ruleset (same page). Nothing else depends on it.

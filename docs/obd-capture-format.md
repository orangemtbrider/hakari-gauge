# OBD capture format (record and replay)

A capture is what a real truck and adapter said to the gauge, exchange by exchange. The
stress harness can replay one (`stress_PROFILE replay FILE`): its fake adapter answers
each command with what the real truck answered, and every always-on check runs against
it. A capture of a truck that misbehaved becomes a regression test for that truck.

## Recording one

Firmware 1.1.0 or later, gauge in the truck, laptop on the gauge's USB at 115200 baud:

1. Send `capture on`. The gauge prints the header lines (fill in `profile`, `truck` and
   `adapter` when saving; `profile-name` and `fw` are informational) and then one `CAP`
   line per exchange (below).
2. Drive or idle through what you want to keep (cold start, a hot climb, the fault).
3. Send `capture off`. Save everything between as `<profile>-<what>-<date>.cap.txt`.
4. Turn it into a capture file: keep the `CAP` lines, drop the `CAP<TAB>` prefix, and put
   the header (below) on top. `tools/stress/captures/README.md` has a one-liner.

Recording only listens: it changes nothing the gauge sends to the truck. It does slow
the gauge a little: each CAP line is printed over USB as the reply comes in (up to
~40 ms at 115200 baud), so the gauge asks a bit less often while recording. Latencies
are still measured from command to `>`, so they are the adapter's and truck's own.

## The file

Plain text, UTF-8. Lines starting with `#` are the header and comments. Every other line
is one exchange, five fields separated by one TAB:

    <t_ms> <TAB> <command> <TAB> <latency_ms> <TAB> <reply> <TAB> <flags>

| Field | Meaning |
|---|---|
| `t_ms` | gauge clock (millis) when the command was sent; only order and gaps matter |
| `command` | as sent, spaces removed, upper case: `010C`, `ATRV`, `21D9` |
| `latency_ms` | command sent → reply's `>` prompt received |
| `reply` | the adapter's text up to (not including) the `>` prompt. Carriage returns as `\r`, line feeds as `\n`, a backslash as `\\`, other bytes outside printable ASCII as `\xHH` |
| `flags` | empty, `timeout` (no `>` came back before the gauge gave up), or `truncated` (the command or reply was longer than the recorder keeps: 23 and 400 characters; replay refuses the line, so delete it) |

Header (required first line, then the rest in any order):

    # hakari-capture 1
    # profile: gx460                     the profile file the gauge ran (required; replay refuses any other build)
    # truck: 2012 Lexus GX460            year/model only
    # adapter: VP11 (ELM327 v1.5)
    # source: real truck | simulator
    # recorded: 2026-12-20 by Alex, bench/driveway/highway
    # expect: <check>                    zero or more, see below

Never in a capture: VINs (mode 09 replies), owner names, Bluetooth addresses or MACs,
GPS. The recorder doesn't ask for VINs; if a reply carries one, cut it before saving.

## Expectations

What the real truck's own gauges showed while recording, checked on every replay step:

    # expect: range TRANS 40 110        every shown trans temp (C) is in 40..110
    # expect: range COOLANT 70 100
    # expect: no-alarm                  trans and coolant never reach a warning level
    # expect: trans-shown               trans temp is shown (not N/A) by the end

Without an `expect`, a replay still checks the always-on rules: values on screen are
finite, no nan/inf text, states valid, the watchdog is fed, no sanitizer errors.

## Replay rules

- Each command gets the next recorded reply for that same command, in recorded order,
  with its recorded latency; when a command's replies run out they start over.
- A command the capture never saw: `NO DATA` for truck requests (the truck didn't say
  anything we know of); the plain adapter answer (`OK`) for AT commands.
- `timeout` flags replay as silence for that latency.
- A malformed line stops the replay with its line number; nothing is guessed.

## Seeds

Real captures go in `tools/stress/captures/` (no customer data, see above). As of
2026-12-15 **there are none**: no real OBD traffic was recorded before this format
existed (the board logs in the order folders are bench boots with no truck). The first
real capture should come from Alex's own truck or a willing customer, recorded as above.

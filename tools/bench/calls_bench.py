#!/usr/bin/env python3
"""Small calls (libc, locks, atomics, system calls): each build against the chip.

    calls_bench.py --mode NAME=COMMAND [--mode ...] [--rounds 5] [--json FILE]

Each COMMAND holds {program}, which becomes "crossing" and then "fastcalls"
(tests/speed/crossing.c and fastcalls.c). Modes whose name starts with "native"
run on the chip itself: give the 32-bit one first. The builds are divided by the
first of them that starts here; one that does not (a CPU with no 32-bit mode) is
left out and named, and the run fails if it was a build. For example:

    calls_bench.py \\
        --mode "native32=bench/tb32-static-arm32-{program}" \\
        --mode "native64=bench/tb32-static-arm64-{program}" \\
        --mode "old=old/throwback32-run bench/tb32-{program}.apk /tmp/old" \\
        --mode "new=tests/throwback32-run bench/tb32-{program}.apk /tmp/new"

The modes take turns inside each round, in another order each time, and the
fastest round of each counts. The run fails when a program reports a wrong
answer, when the builds disagree about a line, or when a program's clock and
the one here disagree about how long it ran.
"""

import argparse
import json
import re
import shlex
import subprocess
import sys
import tempfile
import threading
import time

PROGRAMS = ("crossing", "fastcalls")
LIMIT = 300  # seconds for one run of one program
# crossing: "<call> x<threads> <ns> right"
CALL = re.compile(r"^(.+) x(\d+) ([\d.]+) (right|wrong)$")
# fastcalls: "<call> <seconds>s (<check>)"
LOOP = re.compile(r"^(.+?) ([\d.]+)s \((.*)\)$")


class CannotStart(Exception):
    pass


def run(command, program):
    """{(program, call, threads): time}, {the same: check}, [complaint]."""
    words = [word.replace("{program}", program) for word in shlex.split(command)]
    # Its log goes to a file: a pipe nobody reads yet stops it once it is full.
    log = tempfile.TemporaryFile("w+", errors="replace")
    try:
        child = subprocess.Popen(words, stdout=subprocess.PIPE, stderr=log, text=True)
    except OSError as error:
        raise CannotStart(error.strerror) from None
    times, checks, complaints = {}, {}, []
    begin = end = None
    timer = threading.Timer(LIMIT, child.kill)
    timer.start()
    with log, child:
        for line in child.stdout:
            line = line.rstrip()
            if line == "BEGIN":
                begin = time.monotonic()
            elif line.startswith("END "):
                end = time.monotonic()
                inside = float(line.split()[1])
                outside = end - begin
                if abs(inside - outside) > 0.05 + 0.02 * outside:
                    complaints.append(f"its clock says {inside:.3f} s, the one here {outside:.3f} s")
            elif match := CALL.match(line):
                key = (program, match[1], int(match[2]))
                times[key] = float(match[3])
                if match[4] != "right":
                    complaints.append(line)
            elif match := LOOP.match(line):
                key = (program, match[1], 1)
                times[key] = float(match[2]) * 1000
                checks[key] = match[3]
                if re.search(r"diff=(?!0\b)", match[3]):
                    complaints.append(line)
        child.wait()
        late = timer.finished.is_set()
        timer.cancel()
        log.seek(0)
        errors = log.read()
    if late:
        complaints.append(f"stopped after {LIMIT} s: {errors.strip()[-300:]}")
        return times, checks, complaints
    if not times:
        raise CannotStart(f"exit {child.returncode}: {errors.strip()[-300:]}")
    if child.returncode != 0:
        complaints.append(f"exit {child.returncode}")
    if program == "crossing" and end is None:
        complaints.append("stopped before its end")
    return times, checks, complaints


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--mode", action="append", required=True, metavar="NAME=COMMAND")
    parser.add_argument("--program", action="append", choices=PROGRAMS)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--json")
    options = parser.parse_args()
    modes = dict(mode.split("=", 1) for mode in options.mode)
    programs = options.program or PROGRAMS

    best, checks, wrong, absent = {}, {}, [], {}
    for round_number in range(options.rounds):
        for program in programs:
            names = [name for name in modes if (name, program) not in absent]
            turn = round_number % max(len(names), 1)
            for name in names[turn:] + names[:turn]:
                start = time.monotonic()
                try:
                    times, checked, complaints = run(modes[name], program)
                except CannotStart as reason:
                    if not name.startswith("native"):
                        wrong.append(f"{name}: {program} does not run")
                    absent[(name, program)] = str(reason)
                    continue
                print(f"round {round_number + 1}: {name}, {program}: {time.monotonic() - start:.0f} s",
                      *complaints, file=sys.stderr, flush=True)
                wrong += [f"{name}, {program}: {complaint}" for complaint in complaints]
                for key, value in times.items():
                    mine = best.setdefault(key, {})
                    mine[name] = min(value, mine.get(name, value))
                for key, check in checked.items():
                    # Another libm may round another way; the builds share one.
                    if name.startswith("native"):
                        continue
                    if checks.setdefault(key, check) != check:
                        wrong.append(f"{name}: {key[1]} answers {check}, not {checks[key]}")

    for (name, program), reason in absent.items():
        print(f"{name}: {program} does not run on this CPU ({reason})\n")
    names = [name for name in modes if any(name in row for row in best.values())]
    builds = [name for name in names if not name.startswith("native")]
    base = next((name for name in names if name.startswith("native")), None)
    print(f"Fastest of {options.rounds} rounds. crossing: ns a call and thread, the loop around it "
          "included. fastcalls: ms a loop.")
    if base:
        print(f"\"/ {base}\": how many times slower than {base} a build is, which is also the most it "
              "could gain on this CPU.")
    print()
    header = ["call", "threads", *names]
    if base:
        header += [f"{name} / {base}" for name in builds]
    if len(builds) > 1:
        header += [f"{builds[0]} / {name}" for name in builds[1:]]
    for program in programs:
        print(f"| {' | '.join(header)} |")
        print("|" + " --- |" * len(header))
        for key, row in best.items():
            if key[0] != program:
                continue

            def over(a, b):
                return f"{row[a] / row[b]:.2f}" if row.get(b) and a in row else "-"

            cells = [key[1], str(key[2])]
            cells += [f"{row[name]:.2f}" if name in row else "-" for name in names]
            if base:
                cells += [over(name, base) for name in builds]
            if len(builds) > 1:
                cells += [over(builds[0], name) for name in builds[1:]]
            print(f"| {' | '.join(cells)} |")
        print()
    if options.json:
        with open(options.json, "w") as file:
            json.dump([{"program": p, "call": c, "threads": t, **row} for (p, c, t), row in best.items()],
                      file, indent=1)
    if wrong:
        print("WRONG:\n  " + "\n  ".join(wrong))
        return 1
    print("Every answer right, every clock in step.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

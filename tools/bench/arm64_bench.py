#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""CPU speed tests on an aarch64 Linux machine, no phone (.github/workflows/arm64.yml).

Runs cpubench, fpops (tests/bench) and neonf (tests/speed), each built from one
source by one compiler with the same flags, three ways:

  native      bench/tb32-static-arm64-<test>: 64-bit ARM code
  translated  tests/throwback32-run bench/tb32-<test>.apk: ARMv7 code through
              our JIT
  arm32       bench/tb32-static-arm32-<test>: the same ARMv7 code run by the CPU
              itself, the best any translator of that code can aim for. Only on
              a CPU whose user mode still runs 32-bit code; the report says so
              when it does not

plus fastcalls translated only (it needs a libc.so by name). The modes take
turns in every round, so a slow spell on a shared machine hits all of them;
each line keeps its fastest time.

  tools/bench/arm64_bench.py --build build/host-arm64-plain --out results [--runs 5]

Writes <out>/report.md, <out>/results.json and every raw output. Exit status: 1
when a run failed. Result values that differ between modes are listed, not an
error: the 32-bit and 64-bit maths libraries may round the last digit apart.
"""

import argparse
import json
import os
import platform
import re
import subprocess
import sys

TESTS = ("cpubench", "fpops", "neonf")
TIMED = re.compile(r"^(?P<name>.*?)\s+(?P<seconds>\d+\.\d+)s\s*(?P<check>.*)$")
# MIDR_EL1 (implementer, part) of the cores this has met or may meet.
CORES = {("0x41", "0xd0c"): "Neoverse N1", ("0x41", "0xd40"): "Neoverse V1",
         ("0x41", "0xd49"): "Neoverse N2 (Azure Cobalt 100)", ("0x41", "0xd4f"): "Neoverse V2",
         ("0x41", "0xd84"): "Neoverse V3", ("0x41", "0xd8e"): "Neoverse N3"}


def cpu_info():
    fields = {}
    with open("/proc/cpuinfo") as f:
        for line in f:
            key, _, value = line.partition(":")
            fields.setdefault(key.strip(), value.strip())
    core = (fields.get("CPU implementer", "?"), fields.get("CPU part", "?"))
    return {"implementer": core[0], "part": core[1], "name": CORES.get(core, "not in the table"),
            "cpus": os.cpu_count(), "kernel": platform.release(),
            "page_size": os.sysconf("SC_PAGE_SIZE"), "features": fields.get("Features", "")}


def run(cmd, out, label):
    """(stdout, error): error is None for exit status 0."""
    try:
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=600)
    except OSError as e:  # ENOEXEC: the kernel refuses the program
        return "", e.strerror
    except subprocess.TimeoutExpired:
        return "", "no end after 600 s"
    stdout = proc.stdout.decode(errors="replace")
    with open(os.path.join(out, label + ".out"), "a") as f:
        f.write(stdout)
    with open(os.path.join(out, label + ".err"), "ab") as f:
        f.write(proc.stderr)
    return stdout, None if proc.returncode == 0 else "exit status %d" % proc.returncode


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", required=True, help="build folder with tests/ and bench/")
    ap.add_argument("--out", required=True)
    ap.add_argument("--runs", type=int, default=5)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    cache = os.path.join(args.out, "cache")
    os.makedirs(cache, exist_ok=True)
    bench = os.path.join(args.build, "bench")

    def command(mode, test):
        if mode == "translated":
            return [os.path.join(args.build, "tests", "throwback32-run"),
                    os.path.join(bench, "tb32-%s.apk" % test), cache]
        return [os.path.join(bench, "tb32-static-%s-%s" % ("arm64" if mode == "native" else "arm32", test))]

    _, arm32_error = run(command("arm32", "fpops"), args.out, "arm32-probe")
    plan = [(mode, test) for test in TESTS for mode in ("native", "translated", "arm32")
            if mode != "arm32" or arm32_error is None] + [("translated", "fastcalls")]
    best = {}    # test/line -> mode -> (seconds, value)
    failed = []
    for _ in range(args.runs):
        for mode, test in plan:
            text, error = run(command(mode, test), args.out, "%s-%s" % (mode, test))
            if error and (mode, test, error) not in failed:
                failed.append((mode, test, error))
            for match in filter(None, map(TIMED.match, text.splitlines())):
                modes = best.setdefault("%s: %s" % (test, match["name"]), {})
                seconds = float(match["seconds"])
                if mode not in modes or seconds < modes[mode][0]:
                    modes[mode] = (seconds, match["check"])

    cpu = cpu_info()
    lines = ["# CPU speed tests on aarch64 Linux", "",
             "CPU: %(name)s (implementer %(implementer)s, part %(part)s), %(cpus)d CPUs, "
             "kernel %(kernel)s, %(page_size)d-byte pages." % cpu,
             "32-bit user code on this CPU: %s." % (
                 "runs" if arm32_error is None else "does not run (%s)" % arm32_error),
             "Fastest of %d runs, milliseconds. x = times the 64-bit native time." % args.runs, "",
             "| Test | native 64-bit | translated | x | the CPU's own 32-bit | x | translated / own 32-bit | values |",
             "| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |"]
    differs = []
    for name, modes in best.items():
        checks = {check for _, check in modes.values()}
        if len(checks) > 1:
            differs.append(name)
        native, ours, arm32 = (modes.get(m, (None,))[0] for m in ("native", "translated", "arm32"))

        def ms(seconds):
            return "-" if seconds is None else "%.1f" % (seconds * 1000)

        def ratio(a, b):
            return "-" if a is None or not b else "%.2f" % (a / b)

        lines.append("| %s | %s | %s | %s | %s | %s | %s | %s |" % (
            name, ms(native), ms(ours), ratio(ours, native), ms(arm32), ratio(arm32, native),
            ratio(ours, arm32), "differ" if len(checks) > 1 else "same" if len(modes) > 1 else ""))
    if failed or differs:
        lines += ["", "Failed runs: %s." % ("; ".join("%s %s: %s" % f for f in failed) or "none"),
                  "Lines with different values: %s." % (", ".join(differs) or "none")]
    report = "\n".join(lines) + "\n"
    with open(os.path.join(args.out, "report.md"), "w") as f:
        f.write(report)
    with open(os.path.join(args.out, "results.json"), "w") as f:
        json.dump({"cpu": cpu, "arm32": arm32_error or "runs", "runs": args.runs, "best_seconds": best,
                   "failed": failed, "differs": differs}, f, indent=1)
    print(report)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()

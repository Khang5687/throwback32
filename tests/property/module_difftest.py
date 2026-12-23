#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""difftest.py when the CPUs it runs die: Unicorn on some words, our harness on an assert. Whatever cases die,
the run ends, each result belongs to its own case, and no core file is written. Both CPUs are stand-ins that
die on the cases picked here, so neither Unicorn nor a build is needed."""

import argparse
import multiprocessing
import os
import re
import resource
import signal
import struct
import sys

import module_common as prop

sys.path.insert(0, os.path.join(prop.ROOT, "tests/difftest"))
import difftest  # noqa: E402

SIGNALS = [signal.SIGILL, signal.SIGKILL, signal.SIGSEGV]
LIMIT_S = 240  # only a run that waits for ever gets here
reference_dies = {}  # case number -> signal
ours_dies = set()
case_now = ""


def reference_cpu(model):
    return model


def run_reference(model, case, want_memory=False):
    number = case["seed"]
    if number in reference_dies:
        signal.signal(signal.SIGILL, signal.SIG_DFL)
        os.kill(os.getpid(), reference_dies[number])
    return {"status": difftest.ST_END if model == "ref" else difftest.ST_UNDEF, "number": number,
            "core": Limits.core}


class Limits:
    """The resource module for difftest.py: each process has its own core limit. The real one is 1 here already,
    and then a worker that forgets to set it cannot be told from one that does."""
    RLIMIT_CORE = resource.RLIMIT_CORE
    core = 4096

    @classmethod
    def getrlimit(cls, what):
        return (cls.core, 4096) if what == cls.RLIMIT_CORE else resource.getrlimit(what)

    @classmethod
    def setrlimit(cls, what, limits):
        if what == cls.RLIMIT_CORE:
            cls.core = limits[0]


class Harness:
    """subprocess.run of the harness: one record a case, "case N" on stderr before each one."""

    def __init__(self, cmd, input, **_):
        out, err = [], []
        self.returncode = 0
        for i in range(len(input) // difftest.IN_SIZE):
            number = struct.unpack_from(difftest.IN_FMT, input, i * difftest.IN_SIZE)[102]
            err.append("case %d\n" % i)
            if number in ours_dies:
                err.append("assert failed in %d\n" % number)
                self.returncode = -6
                break
            out.append(struct.pack(difftest.OUT_FMT, difftest.ST_END, number, *[0] * 82, 0, 0, 0))
        self.stdout, self.stderr = b"".join(out), "".join(err).encode()


difftest.reference_cpu = reference_cpu
difftest.run_reference = run_reference
difftest.resource = Limits
difftest.subprocess = argparse.Namespace(run=Harness, PIPE=None)


def give_up(*_):
    print("FAIL a dead worker: the run never ended; %s" % case_now, flush=True)
    for child in multiprocessing.active_children():
        child.kill()
    os._exit(1)


def dead_workers(random):
    global case_now
    count = random.choice([1, 2, random.randint(3, 99), 100, 101, random.randint(200, 450)])
    numbers = random.sample(range(10 ** 6), count)
    blob = b"".join(struct.pack(difftest.IN_FMT, difftest.MAGIC, 0, 8, *[0] * 16, *[0] * 16, 0, 0, *[0] * 64, 0, n)
                    for n in numbers)
    reference_dies.clear()
    ours_dies.clear()
    ends = [numbers[0], numbers[-1], numbers[count // 2]]
    for _ in range(random.randrange(4)):
        reference_dies[random.choice(ends + numbers)] = random.choice(SIGNALS)
    ours_dies.update(random.choice(ends + numbers) for _ in range(random.randrange(4)))
    case_now = "%d cases, the reference dies on %s, ours on %s" % (
        count, sorted(map(numbers.index, reference_dies)), sorted(map(numbers.index, ours_dies)))
    args = argparse.Namespace(jobs=2, model="ref", v7_model="v7", harness="harness", qemu=None)
    signal.alarm(LIMIT_S)
    refs, v7, ours = difftest.execute(blob, count, args, [])
    signal.alarm(0)
    for i, number in enumerate(numbers):
        if number in reference_dies:
            if refs[i] != {"status": difftest.ST_CRASH} or v7[i] != difftest.ST_CRASH:
                return "case %d has no crash mark on the reference: %s; %s" % (i, refs[i], case_now)
            if difftest.compare({}, refs[i], ours[i]):
                return "case %d has no reference and still counts as a difference; %s" % (i, case_now)
        elif refs[i] != {"status": difftest.ST_END, "number": number, "core": 1} or v7[i] != difftest.ST_UNDEF:
            return "case %d got the reference's answer %s; %s" % (i, refs[i], case_now)
        if number in ours_dies:
            if ours[i]["status"] != difftest.ST_CRASH or not re.search(r"assert failed in %d$" % number, ours[i]["crash"]):
                return "case %d has no crash mark on ours; %s" % (i, case_now)
        elif (ours[i]["status"], ours[i]["pc"]) != (difftest.ST_END, number):
            return "case %d got our answer for case %d; %s" % (i, numbers.index(ours[i]["pc"]), case_now)


signal.signal(signal.SIGALRM, give_up)
if resource.getrlimit(resource.RLIMIT_CORE)[1] != 0:
    resource.setrlimit(resource.RLIMIT_CORE, (1, 1))  # see no_core_dump
multiprocessing.set_start_method("fork")  # the workers keep the stand-ins above; not the default since Python 3.14
prop.check("a dead worker costs one case", 10, dead_workers)
prop.finish()

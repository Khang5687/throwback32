#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""property.h for the Python tests beside it (module_*.py); no test by itself.

check(name, cases, body) calls body(random.Random(seed)) for the seeds 1..cases.
The body returns None, or one line that says what broke, with the input. The
default seeds are fixed, so two runs of one build do the same work. Repeat one
case with TB32_PROP_SEEDS=<seed>, look further with
TB32_PROP_SEEDS=100001:2000 (first seed, count).
"""

import concurrent.futures
import os
import random
import sys
import traceback

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.dont_write_bytecode = True
_failed = 0


def _case(body, seed):
    try:
        return body(random.Random(seed))
    except Exception as e:  # a tool that dies on an input is a finding too
        last = traceback.extract_tb(e.__traceback__)[-1]
        return "%s: %s at %s:%d" % (type(e).__name__, e, os.path.basename(last.filename), last.lineno)


def check(name, cases, body, workers=1):
    """workers: how many cases run at once, for a body that waits for another program."""
    global _failed
    first, _, count = os.environ.get("TB32_PROP_SEEDS", "1:%d" % cases).partition(":")
    seeds = range(int(first), int(first) + int(count or 1))
    broken = 0
    pool = concurrent.futures.ThreadPoolExecutor(workers) if workers > 1 else None
    whys = (pool.map if pool else map)(lambda seed: _case(body, seed), seeds)
    for seed, why in zip(seeds, whys):
        if why:
            print("FAIL %s, seed %d: %s" % (name, seed, why), flush=True)
            broken += 1
            if broken == 3:  # the first ones say it all
                break
    if pool:
        pool.shutdown(cancel_futures=True)
    if broken:
        _failed += 1
    else:
        print("PASS %s, %d cases" % (name, len(seeds)), flush=True)


def finish():
    sys.exit(1 if _failed else 0)

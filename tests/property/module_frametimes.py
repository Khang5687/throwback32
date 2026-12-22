#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""frametimes.py against a slow recount: a made-up game draws frames, polls see the last 127 of them, and
the numbers must be those of the frames the polls saw."""

import os
import statistics
import sys
import tempfile

import module_common as prop

sys.path.insert(0, os.path.join(prop.ROOT, "tools/bench"))
import frametimes  # noqa: E402

MS = 1_000_000
SHOWN = 127


def timeline(random, frames, longest_pause_ms):
    """Times in ns a game's frames reached the screen, with its pauses."""
    hz = random.choice([60, 90, 120, 144])
    t = random.randrange(10 ** 12, 10 ** 15)
    out = []
    for _ in range(frames):
        t += round(1e9 / hz) * random.choice([1, 1, 1, 1, 1, 2, 2, 3])
        if random.random() < 0.01:
            t += random.randrange(longest_pause_ms * MS)
        out.append(t)
    return out


def polls(random, frames, misses):
    """[(ms after the first frame, frames seen)]: every 0.6 s or so, some polls never came."""
    out = []
    now = frames[0] + random.randrange(1, 600 * MS)
    while now < frames[-1] + 700 * MS:
        if random.random() >= misses:
            out.append(((now - frames[0]) // MS, [t for t in frames if t <= now][-SHOWN:]))
        now += random.randrange(550 * MS, 750 * MS)
    return out


def write_raw(random, path, seen, epoch_ms):
    """As launchbench.sh writes it: the refresh period, the frames in ring order, a frame not shown yet."""
    with open(path, "w") as f:
        for at, frames in seen:
            f.write("# poll %d\n16666666\n" % (epoch_ms + at))
            rows = ["%d\t%d\t%d\n" % (t - 9 * MS, t, t - 8 * MS) for t in frames]
            if random.random() < 0.3:
                rows.append("%d\t%d\t%d\n" % (frames[-1], (1 << 63) - 1, frames[-1]))
            rows += ["0\t0\t0\n"] * random.choice([0, 0, 3])
            f.write("".join(rows) + "\n")


def recount(seen):
    """Every pair of neighbours that one poll saw, by looking at every poll."""
    pairs = set()
    for _, frames in seen:
        pairs.update(zip(frames, frames[1:]))
    every = sorted({t for _, frames in seen for t in frames})
    kept = [(b, (b - a) / 1e6) for a, b in zip(every, every[1:]) if (a, b) in pairs]
    return kept, max(0, len(every) - 1) - len(kept)


def pairs_kept(random, longest_pause_ms, misses):
    frames = timeline(random, random.randint(2, 900), longest_pause_ms)
    seen = polls(random, frames, misses)
    with tempfile.TemporaryDirectory(prefix="tb32-frames-") as folder:
        path = os.path.join(folder, "frames.raw")
        write_raw(random, path, seen, 1_760_000_000_000)
        got, gaps = frametimes.intervals(*frametimes.parse(path))
    want, want_gaps = recount(seen)
    if (got, gaps) != (want, want_gaps):
        lost = [round(ms) for t, ms in want if (t, ms) not in got]
        return "%d frames, %d polls: %d intervals and %d gaps, recount says %d and %d; lost pauses (ms): %s" % (
            len(frames), len(seen), len(got), gaps, len(want), want_gaps, lost[:5])


def short_pauses(random):
    # A poll that never came must not turn into one huge frame.
    return pairs_kept(random, 900, random.choice([0, 0.1, 0.5]))


def long_pauses(random):
    # Four polls or more in a freeze all end at the same frame; the freeze then counted as missing polls.
    return pairs_kept(random, 12_000, 0)


def numbers(random):
    count = random.choice([1, 2, 3, random.randint(4, 400)])
    t = random.random() * 100
    rows = []
    for _ in range(count):
        ms = random.choice([8.33, 16.67, 16.67, 33.33, 33.4, 100.0, 250.0, random.uniform(1, 40), random.uniform(1, 4000)])
        t += ms / 1000
        rows.append((t, ms))
    window = random.choice([1, 10, 180])
    got = frametimes.stats(rows, window)
    for name, part in (("all", rows), ("first_%ds" % window, [r for r in rows if r[0] <= window])):
        ms = [m for _, m in part]
        have = got[name]
        if have["frames"] != len(ms):
            return "%s: %d frames, not %d" % (name, have["frames"], len(ms))
        if not ms:
            continue
        cut = statistics.quantiles(ms, n=100, method="inclusive") if len(ms) > 1 else ms * 99
        drawn = [m for m in ms if m <= 250]
        want = {"fps": 1000 * len(ms) / sum(ms), "fps_playing": 1000 / statistics.fmean(drawn) if drawn else None,
                "low1_fps": 1000 / cut[98], "p50_ms": statistics.median(ms), "p99_ms": cut[98], "max_ms": max(ms),
                "over_33ms": len([m for m in ms if m > 33.4]), "over_100ms": len([m for m in ms if m > 100])}
        for key, value in want.items():
            if (have[key] is None) != (value is None) or value is not None and abs(have[key] - value) > 0.0051:
                return "%s %s is %s, recount %s; frames %s" % (name, key, have[key], value, ms[:20])


def refresh_rate(random):
    # 45 fps on a 90 Hz screen is a game that misses every second refresh, not a slow phone.
    hz = random.choice([60, 90, 120, 144])
    times = [1000 / hz * random.choice([1, 1, 2, 3]) + random.uniform(-0.3, 0.3) for _ in range(random.randint(50, 300))]
    times += [random.uniform(60, 3000) for _ in range(random.randrange(10))]
    times += [random.uniform(1, 60) for _ in range(len(times) // 25)]
    random.shuffle(times)
    got = frametimes.panel_hz(times)
    if got != hz:
        return "%d Hz read as %s; frames %s" % (hz, got, [round(t, 1) for t in times[:20]])


prop.check("frame intervals match a recount", 150, short_pauses)
prop.check("a long freeze is a slow frame", 100, long_pauses)
prop.check("frame numbers match a recount", 1500, numbers)
prop.check("refresh rate from frame times", 500, refresh_rate)
prop.finish()

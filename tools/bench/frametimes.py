#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: turns the frame times a launch-bench run collected into a graph
# people can look at: milliseconds per frame over time, with the 16.7 ms (60 fps)
# and 33.3 ms (30 fps) lines, and fps and 1% low fps in the title. Also writes
# the CSV behind it. Needs matplotlib for the PNG (the numbers and the CSV do
# not): `pip install matplotlib`.
#
#   frametimes.py <run folder | frames.raw> [options]
#
#   -o, --png FILE        graph (default <folder>/frametimes.png)
#   --csv FILE            one row per frame: time_s (seconds after launch), frame_ms
#                         (default <folder>/frames.csv)
#   --json                print the numbers as JSON instead of text
#   --title TEXT          graph title prefix (default: the folder name)
#   --offset-ms N         launch to first frame, ms (shifts the time axis so 0 is
#                         the launch; default: read from <folder>/run.json, else 0)
#   --window S            the "first S seconds" window of the stutter counts
#                         (default 180)
#   --ymax MS             top of the graph (default: fit, capped at 250)
#
# Input is frames.raw as launchbench.sh writes it: poll blocks, each a line
# "# poll <phone epoch ms>" followed by the lines of `dumpsys SurfaceFlinger
# --latency <layer>` (the first, a refresh period, is skipped; the second
# column is when the frame reached the screen, in CLOCK_MONOTONIC ns). Every
# poll shows the last ~127 frames, so polls overlap; frames are de-duplicated
# by timestamp. A frame interval is kept only when one poll saw both frames,
# so a missed poll never shows up as one huge frame: it is counted as a gap and
# its frames are lost.

import argparse
import json
import math
import os
import sys

BAD = 9_000_000_000_000_000_000


def parse(path):
    """Returns (sorted unique frame timestamps in ns, poll windows [(lo, hi)])."""
    stamps = set()
    windows = []
    cur = []

    def close():
        if len(cur) >= 2:
            windows.append((min(cur), max(cur)))
        cur.clear()

    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("#"):
                close()
                continue
            parts = line.split()
            if len(parts) != 3 or not all(p.lstrip("-").isdigit() for p in parts):
                continue
            t = int(parts[1])
            if t <= 0 or t >= BAD:
                continue
            stamps.add(t)
            cur.append(t)
    close()
    return sorted(stamps), windows


def clock_offset_ns(path):
    """Phone epoch ns minus SurfaceFlinger ns: the first poll that saw frames, its `date` against its newest
    frame (the frame is at most a frame or two old). None when no poll saw a frame."""
    epoch = None
    newest = 0
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("#"):
                if epoch is not None and newest:
                    return epoch * 1_000_000 - newest
                parts = line.split()
                epoch = int(parts[2]) if len(parts) == 3 and parts[2].isdigit() else None
                newest = 0
                continue
            parts = line.split()
            if len(parts) == 3 and parts[1].isdigit() and 0 < int(parts[1]) < BAD:
                newest = max(newest, int(parts[1]))
    return epoch * 1_000_000 - newest if epoch is not None and newest else None


def intervals(stamps, windows):
    """[(t_ns of the later frame, interval ms)] for frame pairs one poll saw."""
    out = []
    gaps = 0
    wi = 0
    for a, b in zip(stamps, stamps[1:]):
        # windows are in poll order, so lo and hi grow: advance past windows
        # that end at a or before (b is later), then test the next few.
        while wi < len(windows) and windows[wi][1] <= a:
            wi += 1
        seen = False
        for lo, hi in windows[wi:wi + 4]:
            if lo <= a and b <= hi:
                seen = True
                break
            if lo > a:
                break
        if seen:
            out.append((b, (b - a) / 1e6))
        else:
            gaps += 1
    return out, gaps


def panel_hz(frame_ms):
    """The screen's refresh rate, read from the frame times: a frame stays up for whole refreshes, so the
    times are multiples of one period. The slowest rate that fits 9 of 10 frames, or None when none does
    (the rate changed on the way). A 120 Hz screen on which every frame stays up two refreshes reads as 60:
    the same picture."""
    times = [ms for ms in frame_ms if ms < 60]
    for hz in (60, 90, 120, 144):
        period = 1000 / hz
        fit = sum(abs(ms - max(1, round(ms / period)) * period) < 0.6 for ms in times)
        if times and fit >= 0.9 * len(times):
            return hz
    return None


def percentile(sorted_vals, p):
    if not sorted_vals:
        return None
    k = (len(sorted_vals) - 1) * p / 100.0
    lo, hi = math.floor(k), math.ceil(k)
    if lo == hi:
        return sorted_vals[int(k)]
    return sorted_vals[lo] + (sorted_vals[hi] - sorted_vals[lo]) * (k - lo)


def stats(rows, window_s):
    """rows: [(t_s, ms)]. Numbers over the whole run and over the first window."""
    def one(sel):
        ms = sorted(m for _, m in sel)
        if not ms:
            return {"frames": 0}
        span = sel[-1][0] - sel[0][0] + sel[0][1] / 1000.0
        p99 = percentile(ms, 99)
        return {
            "frames": len(ms),
            "fps": round(len(ms) / span, 2) if span > 0 else None,
            # while the game was drawing: 1000 / mean frame time, pauses (ads, loading) over 250 ms left out
            "fps_playing": round(1000.0 * sum(1 for m in ms if m <= 250.0) / sum(m for m in ms if m <= 250.0), 2)
            if any(m <= 250.0 for m in ms) else None,
            "low1_fps": round(1000.0 / p99, 2) if p99 else None,
            "p50_ms": round(percentile(ms, 50), 2),
            "p99_ms": round(p99, 2),
            "max_ms": round(ms[-1], 2),
            "over_33ms": sum(1 for m in ms if m > 33.4),
            "over_100ms": sum(1 for m in ms if m > 100.0),
        }
    first = [r for r in rows if r[0] <= window_s]
    return {"all": one(rows), f"first_{window_s}s": one(first)}


def draw(rows, png, title, stat, ymax_arg):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    ts = [t for t, _ in rows]
    ms = [m for _, m in rows]
    top = ymax_arg or min(250.0, max(50.0, max(ms) * 1.1))
    fig, ax = plt.subplots(figsize=(12, 4.8), dpi=110)
    # no line across a pause: break it at a frame slower than the top of the graph and
    # where frames are missing (more than 0.5 s since the last drawn frame)
    line = [float("nan") if m > top or (i and t - ts[i - 1] > 0.5) else m for i, (t, m) in enumerate(rows)]
    ax.plot(ts, line, lw=0.6, color="#1f6feb", marker=".", markersize=1.5, zorder=2)
    over = [(t, m) for t, m in rows if m > 33.4]
    if over:
        ax.scatter([t for t, _ in over], [min(m, top) for _, m in over], s=9, color="#d1242f", zorder=3,
                   label=f"slower than 33 ms ({len(over)})")
    ax.axhline(1000 / 60, color="#2da44e", lw=1, ls="--", label="16.7 ms (60 fps)")
    ax.axhline(1000 / 30, color="#bf8700", lw=1, ls="--", label="33.3 ms (30 fps)")
    ax.set_ylim(0, top)
    ax.set_xlim(max(0.0, ts[0] - 2), max(ts[-1] + 2, 1))
    ax.set_xlabel("seconds after launch")
    ax.set_ylabel("milliseconds per frame (lower is better)")
    a = stat["all"]
    ax.set_title(f"{title}: {a['fps']} fps ({a['fps_playing']} while drawing), 1% low {a['low1_fps']} fps, "
                 f"{a['over_33ms']} frames over 33 ms, {a['over_100ms']} over 100 ms")
    clipped = sum(1 for m in ms if m > top)
    if clipped:
        ax.text(0.995, 0.97, f"{clipped} frames above {top:.0f} ms drawn at the top", transform=ax.transAxes,
                ha="right", va="top", fontsize=8, color="#57606a")
    ax.grid(alpha=0.25)
    ax.legend(loc="upper left", fontsize=8)
    fig.tight_layout()
    fig.savefig(png)
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("-o", "--png")
    ap.add_argument("--csv")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--title")
    ap.add_argument("--offset-ms", type=float)
    ap.add_argument("--window", type=int, default=180)
    ap.add_argument("--ymax", type=float)
    a = ap.parse_args()

    folder = a.src if os.path.isdir(a.src) else os.path.dirname(os.path.abspath(a.src))
    raw = os.path.join(a.src, "frames.raw") if os.path.isdir(a.src) else a.src
    if not os.path.exists(raw):
        sys.exit(f"frametimes: no {raw}")
    offset = a.offset_ms
    if offset is None:
        offset = 0.0
        rj = os.path.join(folder, "run.json")
        if os.path.exists(rj):
            offset = float(json.load(open(rj)).get("first_frame_ms") or 0)
    stamps, windows = parse(raw)
    ivs, gaps = intervals(stamps, windows)
    if len(ivs) < 2:
        sys.exit(f"frametimes: {raw} has {len(stamps)} frames, {len(ivs)} usable intervals")
    t0 = stamps[0]
    rows = [(offset / 1000.0 + (t - t0) / 1e9, ms) for t, ms in ivs]
    st = stats(rows, a.window)
    st["polls"] = len(windows)
    st["coverage_gaps"] = gaps
    st["first_frame_offset_ms"] = offset
    csv_path = a.csv or os.path.join(folder, "frames.csv")
    with open(csv_path, "w") as f:
        f.write("time_s,frame_ms\n")
        for t, m in rows:
            f.write(f"{t:.4f},{m:.3f}\n")
    png = a.png or os.path.join(folder, "frametimes.png")
    title = a.title or os.path.basename(os.path.abspath(folder))
    try:
        draw(rows, png, title, st, a.ymax)
        st["png"] = png
    except ImportError:
        print("frametimes: matplotlib is missing (pip install matplotlib); CSV and numbers only", file=sys.stderr)
    if a.json:
        print(json.dumps(st, indent=2))
    else:
        for k in ("all", f"first_{a.window}s"):
            print(k, " ".join(f"{x}={y}" for x, y in st[k].items()))
        print(f"polls={st['polls']} coverage_gaps={gaps} csv={csv_path}" + (f" png={png}" if "png" in st else ""))


if __name__ == "__main__":
    main()

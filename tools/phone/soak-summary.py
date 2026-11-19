#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: write summary.md for one soak.sh run folder: did the game stay
# up (pid changes, crash lines), fps over time, memory growth, thermals, taps,
# and the Tango check. Reads samples.csv, meta.txt, crash.txt, tango.txt and
# the shots/ folder; writes <folder>/summary.md. Standard library only.
#
#   soak-summary.py <soak run folder>

import csv
import os
import statistics
import sys


def num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def slope_per_hour(xs, ys):
    """Least-squares slope of ys over xs (minutes), per 60 minutes."""
    pts = [(x, y) for x, y in zip(xs, ys) if x is not None and y is not None]
    if len(pts) < 3:
        return None
    mx = sum(p[0] for p in pts) / len(pts)
    my = sum(p[1] for p in pts) / len(pts)
    den = sum((p[0] - mx) ** 2 for p in pts)
    if den == 0:
        return None
    return 60 * sum((p[0] - mx) * (p[1] - my) for p in pts) / den


def fmt(v, digits=1):
    return "-" if v is None else f"{v:.{digits}f}"


def mean(vals):
    vals = [v for v in vals if v is not None]
    return statistics.mean(vals) if vals else None


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: soak-summary.py <soak run folder>")
    out = sys.argv[1]
    meta = {}
    path = os.path.join(out, "meta.txt")
    if os.path.exists(path):
        for line in open(path, encoding="utf-8", errors="replace"):
            if "=" in line:
                k, v = line.rstrip("\n").split("=", 1)
                meta[k] = v
    rows = []
    path = os.path.join(out, "samples.csv")
    if os.path.exists(path):
        rows = list(csv.DictReader(open(path, encoding="utf-8", errors="replace")))
    crash = []
    path = os.path.join(out, "crash.txt")
    if os.path.exists(path):
        crash = [l.rstrip("\n") for l in open(path, encoding="utf-8", errors="replace")]
    tango = []
    path = os.path.join(out, "tango.txt")
    if os.path.exists(path):
        tango = [l.rstrip("\n") for l in open(path, encoding="utf-8", errors="replace")]
    shots = sorted(os.listdir(os.path.join(out, "shots"))) if os.path.isdir(os.path.join(out, "shots")) else []

    mins = [num(r["minute"]) for r in rows]
    # The counter is the fps source; SurfaceFlinger's frame times fill in when
    # the counter has nothing (games whose Java side swaps buffers).
    counter = [num(r["fps"]) for r in rows]
    sf = [num(r["sf_fps"]) for r in rows]
    use_counter = sum(v is not None for v in counter) >= max(1, sum(v is not None for v in sf) // 2)
    fps = counter if use_counter else sf
    fps_src = ("app-log counter " + next((r["fps_counter"] for r in rows if r["fps_counter"]), "")).strip() \
        if use_counter else "SurfaceFlinger frame times"
    pss = [None if num(r["pss_kb"]) is None else num(r["pss_kb"]) / 1024 for r in rows]
    rss = [None if num(r["rss_kb"]) is None else num(r["rss_kb"]) / 1024 for r in rows]
    slot = [None if num(r["slot_pss_kb"]) is None else num(r["slot_pss_kb"]) / 1024 for r in rows]
    thr = [num(r["threads"]) for r in rows]
    fds = [num(r["fds"]) for r in rows]
    warm = [i for i, m in enumerate(mins) if m is not None and m >= 5]
    pss_slope = slope_per_hour([mins[i] for i in warm], [pss[i] for i in warm])
    pss_slope_all = slope_per_hour(mins, pss)
    rss_slope = slope_per_hour([mins[i] for i in warm], [rss[i] for i in warm])
    # Start minutes: minute 1 and every minute that began before the first
    # timed tap (loading, title screen). The rest is the steady part.
    tapwait = num(meta.get("tapwait")) or 0
    start_min = [i for i, m in enumerate(mins) if m is not None and (m == 1 or (m - 1) * 60 < tapwait)]
    steady = [fps[i] for i in range(len(rows)) if i not in start_min and fps[i] is not None]
    # One entry per event: a minute's note joins its events with "; ".
    events = [(r["minute"], e) for r in rows for e in (r.get("note") or "").split("; ") if e]
    ads_closed = [(m, e) for m, e in events if e.startswith("ad closed")]
    ads_seen = [(m, e) for m, e in events if e.startswith("not the game in front")]
    ads_stuck = [(m, e) for m, e in events if e.startswith("still in front after")]
    stores = [(m, e) for m, e in events if e.startswith("left ") and e.endswith(" with BACK")]
    unknown = [(m, e) for m, e in events if e.startswith("unknown guest activity")]
    ad_minutes = [r["minute"] for r in rows if (r.get("guest_activity") or "").startswith("ad:")]

    pids_seen = []
    for r in rows:
        p = r["main_pids"] or "none"
        if not pids_seen or pids_seen[-1][1] != p:
            pids_seen.append((r["minute"], p))
    same_pid = len(pids_seen) == 1 and pids_seen[0][1] != "none"
    crash_total = sum(int(num(r["crash_new"]) or 0) for r in rows)
    faults_total = sum(int(num(r["guest_faults_new"]) or 0) for r in rows)
    taps_ok = sum(int(num(r["taps_ok"]) or 0) for r in rows)
    taps_no = sum(int(num(r["taps_refused"]) or 0) for r in rows)
    not_front = [r["minute"] for r in rows if r["front"] != "yes"]
    asleep = [r["minute"] for r in rows if r["screen"] == "asleep"]
    th_status = [num(r["thermal_status"]) for r in rows]
    cpu = [num(r["cpu_max_c"]) for r in rows]
    gpu = [num(r["gpu_max_c"]) for r in rows]
    skin = [num(r["skin_c"]) for r in rows]
    batt = [num(r["battery_c"]) for r in rows]

    def first_last(vals, n=10):
        head = [v for v in vals[:n] if v is not None]
        tail = [v for v in vals[-n:] if v is not None]
        return (statistics.mean(head) if head else None, statistics.mean(tail) if tail else None)

    f_first, f_last = first_last(fps)
    fvals = sorted(v for v in fps if v is not None)
    L = []
    w = L.append
    w(f"# Soak: {meta.get('package', '?')}, {meta.get('minutes_ran', len(rows))} of {meta.get('minutes', '?')} min")
    w("")
    verdict = []
    verdict.append("same process the whole run" if same_pid else "process changed or died (see pid changes)")
    verdict.append(f"{crash_total} crash lines")
    if steady:
        verdict.append(f"steady fps {fmt(statistics.mean(steady))} avg, {fmt(statistics.median(steady))} median "
                       f"(first 10 min {fmt(f_first)}, last 10 {fmt(f_last)})")
    elif fvals:
        verdict.append(f"fps {fmt(f_first)} in the first 10 min, {fmt(f_last)} in the last 10")
    else:
        verdict.append("no fps samples")
    if pss_slope is not None:
        verdict.append(f"memory (PSS) {fmt(pss_slope)} MB per hour after minute 5")
    if any(v is not None for v in th_status):
        verdict.append(f"thermal status up to {int(max(v for v in th_status if v is not None))}")
    w("Answer: " + "; ".join(verdict) + ".")
    w("")
    w(f"- End: {meta.get('end_reason', '?')}")
    w(f"- Started {meta.get('start', '?')}, ended {meta.get('end', '?')} (phone clock)")
    w(f"- APK: `{meta.get('apk', '?')}`")
    w(f"- Tap file: `{meta.get('tapfile') or 'none'}`; taps done {taps_ok}, refused {taps_no} (refused = our app not in front, an ad in front, or not found)")
    if meta.get("switches"):
        w(f"- Switches: {meta['switches']}")
    if meta.get("launch_extras"):
        w(f"- Launch extras: `{meta['launch_extras']}`")
    w(f"- App: {meta.get('app', '?')}; phone: {meta.get('device', '?')}; screen-off timeout {meta.get('screen_off_timeout', '?')} ms")
    w("")
    w("## Process")
    w("")
    w("| From minute | Main pid(s) |")
    w("|---|---|")
    for m, p in pids_seen:
        w(f"| {m} | {p} |")
    if not pids_seen:
        w("| - | no samples |")
    w(f"\nMinutes with our app not in front: {', '.join(not_front) or 'none'}. Minutes the screen had gone to sleep: {', '.join(asleep) or 'none'}.")
    w(f"Faults the guest's own handler took (by design, not crashes): {faults_total}.")
    w("")
    w(f"## fps ({fps_src})")
    w("")
    if fvals:
        w(f"All minutes: avg {fmt(statistics.mean(fvals))}, median {fmt(statistics.median(fvals))}, "
          f"p10 {fmt(fvals[len(fvals) // 10])}, lowest minute {fmt(fvals[0])}; {len(fvals)} of {len(rows)} minutes had a value.")
        sv = sorted(steady)
        if sv:
            w(f"Steady (after the start minutes): avg {fmt(statistics.mean(sv))}, median {fmt(statistics.median(sv))}, "
              f"p10 {fmt(sv[len(sv) // 10])}, lowest minute {fmt(sv[0])}.")
        w("Start minutes (minute 1 and minutes before the first timed tap at "
          f"{int(tapwait)} s): " + (", ".join(f"{rows[i]['minute']}: {fmt(fps[i])}" for i in start_min) or "none") + ".")
        w("Every frame the game shows counts: menus, loading and death screens too.")
        if ad_minutes:
            w(f"Minutes that ended with an ad in front: {', '.join(ad_minutes)}.")
    else:
        w("No fps value in any minute.")
    w("")
    w("## Ads and other screens")
    w("")
    w(f"- Ad, web or store activities seen: {len(ads_seen)}; closed with BACK: {len(ads_closed)}; still up after 6 BACK: {len(ads_stuck)}.")
    w(f"- Play Store or a browser left with BACK: {len(stores)}. Unknown guest activities (only noted): {len(unknown)}.")
    for m, e in [x for x in events if x in ads_seen + ads_closed + ads_stuck + stores + unknown][:20]:
        w(f"  - minute {m}: {e[:200]}")
    w("")
    w("## Over time (10-minute blocks)")
    w("")
    w("| Minutes | fps | PSS MB | RSS MB | slot PSS MB | threads | fds | thermal | CPU °C | GPU °C | skin °C | battery °C | crash lines |")
    w("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for start in range(0, len(rows), 10):
        blk = range(start, min(start + 10, len(rows)))
        st = [th_status[i] for i in blk if th_status[i] is not None]
        mx = lambda vals: max((vals[i] for i in blk if vals[i] is not None), default=None)
        w(f"| {rows[blk[0]]['minute']}-{rows[blk[-1]]['minute']} | {fmt(mean([fps[i] for i in blk]))} | "
          f"{fmt(mean([pss[i] for i in blk]))} | {fmt(mean([rss[i] for i in blk]))} | {fmt(mean([slot[i] for i in blk]))} | "
          f"{fmt(mx(thr), 0)} | {fmt(mx(fds), 0)} | {int(max(st)) if st else '-'} | {fmt(mx(cpu))} | {fmt(mx(gpu))} | "
          f"{fmt(mx(skin))} | {fmt(mx(batt))} | {sum(int(num(rows[i]['crash_new']) or 0) for i in blk)} |")
    w("")
    w("## Memory growth")
    w("")
    def first_val(vals):
        return next((v for v in vals if v is not None), None)
    def last_val(vals):
        return next((v for v in reversed(vals) if v is not None), None)
    w(f"- PSS: {fmt(first_val(pss))} MB at the first sample, {fmt(last_val(pss))} MB at the last, peak {fmt(max((v for v in pss if v is not None), default=None))} MB; slope {fmt(pss_slope)} MB/hour (least squares, minutes 5 on), {fmt(pss_slope_all)} MB/hour over all minutes.")
    w(f"- RSS: {fmt(first_val(rss))} -> {fmt(last_val(rss))} MB; slope {fmt(rss_slope)} MB/hour.")
    w(f"- Threads {fmt(first_val(thr), 0)} -> {fmt(last_val(thr), 0)}; open fds {fmt(first_val(fds), 0)} -> {fmt(last_val(fds), 0)}.")
    # fd_kinds ("sock=3 pipe=8 ..."; older runs have no such column): the
    # kinds that grew name what leaks.
    kinds = [dict(p.split("=", 1) for p in (r.get("fd_kinds") or "").split() if "=" in p) for r in rows]
    kinds = [k for k in kinds if k]
    if kinds:
        first, last = kinds[0], kinds[-1]
        parts = [f"{k} {first.get(k, '0')} -> {v}" for k, v in last.items()]
        grew = [k for k, v in last.items() if int(v) > int(first.get(k, "0"))]
        w(f"- fds by kind: {', '.join(parts)}. Grew: {', '.join(grew) if grew else 'none'}.")
    w("")
    w("## Crash lines")
    w("")
    if crash:
        w(f"{len(crash)} lines in crash.txt; the first 20:")
        w("")
        w("```")
        L.extend(l[:240] for l in crash[:20])
        w("```")
    else:
        w("None (logcat of our processes: no FATAL, SIGSEGV, SIGABRT, Abort message, backtrace, ANR, guest killed or guest exited line).")
    w("")
    w("## Tango check (our processes' own mappings)")
    w("")
    if tango:
        w("```")
        L.extend(tango)
        w("```")
        counts = [t for t in tango if "tango_maps=" in t]
        bad = [t for t in counts if "tango_maps=0" not in t or "lib32_maps=0" not in t]
        w("Every process: no Tango mapping and no 32-bit platform library." if not bad else
          f"{len(bad)} process line(s) show a Tango or 32-bit platform library mapping: the `map:` lines name them.")
    else:
        w("No tango.txt (the run ended before the check).")
    w("")
    w("## Screenshots")
    w("")
    w(", ".join(f"`shots/{s}`" for s in shots) or "none")
    w("")
    w("Per minute: `samples.csv`. Logs: `run.log`, `taps.log`, `logcat.txt.gz`, `app-logs/`.")
    open(os.path.join(out, "summary.md"), "w", encoding="utf-8").write("\n".join(L) + "\n")


if __name__ == "__main__":
    main()

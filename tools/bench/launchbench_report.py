#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: reads the run folders tools/phone/launchbench.sh wrote and prints
# the launch numbers: per run, then the median over the runs. Also writes
# metrics.json in each run folder, and results.csv + summary.md in the parent.
# Runs frametimes.py's code for the frame numbers (and the graph, when
# matplotlib is there).
#
#   launchbench_report.py <result folder>        folder holding run-1, run-2, ...
#   launchbench_report.py <run folder>           one run
#
# What a number means (WINDOW is 150 s of play from frame 600 on; env BENCH_WINDOW; a game that
# never reaches frame 600 is counted from its first frame):
#   first_frame_ms     launch to the game's first presented frame, in both modes
#                      on one clock: the time of the runtime's "gfx: first
#                      eglSwapBuffers" (or vkQueuePresentKHR) line, in the app
#                      log or the module's logcat, minus the phone clock just
#                      before `am start`. Empty for a module run without the
#                      line; a container run without it takes SurfaceFlinger's
#                      first frame on the same clock (first_frame_from says so).
#   frame600_ms        launch to the 600th presented frame, the same way ("gfx:
#                      eglSwapBuffers 600").
#   activity_window_ms `am start -W`'s TotalTime: when the launched activity's
#                      window first drew. A window drawn is not a game frame:
#                      never compare it with first_frame_ms.
#   fps, low1_fps      frames per second over the WINDOW from SurfaceFlinger's
#                      present times (frames / seconds, so loading and ad pauses
#                      count against it); 1% low is 1000 / the 99th percentile
#                      frame time. fps_playing is 1000 / the mean frame time with
#                      pauses over 250 ms left out: the speed while it draws.
#   panel_hz           the screen's refresh rate over the WINDOW, read from the
#                      frame times (frametimes.py panel_hz). Read fps with it: a
#                      60 fps game that misses every second refresh of a 90 Hz
#                      screen shows 45. Empty when the rate changed on the way.
#   over_33ms, over_100ms
#                      frames slower than 33.4 / 100 ms in the WINDOW (same source).
#   translate_ms       dynarmic: guest-to-IR plus host emit time, summed over all
#                      guest threads, up to the end of the WINDOW (the last
#                      "bench:" log line at or before it); translate_blocks and
#                      translate_total_ms (whole run) alongside.
#   translate_unique   of translate_blocks: blocks no guest thread had made
#                      before; the rest were made again by another thread's
#                      code cache (translate_other_cache) or by the same one
#                      after an invalidation (translate_again).
#   shared_copied      blocks a thread copied from another thread's translation
#                      instead of translating (switch debug.armbat.sharedcode),
#                      and shared_copy_ms, the time that took. shared_waits and
#                      shared_wait_ms: misses that waited for another thread
#                      already making the same block, instead of making it too.
#   verify_checked, verify_mismatch
#                      verify mode (debug.armbat.sharedcode = verify): repeat
#                      translations compared with the shared copy, and how many
#                      differed, over the whole run. Must be 0. A mismatch is
#                      sorted by cause: verify_guest_changed (the guest code
#                      under the block changed since), verify_ir_differs (same
#                      guest code, other IR), verify_host_differs (same IR,
#                      other host code).
#   saved_loaded       blocks taken from the saved translations of an earlier
#                      run (debug.armbat.savedcode) instead of translated, up to
#                      the end of the WINDOW; saved_indexed is how many the file
#                      held at launch, saved_open_ms the time opening it took,
#                      saved_load_ms the time reading and checking the loaded
#                      ones, saved_stale saved blocks whose guest code was
#                      different this run, saved_written blocks this run added.
#   saved_verify_checked, saved_verify_mismatch
#                      verify mode (debug.armbat.savedcode = verify): fresh
#                      translations compared with the saved copy, and how many
#                      differed, over the whole run. Must be 0.
#   shader_*_ms        time inside glCompileShader / glLinkProgram /
#                      glProgramBinary as the GLES thunks saw it (container
#                      mode; the module's guest talks to the driver directly,
#                      so these stay empty there).
#   app_over_100ms     the same frames as the app counted them (a swap-to-swap
#                      gap, container mode only), a cross-check of over_100ms.

import csv
import datetime as dt
import glob
import json
import os
import re
import statistics
import sys
import shutil

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frametimes  # noqa: E402

WINDOW = int(os.environ.get("BENCH_WINDOW", 150))  # seconds of play, counted from frame 600
STAMP = "%Y-%m-%d %H:%M:%S.%f"


def parse_ts(text):
    return dt.datetime.strptime(text[:23], STAMP)


def log_lines(run):
    """(datetime, text) for the app log lines of the run, oldest file first."""
    files = sorted(glob.glob(os.path.join(run, "app-logs", "current.[0-9].log")), reverse=True)
    files += glob.glob(os.path.join(run, "app-logs", "current.log"))
    lc = os.path.join(run, "logcat.txt")
    if os.path.exists(lc):
        files.append(lc)
    for path in files:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                if path.endswith("logcat.txt"):
                    # logcat -v threadtime: "MM-DD HH:MM:SS.mmm pid tid I Tag: text"; the year is the run's.
                    m = re.match(r"(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) ", line)
                    if not m:
                        continue
                    yield dt.datetime.strptime(f"{RUN_YEAR}-{m.group(1)}", STAMP), line[19:]
                elif re.match(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} ", line):
                    yield parse_ts(line), line[24:]


RUN_YEAR = dt.date.today().year


def kv(text):
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", text)}


def metrics(run):
    meta = json.load(open(os.path.join(run, "run.json")))
    global RUN_YEAR
    t0 = dt.datetime.strptime(meta["t0"], STAMP)
    RUN_YEAR = t0.year
    rows = []
    first = f600 = None
    missing = False
    at_window = at_end = None
    benches = []
    for ts, text in log_lines(run):
        if ts < t0:
            continue
        if first is None and re.search(r"gfx: first (eglSwapBuffers|vkQueuePresentKHR)", text):
            first = (ts - t0).total_seconds() * 1000
        if f600 is None and re.search(r"gfx: (eglSwapBuffers|vkQueuePresentKHR) 600$", text.strip()):
            f600 = (ts - t0).total_seconds() * 1000
        if "dev launch:" in text and "is not in the library" in text:
            missing = True
        if "bench: up_ms=" in text:
            # a sample can take two lines with the same up_ms (the log cuts a line at about 1 KB)
            sample = kv(text)
            if benches and benches[-1][1].get("up_ms") == sample.get("up_ms"):
                benches[-1][1].update(sample)
            else:
                benches.append((ts, sample))
            at_end = benches[-1][1]
    m = {"mode": meta["mode"], "package": meta["package"], "seconds": meta["seconds"], "first_frame_ms": first,
         "frame600_ms": f600, "activity_window_ms": meta.get("am_start_total_ms"),
         "front_at_end": meta.get("front_at_end")}
    if missing:
        m["not_launched"] = True
    raw = os.path.join(run, "frames.raw")
    if os.path.exists(raw):
        stamps, windows = frametimes.parse(raw)
        ivs, gaps = frametimes.intervals(stamps, windows)
        # time base: SurfaceFlinger's clock mapped to the phone clock with the polls' `date`, so the graph
        # lines up with the launch whatever layer the first frames came from
        off = frametimes.clock_offset_ns(raw)
        t0_ms = t0.timestamp() * 1000
        if off is not None:
            live = [s for s in stamps if (s + off) / 1e6 >= t0_ms]
        else:
            live = stamps
        if meta["mode"] == "container" and not missing and first is None and live and off is not None:
            # the game never logs an eglSwapBuffers (a GLSurfaceView game swaps in the Java framework):
            # first and 600th frame from SurfaceFlinger (about 0.1 s accurate)
            m["first_frame_ms"] = (live[0] + off) / 1e6 - t0_ms
            if len(live) >= 600:
                m["frame600_ms"] = (live[599] + off) / 1e6 - t0_ms
            m["first_frame_from"] = "surfaceflinger"
        if len(ivs) >= 2:
            if off is not None:
                rows = [(((t + off) / 1e6 - t0_ms) / 1000, ms) for t, ms in ivs]
            else:
                offset = m["first_frame_ms"] or 0.0
                rows = [(offset / 1000 + (t - stamps[0]) / 1e9, ms) for t, ms in ivs]
            # the playing window: WINDOW seconds from frame 600 (the game past its loading), or from
            # the first frame when it never got to 600; SurfaceFlinger's frame 600 when the log has neither
            start = (m["frame600_ms"] or m["first_frame_ms"] or 0.0) / 1000
            if not start and off is not None and live:
                start = ((live[599] if len(live) >= 600 else live[0]) + off) / 1e9 - t0_ms / 1000
            rows = [r for r in rows if start <= r[0] <= start + WINDOW]
            m.update(window_start_s=round(start, 2), window_end_s=round(start + WINDOW, 2), coverage_gaps=gaps)
        if len(ivs) >= 2 and len(rows) >= 2:
            st = frametimes.stats(rows, 1e9)
            w = st["all"]
            m.update(fps=w.get("fps"), fps_playing=w.get("fps_playing"), low1_fps=w.get("low1_fps"),
                     panel_hz=frametimes.panel_hz([ms for _, ms in rows]),
                     over_33ms=w.get("over_33ms"), over_100ms=w.get("over_100ms"), frames=w.get("frames"))
            with open(os.path.join(run, "frames.csv"), "w") as f:
                f.write("time_s,frame_ms\n")
                for t, ms in rows:
                    f.write(f"{t:.4f},{ms:.3f}\n")
            try:
                frametimes.draw(rows, os.path.join(run, "frametimes.png"),
                                f"{meta['package']} {meta['mode']} {os.path.basename(run)}", st, None)
            except ImportError:
                pass
    if benches:
        end = t0 + dt.timedelta(seconds=m.get("window_end_s", WINDOW))
        at_window = next((d for ts, d in reversed(benches) if ts <= end), None)
    if at_window:
        d = at_window
        m.update(translate_ms=d["translate_ir_ms"] + d["translate_emit_ms"], translate_blocks=d["translate_blocks"],
                 translate_code_kb=d["translate_code_kb"], cache_clears=d["cache_clears"],
                 shader_compile_ms=d["compile_ms"], shader_link_ms=d["link_ms"], shader_binary_ms=d["binary_ms"],
                 shader_ms=d["compile_ms"] + d["link_ms"] + d["binary_ms"],
                 shader_programs=d["link_n"], app_over_100ms=d["frames_gt100"])
        # Builds from before these counters leave them out.
        for key in ("translate_unique", "translate_other_cache", "translate_again", "shared_copied",
                    "shared_copy_ms", "shared_waits", "shared_wait_ms", "saved_indexed", "saved_open_ms",
                    "saved_loaded", "saved_load_ms", "saved_stale", "saved_written"):
            if key in d:
                m[key] = d[key]
    if at_end:
        m["translate_total_ms"] = at_end["translate_ir_ms"] + at_end["translate_emit_ms"]
        # Verify counts cover the whole run, not only the window.
        for key in ("verify_checked", "verify_mismatch", "verify_guest_changed", "verify_ir_differs",
                    "verify_host_differs", "saved_verify_checked", "saved_verify_mismatch"):
            if key in at_end:
                m[key] = at_end[key]
    json.dump(m, open(os.path.join(run, "metrics.json"), "w"), indent=1)
    return m


COLUMNS = ["first_frame_ms", "frame600_ms", "activity_window_ms", "fps", "fps_playing", "low1_fps", "panel_hz",
           "over_33ms", "over_100ms", "translate_ms", "translate_blocks", "translate_code_kb",
           "translate_total_ms", "translate_unique", "translate_other_cache", "translate_again",
           "shared_copied", "shared_copy_ms", "shared_waits", "shared_wait_ms", "verify_checked",
           "verify_mismatch", "verify_guest_changed", "verify_ir_differs", "verify_host_differs", "saved_indexed",
           "saved_open_ms", "saved_loaded", "saved_load_ms", "saved_stale", "saved_written", "saved_verify_checked",
           "saved_verify_mismatch", "shader_ms",
           "shader_compile_ms", "shader_link_ms", "shader_binary_ms", "shader_programs", "app_over_100ms"]

# Game ids for the files the website reads: <id>.csv (time_s,frame_ms) and <id>.png.
GAME_IDS = {"com.kiloo.subwaysurf": "subway", "com.fingersoft.hillclimb": "hillclimb",
            "com.azurgames.stackball": "stackball", "org.ppsspp.ppsspp": "ppsspp",
            "com.h8games.helixjump": "helix"}



def fmt(v):
    if v is None:
        return "-"
    return f"{v:.1f}" if isinstance(v, float) and not float(v).is_integer() else f"{int(v)}"


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    target = sys.argv[1].rstrip("/")
    runs = sorted(glob.glob(os.path.join(target, "run-*")), key=lambda p: int(p.rsplit("-", 1)[1]))
    if not runs:
        runs, target = [target], os.path.dirname(target)
    results = [(os.path.basename(r), metrics(r)) for r in runs]
    med = {}
    for c in COLUMNS:
        vals = [m[c] for _, m in results if m.get(c) is not None]
        med[c] = statistics.median(vals) if vals else None
    head = results[0][1]
    lines = [f"# Launch bench: {head['package']} ({head['mode']}), {len(results)} run(s), window = {WINDOW} s from frame 600", "",
             "| run | " + " | ".join(COLUMNS) + " |", "|---|" + "---|" * len(COLUMNS)]
    for name, m in results:
        lines.append(f"| {name} | " + " | ".join(fmt(m.get(c)) for c in COLUMNS) + " |")
    lines.append("| **median** | " + " | ".join(fmt(med[c]) for c in COLUMNS) + " |")
    lines += ["", "Column meanings: tools/bench/launchbench_report.py (top comment).", ""]
    for name, m in results:
        if m.get("not_launched"):
            lines.append(f"- {name}: the game is NOT in the app's library and never ran; the frames are the app's own.")
        if m.get("front_at_end") not in (None, "yes"):
            lines.append(f"- {name}: the game was NOT in front at the end ({m.get('front_at_end')}); check the run's notes.")
    text = "\n".join(lines) + "\n"
    open(os.path.join(target, "summary.md"), "w").write(text)
    with open(os.path.join(target, "results.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["run"] + COLUMNS)
        for name, m in results:
            w.writerow([name] + [m.get(c) for c in COLUMNS])
        w.writerow(["median"] + [med[c] for c in COLUMNS])
    # The website's files: the frame times of the run with the median fps, named by game id.
    game = GAME_IDS.get(head["package"], head["package"].rsplit(".", 1)[-1])
    ranked = sorted((m.get("fps") or 0, name) for name, m in results if m.get("fps"))
    if ranked:
        pick = ranked[len(ranked) // 2][1]
        for ext in ("csv", "png"):
            src = os.path.join(target, pick, "frames.csv" if ext == "csv" else "frametimes.png")
            if os.path.exists(src):
                shutil.copyfile(src, os.path.join(target, f"{game}.{ext}"))
        print(f"{game}.csv, {game}.png: from {pick}")
    print(text)


if __name__ == "__main__":
    main()

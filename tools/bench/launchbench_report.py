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
#   launchbench_report.py --compare <A> <B>      two of either: B against A, but
#                  only when the phone was in the same state; else it says why
#                  not and exits with 3. --anyway prints the factors all the
#                  same, marked
#
# The phone's state decides start times as much as the code does: on the same
# build, warm runs took 1.3 times longer than cool ones. Two runs are alike when
# the battery differs by at most TEMP_LIMIT and the CPU's speed (clock cap and top
# clock held) by at most SPEED_LIMIT. The time per block is a second witness when
# both runs are one build (a faster JIT changes it too), and the only one for runs
# from before state.txt. Battery heat alone is not enough: at 36.8 C one Helix run
# was fast and one slow. So runs with no speed in common are "not proven alike",
# which counts as a no.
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
#   battery_c          battery temperature just before the start (state.txt, or
#                      cooldown.txt of older runs), thermal the phone's thermal
#                      status then (0 = none).
#   cpu_mhz            the clock the fastest CPU group held in the first 10 s: the
#                      highest one it spent 5 % of them at or above. Not the mean,
#                      which falls when a start gets shorter.
#   cpu_cap_pct        the lowest clock cap of any group at the start, 10 s later
#                      or at the end, as a share of its highest clock; under 100
#                      the phone was holding the CPU back. Both are empty for runs
#                      without state.txt.
#   translate_us, load_us
#                      time per block translated and per saved block loaded: the
#                      same work every time, so on one build they tell a fast
#                      phone from a slow one. Only from 20000 blocks on.
#   resume_ms          --resume: from the command that brings the live game back
#                      to its first new frame on the screen, median over the
#                      times it came back alive; resume_kept says how many did.
#                      It reads high by at most the time of one `dumpsys` call
#                      (tens of ms), which ties the two clocks. A game that
#                      had to start again is never in the median.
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
#   code_ms            all the time getting code ready took, over all threads, up
#                      to the end of the WINDOW: translate_ms, shared_copy_ms
#                      (saved_load_ms is in it), saved_open_ms (the code image's
#                      too), image_check_ms, and the threads that do only this:
#                      saved_unpack_ms, image_read_ms, image_make_ms (the image
#                      for the next start) and ahead_ms where a build has it.
#                      Reads low for older builds: before 0089 nothing counted
#                      the unpacking thread, and before 0040 shared_copy_ms left
#                      out unpacking and checking a saved block (saved_load_ms
#                      had that, and the copy again). Not in it: image_asked,
#                      how often a thread took a block from the image (tens of
#                      ns each, jitload-bench image has the number), and
#                      faults_minor and faults_major, the page faults of the
#                      whole process, Android's own code in it included.
#                      image_read_kb is what was read ahead of the image.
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
#   image_blocks       blocks in the code image an earlier run made of the saved
#                      translations (debug.armbat.codeimage); they run in place
#                      and are in none of the counts above. image_check_ms is
#                      the time hashing the guest code under them, image_killed
#                      how many were taken out since that code changed or an
#                      access faulted.
#   ahead_made         blocks that threads of their own translated before a
#                      guest thread needed them (debug.armbat.ahead), and the
#                      time that took on those threads (ahead_ms); ahead_taken
#                      is how many a guest thread then came to need. They are
#                      not in translate_blocks.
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
TEMP_LIMIT = 1.0  # degrees C of battery heat two runs may differ by
SPEED_LIMIT = 0.10  # share two runs' speeds may differ by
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
                    ts = dt.datetime.strptime(f"{RUN_START.year}-{m.group(1)}", STAMP)
                    if RUN_START - ts > dt.timedelta(days=180):  # the run went over New Year
                        ts = dt.datetime.strptime(f"{RUN_START.year + 1}-{m.group(1)}", STAMP)
                    yield ts, line[19:]
                elif re.match(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} ", line):
                    yield parse_ts(line), line[24:]


RUN_START = dt.datetime.now()


# What metrics() reads from every "bench:" sample.
BENCH_KEYS = {"translate_ir_ms", "translate_emit_ms", "translate_blocks", "translate_code_kb", "cache_clears",
              "compile_ms", "link_ms", "binary_ms", "link_n", "frames_gt100"}


# code_ms beside translate_ms: the counters whose times add up.
CODE_MS = ("shared_copy_ms", "saved_open_ms", "image_check_ms", "saved_unpack_ms", "image_read_ms", "image_make_ms",
           "ahead_ms")


def kv(text):
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", text)}


def phone_state(run):
    """battery_c, thermal, cpu_mhz, cpu_cap_pct of the run, as far as its files have them."""
    out = {}
    path = os.path.join(run, "cooldown.txt")
    if os.path.exists(path):
        text = open(path).read()
        for key, pattern in (("battery_c", r"battery ([\d.]+) C"), ("thermal", r"thermal status (\d+)")):
            found = re.search(pattern, text)
            if found:
                out[key] = float(found.group(1)) if key == "battery_c" else int(found.group(1))
    path = os.path.join(run, "state.txt")
    if not os.path.exists(path):
        return out
    blocks = {}
    caps = []
    top = {}
    for line in open(path):
        p = line.split()
        if line.startswith("# state") and len(p) >= 3:
            block = blocks.setdefault(p[2], {})
        elif not p or not blocks:
            continue
        elif p[0] == "temperature:" and "battery_c" not in block:
            block["battery_c"] = int(p[1]) / 10
        elif line.startswith("Thermal Status:"):
            block["thermal"] = int(p[2])
        elif p[0] == "build" and len(p) > 1:
            out["build"] = line[len("build "):].strip()
        elif p[0] == "cap" and len(p) == 4:
            caps.append(100 * int(p[2]) / int(p[3]))
            top[p[1]] = int(p[3])
        elif p[0] == "tis" and len(p) == 4:
            block.setdefault(p[1], {})[int(p[2])] = int(p[3])
    start = blocks.get("start", {})
    out.update({k: start[k] for k in ("battery_c", "thermal") if k in start})
    if caps:
        out["cpu_cap_pct"] = round(min(caps), 1)
    fastest = max(top, key=top.get) if top else None
    then = blocks.get("launched", {}).get(fastest)
    if then:
        spent = {khz: t - start.get(fastest, {}).get(khz, 0) for khz, t in then.items()}
        total = sum(spent.values())
        if fastest in start and total > 0:
            above = 0
            for khz in sorted(spent, reverse=True):
                above += spent[khz]
                if above >= 0.05 * total:
                    out["cpu_mhz"] = round(khz / 1000)
                    break
    return out


def resume(path):
    """(ms from the start command to the first new game frame or None, was it the same process)."""
    start = off = pids = None
    stamps = []
    old = newest = 0  # old: the newest frame from before the start command
    for line in open(path, errors="replace"):
        p = line.split()
        if line.startswith("# start "):
            start = int(p[2]) * 1_000_000
        elif line.startswith("# layer "):
            newest = 0
        elif line.startswith("# seen ") and start is None:
            old = max(old, newest)
        elif line.startswith("# seen ") and newest > old:
            # A frame shown before now: the smallest gap of all passes is the clocks' difference.
            gap = int(p[2]) * 1_000_000 - newest
            off = gap if off is None else min(off, gap)
        elif line.startswith("# pid "):
            pids = p[2:]
        elif len(p) == 3 and all(x.isdigit() for x in p) and 0 < int(p[1]) < frametimes.BAD:
            stamps.append(int(p[1]))
            newest = max(newest, int(p[1]))
    kept = bool(pids) and pids[0] != "none" and len(pids) % 2 == 0 and pids[:len(pids) // 2] == pids[len(pids) // 2:]
    if start is None or off is None:
        return None, kept
    new = [t for t in stamps if t > old and t + off > start]
    return (min(new) + off - start) / 1e6 if new else None, kept


def metrics(run):
    meta = json.load(open(os.path.join(run, "run.json")))
    global RUN_START
    t0 = RUN_START = dt.datetime.strptime(meta["t0"], STAMP)
    rows = []
    first = f600 = None
    missing = False
    restarts = []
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
        if "startup: natives registered" in text or "launch: start " in text:
            restarts.append(ts)
        if "bench: up_ms=" in text:
            # a sample can take several lines with the same up_ms (the log cuts a line at about 1 KB)
            sample = kv(text)
            if benches and benches[-1][1].get("up_ms") == sample.get("up_ms"):
                benches[-1][1].update(sample)
            else:
                benches.append((ts, sample))
    # Half a sample (the log was pulled or lost lines between them) counts for nothing.
    benches = [b for b in benches if not BENCH_KEYS - b[1].keys()]
    if benches:
        at_end = benches[-1][1]
    m = {"mode": meta["mode"], "package": meta["package"], "seconds": meta["seconds"], "first_frame_ms": first,
         "frame600_ms": f600, "activity_window_ms": meta.get("am_start_total_ms"),
         "front_at_end": meta.get("front_at_end")}
    m.update(phone_state(run))
    if missing:
        m["not_launched"] = True
    back = sorted(glob.glob(os.path.join(run, "resume-*.raw")), key=lambda p: int(p.rsplit("-", 1)[1][:-4]))
    if back:
        m["resume_all"] = []
        for path in back:
            ms, kept = resume(path)
            begun = re.search(r"^# start \d+ (.+)", open(path, errors="replace").read(), re.M)
            # the same process can still have started the game a second time (both times are the phone's own)
            if begun and any(0 <= (r - parse_ts(begun.group(1))).total_seconds() <= 60 for r in restarts):
                kept = False
            m["resume_all"].append({"ms": ms, "kept": kept})
        alive = [r["ms"] for r in m["resume_all"] if r["kept"] and r["ms"] is not None]
        m["resume_ms"] = statistics.median(alive) if alive else None
        m["resume_kept"] = len(alive)
    raw = os.path.join(run, "frames.raw")
    if os.path.exists(raw):
        stamps, windows = frametimes.parse(raw)
        ivs, gaps = frametimes.intervals(stamps, windows)
        # time base: SurfaceFlinger's clock mapped to the phone clock with the polls' `date`, so the graph
        # lines up with the launch whatever layer the first frames came from
        off = frametimes.clock_offset_ns(raw)
        # the phone's zone, not this computer's: they differ on a rented phone
        zone = meta.get("utc_offset")
        t0_ms = (dt.datetime.strptime(meta["t0"] + zone, STAMP + "%z") if zone else t0).timestamp() * 1000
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
        for key in ("saved_unpack_ms", "image_asked", "image_read_kb", "image_read_ms", "image_make_ms",
                    "faults_minor", "faults_major"):
            if key in d:
                m[key] = d[key]
        m["code_ms"] = m["translate_ms"] + sum(d.get(key, 0) for key in CODE_MS)
        # Builds from before these counters leave them out.
        for key in ("translate_unique", "translate_other_cache", "translate_again", "shared_copied",
                    "shared_copy_ms", "shared_waits", "shared_wait_ms", "saved_indexed", "saved_open_ms",
                    "saved_loaded", "saved_load_ms", "saved_stale", "saved_written", "image_blocks",
                    "image_check_ms", "image_killed", "ahead_made", "ahead_ms", "ahead_taken"):
            if key in d:
                m[key] = d[key]
        for key, ms, blocks in (("translate_us", m["translate_ms"], m["translate_blocks"]),
                                ("load_us", m.get("saved_load_ms"), m.get("saved_loaded"))):
            if ms and blocks and blocks >= 20000:
                m[key] = round(1000 * ms / blocks, 1)
    if at_end:
        m["translate_total_ms"] = at_end["translate_ir_ms"] + at_end["translate_emit_ms"]
        # Verify counts cover the whole run, not only the window.
        for key in ("verify_checked", "verify_mismatch", "verify_guest_changed", "verify_ir_differs",
                    "verify_host_differs", "saved_verify_checked", "saved_verify_mismatch"):
            if key in at_end:
                m[key] = at_end[key]
    json.dump(m, open(os.path.join(run, "metrics.json"), "w"), indent=1)
    return m


def alike(runs):
    """(True, False or None for not proven, [reasons]) for [(name, metrics)] in one phone state."""
    why = []
    known = False

    def span(key, unit, limit, share):
        vals = [(m[key], name) for name, m in runs if m.get(key) is not None]
        if len(vals) < len(runs):
            return False
        (lo, lo_name), (hi, hi_name) = min(vals), max(vals)
        if (hi - lo) / hi > limit if share else hi - lo > limit:
            why.append(f"{key} {lo:g}{unit} ({lo_name}) against {hi:g}{unit} ({hi_name}), limit "
                       + (f"{limit:.0%}" if share else f"{limit:g}{unit}"))
        return True

    if not span("battery_c", " C", TEMP_LIMIT + 1e-6, False):
        why.append("a run without a start temperature")
        return None, why
    for key, unit in (("cpu_cap_pct", " %"), ("cpu_mhz", " MHz")):
        known |= span(key, unit, SPEED_LIMIT, True)
    if not known or None not in (builds := {m.get("build") for _, m in runs}) and len(builds) == 1:
        for key in ("translate_us", "load_us"):
            known |= span(key, " us", SPEED_LIMIT, True)
    if why:
        return False, why
    return (True, []) if known else (None, ["the runs have no speed in common (CPU clock, time per block)"])


def compare(a, b, anyway):
    """Prints B against A. Returns the exit status: 0, or 3 when the runs are not alike."""
    sets = []
    for path in (a.rstrip("/"), b.rstrip("/")):
        folders = sorted(glob.glob(os.path.join(path, "run-*"))) or [path]
        name = os.path.basename(path)
        sets.append((name, [(f"{name}/{os.path.basename(f)}" if f != path else name, metrics(f)) for f in folders]))
    runs = sets[0][1] + sets[1][1]
    same, why = alike(runs)
    if len({m["package"] for _, m in runs}) > 1:
        same, why = False, ["different games"]
    for name, m in runs:
        print(f"{name}: " + ", ".join(f"{c} {fmt(m.get(c))}" for c in STATE + ["first_frame_ms"]))
    if not same:
        print(f"DO NOT COMPARE, {'not proven alike' if same is None else 'not the same phone state'}: " + "; ".join(why))
        if not anyway:
            return 3
    mark = "" if same else "   NOT LIKE FOR LIKE"
    for c in ("first_frame_ms", "frame600_ms", "resume_ms", "translate_ms", "shared_copy_ms", "saved_load_ms", "code_ms"):
        va, vb = ([m[c] for _, m in s if m.get(c)] for _, s in sets)
        if va and vb:
            x, y = statistics.median(va), statistics.median(vb)
            print(f"{c}: {fmt(x)} -> {fmt(y)}, {x / y:.2f}x{mark}")
    return 0 if same else 3


STATE = ["battery_c", "thermal", "cpu_mhz", "cpu_cap_pct", "translate_us", "load_us"]
COLUMNS = STATE + ["first_frame_ms", "frame600_ms", "activity_window_ms", "resume_ms", "resume_kept", "fps",
           "fps_playing", "low1_fps", "panel_hz",
           "code_ms", "saved_unpack_ms", "image_asked", "image_read_kb", "image_read_ms", "image_make_ms",
           "faults_minor", "faults_major",
           "over_33ms", "over_100ms", "translate_ms", "translate_blocks", "translate_code_kb",
           "translate_total_ms", "translate_unique", "translate_other_cache", "translate_again",
           "shared_copied", "shared_copy_ms", "shared_waits", "shared_wait_ms", "verify_checked",
           "verify_mismatch", "verify_guest_changed", "verify_ir_differs", "verify_host_differs", "saved_indexed",
           "saved_open_ms", "saved_loaded", "saved_load_ms", "saved_stale", "saved_written", "image_blocks",
           "image_check_ms", "image_killed", "ahead_made", "ahead_ms", "ahead_taken", "saved_verify_checked", "saved_verify_mismatch", "shader_ms",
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
    args = sys.argv[1:]
    if args[:1] == ["--compare"]:
        anyway = "--anyway" in args
        paths = [a for a in args[1:] if a != "--anyway"]
        if len(paths) != 2:
            sys.exit("usage: launchbench_report.py --compare <A> <B> [--anyway]")
        sys.exit(compare(*paths, anyway))
    if len(args) != 1:
        sys.exit("usage: launchbench_report.py <result folder | run folder> | --compare <A> <B> [--anyway]")
    target = args[0].rstrip("/")
    runs = sorted(glob.glob(os.path.join(target, "run-*")), key=lambda p: int(p.rsplit("-", 1)[1]))
    if not runs:
        runs, target = [target], os.path.dirname(target)
    results = [(os.path.basename(r), metrics(r)) for r in runs]
    med = {}
    for c in COLUMNS:
        vals = [m[c] for _, m in results if m.get(c) is not None]
        med[c] = statistics.median(vals) if vals else None
    same, why = alike(results) if len(results) > 1 else (True, [])
    if same is False:
        # A middle value of cool and warm runs is the time of neither.
        med.update(first_frame_ms=None, frame600_ms=None)
    head = results[0][1]
    lines = [f"# Launch bench: {head['package']} ({head['mode']}), {len(results)} run(s), window = {WINDOW} s from frame 600", "",
             "| run | " + " | ".join(COLUMNS) + " |", "|---|" + "---|" * len(COLUMNS)]
    for name, m in results:
        lines.append(f"| {name} | " + " | ".join(fmt(m.get(c)) for c in COLUMNS) + " |")
    lines.append("| **median** | " + " | ".join(fmt(med[c]) for c in COLUMNS) + " |")
    lines += ["", "Column meanings: tools/bench/launchbench_report.py (top comment).", ""]
    if same is False:
        lines += ["**DIFFERENT PHONE STATES, no median start time:** " + "; ".join(why) + ".", ""]
    elif same is None:
        lines += ["**Not proven that the phone was in one state:** " + "; ".join(why) + ".", ""]
    for name, m in results:
        for i, r in enumerate(m.get("resume_all", []), 1):
            lines.append(f"- {name} resume {i}: " + (f"{r['ms']:.0f} ms" if r["ms"] is not None else "no new frame")
                         + ("" if r["kept"] else ", the game had to START AGAIN (not in the median)"))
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

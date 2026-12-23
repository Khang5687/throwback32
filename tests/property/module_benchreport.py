#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""launchbench_report.py on made-up runs. One launch is made from true times; the phone's zone, this
computer's zone, SurfaceFlinger's clock, the way the logs are split and the lines around it are then chosen
at random, and the report must say the true times whatever they are."""

import datetime as dt
import json
import os
import sys
import tempfile
import time

import module_common as prop

sys.path.insert(0, os.path.join(prop.ROOT, "tools/bench"))
import launchbench_report as report  # noqa: E402

MS = 1_000_000
report.WINDOW = 12  # seconds; 150 in a real run, the rules are the same


# Where the time goes that code takes to get ready, beside the translation timers, and what is
# only counted. A build logs those it knows.
PARTS = ("shared_copy_ms", "saved_open_ms", "image_check_ms", "saved_unpack_ms", "image_read_ms", "image_make_ms",
         "ahead_ms", "image_asked", "image_read_kb", "faults_minor", "faults_major")


def no_graph(*_):
    raise ImportError("no graph in a test")


report.frametimes.draw = no_graph


class Run:
    """What truly happened. Every time is in ms after the launch."""

    def __init__(self, random, swaps=True):
        self.random = random
        self.swaps = swaps  # the runtime logged the game's frames
        self.mode = random.choice(["container", "module"]) if swaps else "container"
        self.epoch = random.randrange(1_600_000_000_000, 1_900_000_000_000)
        self.first = random.randrange(300, 20_000)
        self.frames = [self.first]
        count = random.choice([300, random.randint(601, 1500)])
        period = random.choice([8, 11, 16, 33])
        while len(self.frames) < count:
            self.frames.append(self.frames[-1] + period * random.choice([1, 1, 1, 2]) + (random.random() < 0.01) * 300)
        self.zone = random.choice([0, 420, -420, 345, 765, -570, 840, -720])  # minutes east
        self.samples = []  # (time, up_ms, first half, second half)
        n = dict.fromkeys(["translate_blocks", "translate_ir_ms", "translate_emit_ms", "compile_ms", "link_ms",
                           "binary_ms", "link_n", "frames_gt100", "saved_loaded", "saved_load_ms"] + list(PARTS), 0)
        self.known = [key for key in PARTS if random.random() < 0.7]  # what this build logs
        for at in range(random.randrange(200, 2200), self.frames[-1] + 4000, 2000):
            for key in n:
                n[key] += random.randrange(50)
            self.samples.append((at, dict(n)))

    # -- what the phone writes

    def stamp(self, at, style="%Y-%m-%d %H:%M:%S"):
        zone = dt.timezone(dt.timedelta(minutes=self.zone))
        when = dt.datetime.fromtimestamp((self.epoch + at) // 1000, zone)
        return when.strftime(style) + ".%03d" % ((self.epoch + at) % 1000)

    def lines(self):
        """[(time, text)] of the runtime's log, with lines of an earlier start and other noise."""
        random = self.random
        api = random.choice(["eglSwapBuffers", "vkQueuePresentKHR"])
        out = [(-9000, "gfx: first %s" % api), (-3000, "gfx: %s 600" % api),
               (-2000, "bench: up_ms=77 translate_blocks=9 translate_ir_ms=9")]
        if self.swaps:
            out.append((self.first, "gfx: first %s ctx=0x1" % api))
            out += [(self.frames[i - 1], "gfx: %s %d" % (api, i)) for i in range(60, len(self.frames) + 1, 60)]
        for at, n in self.samples:
            out.append((at, "bench: up_ms=%d translate_blocks=%d translate_ir_ms=%d translate_emit_ms=%d "
                            "translate_code_kb=5 cache_clears=0 compile_n=1 compile_ms=%d link_n=%d link_ms=%d binary_n=0 "
                            "binary_ms=%d frames_gt100=%d" % (at, *(n[k] for k in (
                                "translate_blocks", "translate_ir_ms", "translate_emit_ms", "compile_ms", "link_n",
                                "link_ms", "binary_ms", "frames_gt100")))))
            out.append((at, "bench: up_ms=%d saved_loaded=%d saved_load_ms=%d" % (at, n["saved_loaded"], n["saved_load_ms"])))
            out.append((at, "bench: up_ms=%d " % at + " ".join("%s=%d" % (key, n[key]) for key in self.known)))
        for _ in range(random.randrange(20)):
            out.append((random.randrange(-10_000, 30_000), random.choice([
                "gfx: eglSwapBuffers failed 600 times", "jni: FindClass gfx", "x" * 1000, ""])))
        return sorted(out, key=lambda line: line[0])

    def write(self, folder, lines=None, with_zone=True):
        random = self.random
        lines = self.lines() if lines is None else lines
        meta = {"mode": self.mode, "package": "com.game", "seconds": 60, "t0": self.stamp(0), "am_start_total_ms": 251}
        if with_zone:
            meta["utc_offset"] = "%s%02d%02d" % ("-" if self.zone < 0 else "+", *divmod(abs(self.zone), 60))
        with open(os.path.join(folder, "run.json"), "w") as f:
            json.dump(meta, f)
        if self.mode == "module":
            with open(os.path.join(folder, "logcat.txt"), "w") as f:
                f.write("--------- beginning of main\n")
                f.writelines("%s  4711  4712 I Armbat  : %s\n" % (self.stamp(at, "%m-%d %H:%M:%S"), text)
                             for at, text in lines)
        else:
            os.mkdir(os.path.join(folder, "app-logs"))
            cuts = sorted(random.randrange(len(lines) + 1) for _ in range(random.randrange(4)))
            parts = [lines[a:b] for a, b in zip([0] + cuts, cuts + [len(lines)])]
            for i, part in enumerate(reversed(parts)):  # the newest one has no number
                with open(os.path.join(folder, "app-logs", "current.%d.log" % i if i else "current.log"), "w") as f:
                    f.write("======== armbat 0.7 pid=4711 ========\n")
                    f.writelines("%s I/Armbat   tid=4712 %s\n" % (self.stamp(at), text) for at, text in part)
        # SurfaceFlinger's own clock: ns since some boot. The first poll comes right at a frame, so the two
        # clocks are tied exactly and the report has no excuse to be a frame off.
        boot = random.randrange(10 ** 9, 10 ** 15)
        with open(os.path.join(folder, "frames.raw"), "w") as f:
            now = self.frames[random.randrange(1, 40)]
            while True:
                seen = [t for t in self.frames if t <= now][-127:]
                f.write("# poll %d\n16666666\n" % (self.epoch + now))
                f.writelines("%d\t%d\t%d\n" % (boot + t * MS - 5, boot + t * MS, boot + t * MS) for t in seen)
                if now >= self.frames[-1]:
                    break
                now += random.randrange(550, 750)

    # -- what the report must say

    def truth(self):
        ends = len(self.frames) >= 600
        start = self.frames[599] if ends else self.first
        shown = [(b, b - a) for a, b in zip(self.frames, self.frames[1:]) if start <= b <= start + report.WINDOW * 1000]
        out = {"first_frame_ms": self.first, "frame600_ms": self.frames[599] if ends else None,
               "activity_window_ms": 251, "frames": len(shown),
               "over_33ms": len([ms for _, ms in shown if ms > 33.4]),
               "over_100ms": len([ms for _, ms in shown if ms > 100]),
               "fps": 1000 * len(shown) / sum(ms for _, ms in shown)}
        last = self.samples[-1][1]
        out["translate_total_ms"] = last["translate_ir_ms"] + last["translate_emit_ms"]
        inside = [n for at, n in self.samples if at <= start + report.WINDOW * 1000]
        if inside:
            n = inside[-1]
            out.update(translate_ms=n["translate_ir_ms"] + n["translate_emit_ms"], translate_blocks=n["translate_blocks"],
                       shader_ms=n["compile_ms"] + n["link_ms"] + n["binary_ms"], app_over_100ms=n["frames_gt100"],
                       saved_loaded=n["saved_loaded"], saved_load_ms=n["saved_load_ms"],
                       code_ms=n["translate_ir_ms"] + n["translate_emit_ms"] + sum(
                           n[key] for key in self.known if key.endswith("_ms")),
                       **{key: n[key] for key in self.known if key != "ahead_ms"})
        return out

    def differs(self, got, keys=None):
        for key, value in self.truth().items():
            if keys and key not in keys:
                continue
            have = got.get(key)
            # A frame right on an edge of the window may fall on either side.
            edge = 1 if key in ("frames", "over_33ms", "over_100ms") else 0
            if key == "fps" and got.get("frames") != self.truth()["frames"]:
                continue
            if (have is None) != (value is None) or value is not None and abs(have - value) > edge + 0.01:
                return "%s is %s, truly %s; %s, phone time %s, zone %+d min" % (
                    key, have, value, self.mode, self.stamp(0), self.zone)


def measured(run, random, lines=None, with_zone=True):
    """The report's numbers for the run, on a computer in some other zone."""
    zone = random.choice([0, 420, -300, 330, 840, -660]) if with_zone else run.zone
    os.environ["TZ"] = "<XXX>%s%d:%02d" % ("-" if zone > 0 else "+", *divmod(abs(zone), 60))
    time.tzset()
    with tempfile.TemporaryDirectory(prefix="tb32-bench-") as folder:
        run.write(folder, lines, with_zone)
        return report.metrics(folder)


def mid_year(run):
    """The same run away from New Year, where the module's log has no year to go by."""
    while run.stamp(-20_000)[:4] != run.stamp(120_000)[:4]:
        run.epoch += 86_400_000
    return run


def any_zone(random):
    # A rented phone in another zone: the frames landed hours from the launch, and none was in the window.
    run = mid_year(Run(random))
    return run.differs(measured(run, random))


def old_run(random):
    # A run from before utc_offset was noted: read on a computer in the phone's zone, as then.
    run = mid_year(Run(random))
    return run.differs(measured(run, random, with_zone=False))


def no_swap_lines(random):
    # A game that swaps in the Java framework: SurfaceFlinger's frames stand in, on the launch's clock.
    run = mid_year(Run(random, swaps=False))
    return run.differs(measured(run, random))


def new_year(random):
    # The module's log lines carry no year.
    run = Run(random)
    year = random.randint(2024, 2030)
    midnight = dt.datetime(year, 1, 1, tzinfo=dt.timezone(dt.timedelta(minutes=run.zone)))
    run.epoch = int(midnight.timestamp()) * 1000 - random.randrange(25_000)
    return run.differs(measured(run, random))


def cut_sample(random):
    # One half of a counter sample is not in the log: the report is short of numbers, not dead.
    run = mid_year(Run(random))
    lines = run.lines()
    bench = [i for i, (at, text) in enumerate(lines) if text.startswith("bench:") and at >= 0]
    lost = random.choice([bench[-2:-1], bench[-1:], [random.choice(bench)], [i for i in bench if "saved_" not in lines[i][1]]])
    kept = [line for i, line in enumerate(lines) if i not in lost]
    try:
        got = measured(run, random, kept)
    except KeyError as e:
        return "no report at all, KeyError %s: %s lost of %d lines" % (e, [lines[i][1][:40] for i in lost][:2], len(lines))
    return run.differs(got, ["first_frame_ms", "frame600_ms", "frames", "fps", "over_33ms", "over_100ms"])


def pairs_alike(random):
    # Two runs of a phone in different states were compared and a slow phone read as a slow build.
    runs = []
    for i in range(random.randint(2, 5)):
        m = {}
        if random.random() < 0.95:
            m["battery_c"] = 30 + random.randrange(14) / 10
        for key, base in (("cpu_cap_pct", 90), ("cpu_mhz", 3500), ("translate_us", 20), ("load_us", 5)):
            if random.random() < 0.9:
                m[key] = base * random.choice([1, 1, 1, 0.95, random.uniform(0.85, 1.1)])
        if random.random() < 0.9:
            m["build"] = random.choice(["A", "A", "A", "B"])
        runs.append(("run-%d" % i, m))
    got = report.alike(runs)[0]
    shuffled = random.sample(runs, len(runs))
    if report.alike(shuffled)[0] != got:
        return "the order of the runs changed the answer: %s" % runs
    ms = [m for _, m in runs]
    speeds = ["cpu_cap_pct", "cpu_mhz"]
    known = [k for k in speeds if all(k in m for m in ms)]
    one_build = all("build" in m for m in ms) and len({m["build"] for m in ms}) == 1
    # Block times tell phones apart on one build only, or when there is nothing else to go by.
    if one_build or not known:
        known += [k for k in ("translate_us", "load_us") if all(k in m for m in ms)]
    if not all("battery_c" in m for m in ms) or not known:
        want = None
    else:
        want = all(abs(a["battery_c"] - b["battery_c"]) < 1.00001 for a in ms for b in ms) and \
            all(a[k] - b[k] <= 0.1 * a[k] for a in ms for b in ms for k in known)
    if got is not want and not (want is None and got is False):
        return "alike says %s, pair by pair it is %s: %s" % (got, want, ms)


def clock_speed(random):
    # The clock the fastest cores reached for 5% of the launch, from the kernel's time-in-state counters.
    steps = sorted(random.sample(range(300, 4600), random.randint(2, 6)))
    spent = [random.choice([0, 1, random.randrange(40)]) for _ in steps]
    start = [random.randrange(10 ** 6) for _ in steps]
    with tempfile.TemporaryDirectory(prefix="tb32-bench-") as folder:
        with open(os.path.join(folder, "state.txt"), "w") as f:
            for name, add in (("start", 0), ("launched", 1)):
                f.write("# state %s\nThermal Status: 0\n  temperature: 312\ncap policy0 2000000 2000000\n"
                        "cap policy6 %d %d\n" % (name, steps[-1] * 1000, steps[-1] * 1000 + 5_000_000))
                rows = ["tis policy6 %d %d\n" % (khz * 1000, s + add * n) for khz, s, n in zip(steps, start, spent)]
                rows += ["tis policy0 9999000 %d\n" % (add * 500)]
                f.writelines(random.sample(rows, len(rows)))
        got = report.phone_state(folder).get("cpu_mhz")
    ticks = sorted((mhz for mhz, n in zip(steps, spent) for _ in range(n)), reverse=True)
    want = next((mhz for i, mhz in enumerate(ticks, 1) if i * 20 >= len(ticks)), None)
    if got != want:
        return "%s MHz, tick by tick %s: %s" % (got, want, list(zip(steps, spent)))


prop.check("bench report, any zone and clock", 150, any_zone)
prop.check("bench report, a run without a zone", 60, old_run)
prop.check("bench report, a game without swap lines", 60, no_swap_lines)
prop.check("bench report, a run over New Year", 60, new_year)
prop.check("bench report, half a counter sample", 100, cut_sample)
prop.check("runs alike, pair by pair", 2000, pairs_alike)
prop.check("CPU clock, tick by tick", 500, clock_speed)
prop.finish()

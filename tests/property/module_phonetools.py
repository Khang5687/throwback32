#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""The phone tools (tap.sh, soak.sh, app-sweep.sh, launchbench.sh) against made-up phones: a fake adb answers
from files. Parts of the long scripts are cut out by name and run by themselves in bash."""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from xml.sax.saxutils import quoteattr

import module_common as prop

TOOLS = os.path.join(prop.ROOT, "tools/phone")
ADB = """#!/bin/sh
# The phone: answers from the files beside this, writes down what was typed.
cd "${0%/*}" || exit 1
case "$*" in
  *"dumpsys activity activities"*) cat activities ;;
  *"dumpsys window displays"*) cat displays ;;
  *"dumpsys window"*) cat window ;;
  *"wm size"*) cat size ;;
  *"exec-out cat"*) cat ui.xml ;;
  *"shell input "*) echo "${*#*shell }" >> typed ;;
esac
"""
PACKAGES = ["dev.armbat.debug", "dev.armbat.debug.x1", "dev.throwback32"]
OTHER_FOCUS = ["mCurrentFocus=null", "mCurrentFocus=Window{12ab u0 com.other/com.other.Main}"]
COVERS = ["mCurrentFocus=Window{7 u0 NotificationShade}", "mCurrentFocus=Window{7 u0 StatusBar}",
          "mCurrentFocus=Window{7 u0 Keyguard}"]


def text_of(name):
    with open(os.path.join(TOOLS, name), encoding="utf-8") as f:
        return f.read()


def functions(script, *names):
    """The text of these functions of a script."""
    text = text_of(script)
    out = []
    for name in names:
        found = re.search(r"^%s\(\) \{(?:.*\}\n|\n[\s\S]*?^\}\n)" % name, text, re.M)
        assert found, "%s has no %s" % (script, name)
        out.append(found.group(0))
    return "".join(out)


def piece(script, first, last):
    """The lines of a script from the one that starts with first to the next one that ends with last."""
    found = re.search(r"^ *%s[\s\S]*?%s$" % (re.escape(first), re.escape(last)), text_of(script), re.M)
    assert found, "%s has no %s" % (script, first)
    return found.group(0) + "\n"


class Phone:
    def __init__(self, random):
        self.random = random
        self.folder = tempfile.mkdtemp(prefix="tb32-phone-")
        self.package = random.choice(PACKAGES)
        self.write("adb", ADB)
        os.chmod(self.path("adb"), 0o755)

    def path(self, name):
        return os.path.join(self.folder, name)

    def write(self, name, text):
        with open(self.path(name), "w", encoding="utf-8", newline="") as f:
            f.write(text)

    def read(self, name):
        try:
            with open(self.path(name), encoding="utf-8") as f:
                return f.read()
        except OSError:
            return ""

    def bash(self, script, *args, **env):
        """(exit status, output) of bash code with the phone's folder as $OUT."""
        done = subprocess.run(["bash", "-c", script, "bash", *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              env=dict(os.environ, OUT=self.folder, PKG=self.package, **env))
        return done.returncode, done.stdout.decode(errors="replace")

    def tap(self, *args):
        done = subprocess.run(["bash", os.path.join(TOOLS, "tap.sh"), *args], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, env=dict(os.environ, SERIAL="x", APP_PKG=self.package,
                                                               PATH=self.folder + ":" + os.environ["PATH"]))
        return done.returncode, self.read("typed").splitlines()

    def screen(self, ours=True, cover=False):
        """What dumpsys says is in front. A phone has several displays, each with its own focus line."""
        random = self.random
        top = self.package if ours else random.choice(["com.other", "com.android.launcher3"])
        self.write("activities", "  topResumedActivity=ActivityRecord{1f u0 %s/dev.armbat.GuestActivity t12}\r\n"
                                 "  mResumedActivity: ActivityRecord{2 u0 com.other/.Main t9}\r\n" % top)
        lines = [random.choice(OTHER_FOCUS) for _ in range(random.randrange(3))]
        lines.append("mCurrentFocus=Window{9 u0 %s/dev.armbat.GuestActivity}" % top)
        if cover:
            lines.append(random.choice(COVERS))
        random.shuffle(lines)
        self.write("window", "WINDOW MANAGER\r\n" + "".join("  %s\r\n" % line for line in lines))
        self.width, self.height = random.choice([(1440, 3168), (1080, 2400)])
        self.write("size", "Physical size: 9x9\r\nOverride size: %dx%d\r\n" % (self.width, self.height))
        turned = random.randrange(4)
        self.write("displays", "  mCurrentRotation=ROTATION_%d\r\n" % (90 * turned))
        if turned % 2:
            self.width, self.height = self.height, self.width


def phone(body):
    def run(random):
        p = Phone(random)
        try:
            why = body(random, p)
            return why and "%s; %s" % (why, p.package)
        finally:
            shutil.rmtree(p.folder)
    return run


def focus(random, p):
    # The first display's line read null, and no tap went in; a shade on any display must still stop it.
    ours, cover = random.random() < 0.8, random.random() < 0.4
    p.screen(ours, cover)
    fx, fy = random.randrange(10001) / 10000, random.randrange(10001) / 10000
    status, typed = p.tap("screen", "%.4f" % fx, "%.4f" % fy)
    clear = ours and not cover
    if (status, len(typed)) != ((0, 1) if clear else (2, 0)):
        return "exit status %d, typed %s; %s" % (status, typed, p.read("window").split("\r\n")[1:-1])
    if clear:
        x, y = map(int, typed[0].split()[2:])
        if abs(x - fx * p.width) > 1 or abs(y - fy * p.height) > 1:
            return "%.4f %.4f of %dx%d became %d %d" % (fx, fy, p.width, p.height, x, y)
    for script in ("soak.sh", "app-sweep.sh"):
        code = functions(script, "in_front") + 'A() { "$OUT/adb" "$@"; }; in_front'
        if (p.bash(code)[0] == 0) != clear:
            return "%s in_front is wrong; %s" % (script, p.read("window").split("\r\n")[1:-1])


def label_taps(random, p, words):
    p.screen()
    nodes, want = [], random.choice(words)
    for i in range(random.randrange(1, 9)):
        x, y = random.randrange(900), random.randrange(2000)
        texts = [random.choice(words + ["", ""]) for _ in range(2)]
        package = p.package if random.random() < 0.8 else "com.android.systemui"
        nodes.append('<node index="%d" text=%s resource-id="" package=%s content-desc=%s bounds="[%d,%d][%d,%d]" />' % (
            i, quoteattr(texts[0], {'"': "&quot;"}), quoteattr(package), quoteattr(texts[1], {'"': "&quot;"}),
            x, y, x + random.randrange(1, 300), y + random.randrange(1, 300)))
    p.write("ui.xml", "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?><hierarchy rotation=\"0\">%s</hierarchy>"
            % "".join(nodes))
    # The rule read with a real XML reader: the first view of ours with this label, else the first that has it in it.
    ours = [n for n in ET.fromstring(p.read("ui.xml")).iter("node") if n.get("package") == p.package]
    low = want.lower()
    labels = [(n, [n.get("text").lower(), n.get("content-desc").lower()]) for n in ours]
    hit = [n for n, texts in labels if low in texts] or [n for n, texts in labels if any(low in t for t in texts)]
    status, typed = p.tap("text", random.choice([want, want.upper()]))
    if not hit:
        return None if (status, typed) == (3, []) else "%r is on no view of ours, typed %s" % (want, typed)
    x1, y1, x2, y2 = map(int, re.findall(r"\d+", hit[0].get("bounds")))
    if typed != ["input tap %d %d" % ((x1 + x2) // 2, (y1 + y2) // 2)]:
        return "%r is at %s, typed %s (exit status %d)" % (want, hit[0].get("bounds"), typed, status)


def plain_labels(random, p):
    return label_taps(random, p, ["Play", "Play now", "OK", "Skip", "No, thanks", "Level 1", "it's ok"])


def escaped_labels(random, p):
    # uiautomator writes "Terms &amp; privacy"; the label was looked for as it reads on the screen.
    return label_taps(random, p, ["Terms & privacy", "Save & exit", "Play", 'The "best"', "A < B", "Next >"])


def threadtime(pid, level, tag, text):
    return "12-22 10:00:00.123 %5d %5d %s %-8s: %s" % (pid, pid, level, tag, text)


def app_log(random, name, pid, dies):
    """logcat of one process: its chatter, and when it dies its last words and crash_dump's tombstone."""
    lines = [threadtime(900, "I", "ActivityManager", "Start proc %d:%s/u0a321 for activity" % (pid, name)),
             threadtime(pid, "I", "Armbat", "signals: SIGSEGV handler at 0x7f00"),
             threadtime(pid, "W", "Gfx", "java.lang.Exception at backtrace helper" if name.startswith("com.") else "hello")]
    if not dies:
        return lines, []
    dump = pid + 5
    crash = [threadtime(dump, "F", "DEBUG", "*** *** ***"),
             threadtime(dump, "F", "DEBUG", "pid: %d, tid: %d, name: main  >>> %s <<<" % (pid, pid + 1, name)),
             threadtime(dump, "F", "DEBUG", "signal 11 (SIGSEGV), code 1"),
             threadtime(dump, "F", "DEBUG", "Abort message: 'x'"),
             threadtime(dump, "F", "DEBUG", "backtrace:")]
    return lines + crash, [line for line in crash if re.search(r"SIGSEGV|Abort message|backtrace", line)]


def backtrace_library(pid):
    return threadtime(pid, "D", "nativeloader", "Load /data/app/lib/arm/libfbandroid_native_backtrace_backtrace.so: ok")


def soak_log(random, p):
    """(lines, those that tell of our crashes)."""
    lines, ours = [], []
    for i in range(random.randrange(1, 6)):
        mine = random.random() < 0.5
        name = p.package + random.choice(["", ":guest"]) if mine else random.choice(["com.brave.browser", "com.other:x"])
        some, crash = app_log(random, name, 1000 + 20 * i, random.random() < 0.6)
        lines += some
        ours += crash if mine else []
    return lines, ours


def scan(p, lines, cuts):
    """soak.sh's crash_scan over the log as it grows to each of these lengths."""
    head = piece("soak.sh", "LC=$OUT/logcat.txt", "CR_NEW=0; CR_FAULTS=0")
    code = head + functions("soak.sh", "crash_scan") + \
        'for n in "$@"; do head -n "$n" "$OUT/all" > "$LC"; crash_scan; done; touch "$OUT/crash.txt"'
    p.write("all", "".join(line + "\n" for line in lines))
    p.bash(code, *map(str, cuts))
    return p.read("crash.txt").splitlines()


def own_crashes(random, p):
    # Another app's tombstone was read as a crash of ours.
    lines, ours = soak_log(random, p)
    got = scan(p, lines, [len(lines)])
    if got != ours:
        return "%d crash lines, truly %d; wrong: %s" % (len(got), len(ours), sorted(set(got) ^ set(ours))[:2])


def own_crashes_in_looks(random, p):
    # The soak looks every half minute, and a look can fall in the middle of a tombstone.
    lines, ours = soak_log(random, p)
    cuts = sorted(random.randrange(len(lines)) for _ in range(random.randrange(1, 6))) + [len(lines)]
    got = scan(p, lines, cuts)
    if got != ours:
        wrong = sorted(set(got) ^ set(ours))
        return "looks after %s of %d lines: %d crash lines, truly %d; first wrong: %r" % (
            cuts, len(lines), len(got), len(ours), wrong[0] if wrong else "")


def own_library(random, p):
    # Facebook's apps load a library with "backtrace" in its name; the sweep knew, the soak did not.
    lines, ours = soak_log(random, p)
    for _ in range(random.randrange(1, 4)):
        lines.append(backtrace_library(random.choice([1000 + 20 * i for i in range(5)])))
    got = scan(p, lines, [len(lines)])
    if got != ours:
        return "%d crash lines, truly %d; wrong: %s" % (len(got), len(ours), sorted(set(got) ^ set(ours))[:2])


def sweep_row(p, lines, pids):
    """app-sweep.sh's crash count and ANR answer for a logcat."""
    code = piece("app-sweep.sh", 'pids="$pids $(sed', "tr '\\n' ' ')\"") + \
        re.search(r"^ *awk [^\n]*'\n +\{ ours[\s\S]*?> \"\$OUT/crash.txt\"\n", text_of("app-sweep.sh"), re.M).group(0) + \
        piece("app-sweep.sh", "anr=no;", "anr=yes") + 'echo "$(wc -l < "$OUT/crash.txt") $anr"'
    p.write("logcat.txt", "".join(line + "\n" for line in lines))
    status, out = p.bash("pids=%s\n" % pids + code)
    count, anr = out.split()
    return int(count) > 0, anr == "yes"


def sweep_truth(random, p):
    main = random.random() < 0.5
    lines, _ = app_log(random, p.package, 3000, False)
    lines += [backtrace_library(3000)] if random.random() < 0.5 else []
    crashed = anr = False
    if main:
        crashed = random.random() < 0.5
        lines += [threadtime(3000, "F", "libc", "Fatal signal 6 (SIGABRT)")] if crashed else []
    else:
        some, crash = app_log(random, p.package + ":guest", 3100, random.random() < 0.5)
        lines += some
        crashed = bool(crash)
    if random.random() < 0.3:
        lines.append(threadtime(900, "E", "ActivityManager", "ANR in %s (%s/dev.armbat.GuestActivity)" % (p.package, p.package)))
        anr = crashed = True
    if random.random() < 0.5:
        lines += app_log(random, "com.brave.browser", 3200, not crashed)[0]
    return lines, crashed, anr


def sweep_crashes(random, p):
    # A word like "backtrace" in another app's line was a crash; the default build.
    p.package = "dev.armbat.debug"
    lines, crashed, anr = sweep_truth(random, p)
    got = sweep_row(p, lines, "3000")
    if got != (crashed, anr):
        return "crash, ANR: %s, truly %s" % (got, (crashed, anr))


def sweep_any_build(random, p):
    # APP_PKG picks the build that is swept; its crashes were looked for under the default build's name.
    lines, crashed, anr = sweep_truth(random, p)
    got = sweep_row(p, lines, "3000")
    if got != (crashed, anr):
        return "crash, ANR: %s, truly %s" % (got, (crashed, anr))


def swap_lines(random, fps, slow_start):
    """The app's log of a game that draws steadily once it has loaded."""
    api = random.choice(["eglSwapBuffers", "vkQueuePresentKHR"])
    t = random.randrange(40_000)
    out = []

    def line(n):
        out.append("2026-12-22 %02d:%02d:%06.3f I/Armbat   tid=77 gfx: %s %d" % (
            t // 3_600_000 % 24, t // 60_000 % 60, t % 60_000 / 1000, api, n))
    for n in (1, 2, 3):
        line(n)
        t += slow_start
    for n in range(60, random.randrange(300, 4000), 60):
        line(n)
        t += round(60_000 / fps)
    return out


def steady_fps(random, p):
    # Frames 2 and 3 are seconds apart while a game loads, and were in the average.
    fps = random.choice([20, 30, 45, 60, 90, 120])
    lines = swap_lines(random, fps, random.choice([10, 900, 20_000]))
    p.write("own", "".join(line + "\n" for line in lines))
    code = 'own=$(cat "$OUT/own")\n' + piece("app-sweep.sh", "fps=$(printf", "w[int(c[b]/2)+1]}')") + 'echo "$fps"'
    out = p.bash(code)[1].split()
    if len(out) != 2 or any(abs(float(v) - fps) > 0.02 * fps for v in out):
        return "%d fps read as %s; %s" % (fps, out, lines[:5])
    p.write("swaps.txt", "".join(line + "\n" for line in lines[3:]))
    code = "SWAPS=$OUT/swaps.txt\n" + functions("soak.sh", "window_fps") + 'window_fps "2026-12-22 00" "2026-12-23"'
    out = p.bash(code)[1].split()
    if not out or abs(float(out[0]) - fps) > 0.02 * fps:
        return "%d fps read as %s by the soak" % (fps, out)


def busiest_layer(random, p):
    # Newer phones list "RequestedLayerState{<name> parentId=.. z=..}" and answer only to the bare name.
    layers, best = [], ""
    for i in range(random.randrange(1, 5)):
        name = "%s[%s/dev.armbat.GuestActivity]%s#%d" % (random.choice(["SurfaceView", "Surface(name=x)"]), p.package,
                                                          random.choice(["(BLAST)", "", "@0"]), i)
        frames = random.choice([0, 1, random.randrange(2, 127)])
        period = random.choice([8_333_333, 16_666_667, 33_333_333])
        p.write("layer%d" % i, "16666666\n" + "".join("%d\t%d\t%d\n" % (t, t, t) for t in range(
            10 ** 12, 10 ** 12 + frames * period, period)) + "0\t0\t0\n" * 2)
        layers.append((name, i))
        if frames > 1:
            best = "%.1f" % max(float(best or 0), 1e9 / period)
    new = random.random() < 0.6
    p.write("list", "Display 0\n" + "".join(
        ("RequestedLayerState{%s parentId=%d relativeParentId=9 z=%d}\n" % (n, i, -i) if new else n + "\n") for n, i in layers))
    cases = "".join("*\"--latency '%s'\"*) cat \"$OUT/layer%d\" ;;\n" % layer for layer in layers)
    code = 'A() { case "$*" in\n*--list*) cat "$OUT/list" ;;\n%sesac; }\n' % cases + functions("soak.sh", "sf_fps") + "sf_fps"
    got = p.bash(code)[1].strip()
    if (got or best) and abs(float(got or 0) - float(best or 0)) > 0.11:
        return "%s fps, the busiest layer has %s; %s" % (got, best, p.read("list").splitlines()[1:])


def owner(random, p):
    # A sweep waited 20 minutes for an owner who never touched the phone: the app had ended by itself.
    tapped = random.random() < 0.2
    front = random.choice(["ours", "home", "opened", "other", "other", "other"])
    process = random.choice(["same", "same", "gone", "new"])
    left = random.random() < 0.6
    starts = ["ActivityTaskManager: START u0 {cmp=%s/dev.armbat.MainActivity} from uid 2000" % p.package]
    if front == "opened":
        starts.append("ActivityTaskManager: START u0 {act=VIEW cmp=com.other/.Web} from uid 10321 (BAL)")
    if tapped:
        starts.append("ActivityTaskManager: START u0 {act=MAIN cmp=com.mail/.Main bnds=[1,2][3,4]} from uid 10044")
    random.shuffle(starts)
    top = {"ours": p.package, "home": "com.android.launcher3"}.get(front, "com.other")
    history = ["    * Hist  #0: ActivityRecord{4 u0 com.other/.Main t7}"]
    if left or front == "ours":
        history.append("    * Hist  #1: ActivityRecord{5 u0 %s/dev.armbat.GuestActivity t8}" % p.package)
    p.write("activities", "\n".join(history + ["  topResumedActivity=ActivityRecord{1f u0 %s/.Main t12}" % top,
                                               "  mLastPausedActivity: ActivityRecord{5 u0 %s/x t8}" % p.package]) + "\n")
    p.write("starts", "\n".join(starts) + "\n")
    code = 'HOME_PKG=com.android.launcher3 OUR_UID=10321\nA() { "$OUT/adb" "$@"; }\n' + \
        functions("app-sweep.sh", "allowed_pkg", "user_start", "owner_busy") + \
        'pkg_uid() { echo 10099; }\nstarts_since() { cat "$OUT/starts"; }\nowner_busy t0 "$1" "$2"'
    status = p.bash(code, "500", {"same": "500", "gone": "", "new": "777"}[process])[0]
    if tapped:
        want = 0
    elif front != "other":
        want = 1
    else:
        want = 0 if process == "same" and left else 2
    if status != want:
        return "owner_busy says %d, not %d: %s in front, process %s, an activity of ours left: %s, icon tapped: %s" % (
            status, want, front, process, left, tapped)


def switches(random, p):
    # adb's own umask made the switch file unreadable for the app, and the switch did nothing.
    names = random.sample(["debug.armbat.sharedcode", "debug.armbat.x_1", "debug.armbat.savedcode"], random.randint(1, 3))
    values = {name: random.choice(["", "0", "verify", "a,b:c"]) for name in names}
    given = " ".join(name + ("=" + value if value else "") for name, value in values.items())
    script, loop = random.choice([("soak.sh", "for s in $SWITCHES; do"), ("launchbench.sh", "for s in ${SWITCHES:-}; do")])
    code = "umask 077; SW=$OUT/logs/switches; LOGS=$OUT/logs; SWITCHED=\ndie() { exit 1; }\n" \
           'A() { shift; bash -c "$*"; }\n' + piece(script, loop, "done")
    status, _ = p.bash(code, SWITCHES=given)
    for name, value in values.items():
        path = p.path("logs/switches/" + name)
        if status or not os.path.exists(path):
            return "%s wrote no switch %s of %r (exit status %d)" % (script, name, given, status)
        if os.stat(path).st_mode & 0o666 != 0o666:
            return "%s left %s with mode %o" % (script, name, os.stat(path).st_mode & 0o777)
        if value and p.read("logs/switches/" + name) != value + "\n":
            return "%s: %s holds %r" % (script, name, p.read("logs/switches/" + name))


def end_screen(random, p):
    # A run counted as alive while the container's own app picker was on the screen.
    app = random.choice(PACKAGES)
    screen = random.choice(["guest", "picker", "launcher", "other", "none"])
    tree = ET.Element("hierarchy")

    def view(parent, package, name, text="", ident=""):
        return ET.SubElement(parent, "node", {"package": package, "class": name, "text": text, "resource-id": ident})

    def noise(parent, package):
        for _ in range(random.randrange(3)):
            parent = view(parent, package, "android.view.View", random.choice(["", "Play", "Level 3"]))

    for _ in range(random.randrange(2) if screen != "none" else 0):
        noise(view(tree, "com.android.systemui", "android.widget.FrameLayout"), "com.android.systemui")
    error = ""
    compose = "androidx.compose.ui.platform.ComposeView"
    if screen in ("guest", "picker"):
        frame = view(view(tree, app, "android.widget.FrameLayout"), app, "android.widget.FrameLayout", "", "android:id/content")
        top = view(frame, app, compose if screen == "picker" else random.choice(
            ["android.widget.FrameLayout", "android.view.SurfaceView"]))
        noise(top, app)
        if screen == "guest" and random.randrange(2):
            view(top, app, compose, "Error 3 of the game itself")  # a guest can be made with Compose too
        elif screen == "picker" and random.randrange(2):
            error = random.choice(["java.lang.IllegalStateException: no", "dlopen failed: x"])
            view(top, app, "android.widget.TextView", error, random.choice(["", "armbat-launch-error"]))
    elif screen in ("launcher", "other"):
        name = {"launcher": "com.android.launcher3", "other": "com.other.browser"}[screen]
        noise(view(tree, name, "android.widget.FrameLayout"), name)
    last = random.randrange(20, 90)
    # An older look and a later note: the last one counts, by its number and not by its name.
    p.write("ui-9.xml", "<hierarchy><node package=%s class='x'/></hierarchy>" % quoteattr("com.android.launcher"))
    p.write("ui-%d.xml" % last, ET.tostring(tree, encoding="unicode"))
    if random.randrange(4) == 0:
        p.write("ui-%d.txt" % (last + 10), "not dumped: another app is in front\n")
        screen, error = "other", ""
    done = subprocess.run([sys.executable, os.path.join(TOOLS, "app_sweep_screen.py"), p.path("."), app],
                          stdout=subprocess.PIPE)
    got = done.stdout.decode().rstrip("\n")
    if got != screen + "\t" + error:
        return "the last screen reads as %r, it is %r with error %r: %s" % (got, screen, error, ET.tostring(tree))


prop.check("a tap needs our app in front, uncovered", 30, phone(focus))
prop.check("tap text finds the label", 30, phone(plain_labels))
prop.check("tap text finds a label with & or quotes", 20, phone(escaped_labels))
prop.check("soak counts our crashes only", 40, phone(own_crashes))
prop.check("soak counts our crashes only, whenever it looks", 60, phone(own_crashes_in_looks))
prop.check("soak: a library named backtrace is no crash", 30, phone(own_library))
prop.check("sweep counts our crashes only", 40, phone(sweep_crashes))
prop.check("sweep counts the crashes of the build it runs", 40, phone(sweep_any_build))
prop.check("a steady game reads as its fps", 40, phone(steady_fps))
prop.check("soak fps is the busiest layer's", 30, phone(busiest_layer))
prop.check("the owner is busy only when he is", 80, phone(owner))
prop.check("the app can read its switch files", 20, phone(switches))
prop.check("the screen a sweep ended on", 80, phone(end_screen))
prop.finish()

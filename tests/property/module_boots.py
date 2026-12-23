#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""The root module's boot scripts over a phone's life: any order of good boots, hangs, panics, power cuts
before any one command, switches and updates leaves the phone working, with the module or with it off.

module/tools/fakeenv-property.sh lives the life on the fake phone of module/tools/fakeenv-test.sh (bubblewrap,
real mounts, BusyBox ash, the real tb32_slot); the rules are judged here. Needs what that test needs."""

import os
import re
import shutil
import subprocess
import tempfile

import module_common as prop

FAKE = os.path.join(prop.ROOT, "module/tools/fakeenv")
WHOLE = ("good", "short", "trial", "passed", "hang", "panic")  # post-fs-data.sh ran to its end


class Sandbox:
    """As fakeenv-test.sh builds it."""

    def __init__(self, folder):
        self.busybox = shutil.which("busybox")
        self.folder = folder
        os.mkdir(self.path("applets"))
        os.mkdir(self.path("slot"))
        source = os.path.join(prop.ROOT, "module/src/launcher/tb32_slot.c")
        for cmd in (["-DTB32_HOST_TEST", source, "-o", self.path("slot/tb32_slot")],
                    [os.path.join(FAKE, "fake_zygote.c"), "-o", self.path("slot/fake_zygote")]):
            subprocess.run(["cc", "-static", "-O1"] + cmd, check=True)
        for applet in subprocess.run([self.busybox, "--list"], stdout=subprocess.PIPE).stdout.decode().split():
            os.symlink("/busybox", self.path("applets/" + applet))

    def path(self, name):
        return os.path.join(self.folder, name)

    def live(self, kind, events):
        """[{live, stock, off, pass, tried, whole}] after each event."""
        cmd = ["bwrap", "--unshare-user", "--unshare-pid", "--uid", "0", "--gid", "0", "--cap-add", "ALL",
               "--die-with-parent", "--ro-bind", self.busybox, "/busybox", "--ro-bind", self.path("applets"), "/applets",
               "--ro-bind", FAKE, "/stubs", "--ro-bind", os.path.join(prop.ROOT, "module"), "/repo/module",
               "--ro-bind", self.path("slot"), "/slot"]
        for name in ("data", "system", "system_ext", "mnt", "fake", "tmp"):
            cmd += ["--tmpfs", "/" + name]
        cmd += ["--proc", "/proc", "--dev", "/dev", "/busybox", "ash", "/repo/module/tools/fakeenv-property.sh", kind]
        done = subprocess.run(cmd + events, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=600)
        out = [{k: v == "1" for k, v in re.findall(r"(\w+)=([01])", line)}
               for line in done.stdout.decode().splitlines() if " live=" in line]
        if len(out) != len(events):
            raise RuntimeError("the fake phone stopped after %d events: %s" % (len(out), done.stderr.decode()[-300:]))
        return out


def cut(random, name, most):
    return "%s:%d:%s" % (name, random.randint(1, most), random.choice(["kept", "lost"]))


def tell(events, states, i):
    return " ".join(events[:i + 1]) + " -> " + " ".join(k for k, v in states[i].items() if v)


def common(events, states):
    """Rules for every phone. A boot with the module off is a stock one, and module.prop is always whole."""
    was_off = False
    for i, (event, s) in enumerate(zip(events, states)):
        if not s["whole"]:
            return "module.prop is broken: " + tell(events, states, i)
        if event in WHOLE and was_off and (s["live"] or not s["stock"]):
            return "the module is off and changed the phone: " + tell(events, states, i)
        if not s["live"] and event in WHOLE and not s["stock"]:
            return "not a live boot, and not a stock one: " + tell(events, states, i)
        was_off = s["off"] and event != "modup"  # an update comes turned on


def oneplus_life(random, kinds):
    """OnePlus: the second boot in a row that does not complete is the last one with the module on."""
    events = [cut(random, "cut", 120) if k == "cut" else cut(random, "late", 60) if k == "late" else k
              for k in random.choices(*zip(*kinds.items()), k=random.randint(4, 9))] + ["on", "good", "on", "good"]
    states = sandbox.live("oneplus", events)
    why = common(events, states)
    if why:
        return why
    hangs = down = 0  # in a row: boots that hung with the module on; those and the ones the power ended
    was_off = False
    for i, (event, s) in enumerate(zip(events, states)):
        if event in WHOLE and not was_off:
            if not s["live"] and not s["off"] and down < 2:  # after two it was stock; a panic took the switch along
                return "the module is on and does nothing: " + tell(events, states, i)
            if s["off"] and down < 2:
                return "turned off after %d bad boots: %s" % (down, tell(events, states, i))
            if s["live"] and hangs >= 2:
                return "live again after %d hangs in a row: %s" % (hangs, tell(events, states, i))
        if event in ("on", "off", "modup"):
            hangs = 0
        elif event in ("good", "short"):
            hangs = down = 0
        elif not was_off:
            down += 1
            # A late cut ends a boot that completed. It may count as a bad one (its mark was lost), but need not.
            hangs = hangs + 1 if s["live"] and event in WHOLE else 0 if s["off"] or event.startswith("late") else hangs
        was_off = s["off"]
    if not states[-1]["live"]:
        return "the module never works again: " + tell(events, states, len(events) - 1)


def oneplus(random):
    return oneplus_life(random, {"good": 3, "hang": 5, "cut": 3, "late": 1, "off": 1, "on": 2, "modup": 1})


def oneplus_panic(random):
    # A panic seconds after the start takes the guard's mark with it when nothing asked for it to be written.
    return oneplus_life(random, {"good": 1, "panic": 6, "on": 1})


def other_life(random):
    # A hang with 32-bit apps on was forgotten when good boots came between, or when the power went while the
    # guard wrote its marks; then the phone hung again and again.
    # The first good boot is the trial, so the bad one after it is a live one; without a good one it is a trial.
    events = random.choice([[], [], ["good", "short", "short", "short", "short"], ["passed"]])
    for _ in range(3 if not events else 2):
        events += ["good"] * random.choice([0, 1, 1, 1, 2])
        events += random.choice([["hang"], ["hang"], ["panic"], ["trial"], ["passed"], ["short"], ["sysup"],
                                 [cut(random, "cut", 235)], [cut(random, "cut", 235)], [cut(random, "late", 90)]])
        events += random.choice([[], [], [], ["on"], ["off"], ["off", "on"], ["toggle"], ["modup"]])
    # Whatever happened, the owner gets it back with the switch.
    events += ["on", "good", "on", "good", "on", "good", "good"]
    states = sandbox.live("other", events)
    why = common(events, states)
    if why:
        return why
    proved = False   # a trial passed on this system with these files, and nothing bad came after
    hung = False     # the last live boot or trial took the phone down, and the owner did nothing since
    shorts = bad = 0
    blame = False    # something since the last good boot can be held against the module
    was_off = False
    for i, (event, s) in enumerate(zip(events, states)):
        if event in WHOLE and s["off"] and not was_off and not blame:
            return "turned off for nothing: " + tell(events, states, i)
        if ":" in event or event in WHOLE:
            if s["live"] and not proved:
                return "32-bit apps on without a passed trial: " + tell(events, states, i)
            if event in WHOLE and hung and not s["off"]:
                return "a live boot or a trial took the phone down and the module is still on: " + tell(events, states, i)
            if s["live"] and shorts >= 3:
                return "live after %d short boots in a row: %s" % (shorts, tell(events, states, i))
            if event in WHOLE and not was_off and not s["off"] and bad >= 2:
                return "the module is still on after %d hangs in a row: %s" % (bad, tell(events, states, i))
            if event == "good" and not was_off and not (s["live"] or s["off"] or s["pass"]):
                return "a good boot and no trial: " + tell(events, states, i)
        if event == "good":
            blame = False
        elif s["live"] and event in ("short", "trial", "passed"):
            blame = blame or shorts >= 2
        elif (event == "passed" or event.startswith("late")) and s["pass"] and not s["live"] and bad == 0:
            pass  # the trial passed: a reboot right after it turned the module off
        else:
            blame = True
        if event in ("sysup", "modup"):
            proved = hung = False
            shorts = 0
        elif event in ("on", "off", "toggle"):
            hung = hung and event == "off"
            shorts = bad = 0
        elif s["off"]:
            proved = proved and was_off
            hung = False
            shorts = bad = 0
        elif s["live"]:
            done = event in ("good", "short", "trial", "passed") or event.startswith("late")
            hung = event in ("hang", "panic") or event.startswith("cut")
            proved = done
            shorts = 0 if event == "good" else shorts + (event in ("short", "trial", "passed"))
            bad = 0 if done else bad + 1
        elif not was_off:
            proved = s["pass"]
            hung = s["tried"]
            bad = 0 if event in ("good", "short", "trial", "passed") else bad + (event in WHOLE)
        was_off = s["off"] and event != "modup"
    if not states[-1]["live"]:
        return "32-bit apps never come back: " + tell(events, states, len(events) - 1)


def after_a_bad_boot(random):
    # The boot after it turns the module off, or is cut while it does: then the next one, and so on.
    # A live boot has told the phone about 32-bit apps from about the 175th command on.
    # The second bad trial in a row finds the manager's line as it has to be, so nothing is saved along with that.
    events = random.choice([["good", "hang"], ["good", "panic"], ["trial"], ["trial", "good", "on", "trial"],
                            ["good", "cut:%d:lost" % random.randint(165, 235)]])
    bad = len(events) - 1
    # What each sync puts on the disk is what a power cut can leave; the module is off from about the 85th command.
    # Two cuts in a row turn it off anyway, so none after a cut live boot.
    for _ in range(0 if "cut" in events[-1] else random.choice([0, 1, 1, 2])):
        events.append(random.choice(["sync:%d" % random.randint(1, 4),
                                     "cut:%d:%s" % (random.randint(76, 125), random.choice(["kept", "lost"]))]))
    events.append("good")
    states = sandbox.live("other", events)
    down = states[bad]["live"] or states[bad]["tried"]
    if down and not (states[-1]["off"] and states[-1]["stock"]):
        return "the module is still on: " + tell(events, states, len(events) - 1)
    return common(events, states)


def toggle_on(random):
    # design.md: after a bad boot `phone/toggle.sh on` gives a new trial at once.
    events = random.choices(["good", "hang", "trial", "short", "panic"], k=random.randint(0, 2))
    events += [random.choice(["trial", "hang", "panic"]), "off", "toggle", "good", "good"]
    states = sandbox.live("other", events)
    if states[-2]["off"] or not states[-2]["pass"] or not states[-1]["live"]:
        return "toggle.sh on, and no trial: " + tell(events, states, len(events) - 2)


folder = tempfile.mkdtemp(prefix="tb32-boots-")
try:
    sandbox = Sandbox(folder)
    # A life takes about 10 s, most of it waiting: a few at once.
    at_once = 8
    prop.check("OnePlus: two bad boots, then off", 6, oneplus, at_once)
    prop.check("OnePlus: a panic loop ends too", 2, oneplus_panic, at_once)
    prop.check("other phones: no way into a boot loop", 10, other_life, at_once)
    prop.check("other phones: a bad boot is the last one", 12, after_a_bad_boot, at_once)
    prop.check("other phones: toggle.sh on gives a new trial", 3, toggle_on, at_once)
finally:
    shutil.rmtree(folder)
prop.finish()

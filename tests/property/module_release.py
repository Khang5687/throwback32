#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""The module's release files, for any version: what bump-update-json.sh writes passes check-update-json.py,
and any one thing wrong stops the release. A bad update.json reaches every installed copy at once."""

import contextlib
import hashlib
import importlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

import module_common as prop

SOURCE = os.path.join(prop.ROOT, "module")
sys.path.insert(0, os.path.join(SOURCE, "tools"))
gate = importlib.import_module("check-update-json")
SHELLS = [["busybox", "sh"], ["dash"]]


def number(random):
    return str(random.choice([0, 1, 2, 9, 10, 20, random.randrange(1000)]))


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write(path, text):
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(text)


def bump(random, version, code, app, path):
    return subprocess.run(random.choice(SHELLS) + [os.path.join(SOURCE, "tools/bump-update-json.sh"), version, code, app, path],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).returncode


def bumped_once():
    """The update.json bump writes, with marks for the version, the code and the app (a shell a case is slow)."""
    folder = tempfile.mkdtemp(prefix="tb32-release-")
    try:
        path = os.path.join(folder, "update.json")
        subprocess.run(["dash", os.path.join(SOURCE, "tools/bump-update-json.sh"), "11.22.33", "445566", "77.88.99", path],
                       stdout=subprocess.DEVNULL, check=True)
        return read(path)
    finally:
        shutil.rmtree(folder)


UPDATE = bumped_once()


def check_gate(module, *args):
    """Exit status and output of the gate over the module folder given."""
    out = io.StringIO()
    old = sys.argv, gate.MODULE
    sys.argv, gate.MODULE = ["check-update-json.py", *args], module
    try:
        with contextlib.redirect_stdout(out):
            status = gate.main()
    except Exception as e:  # python exits 1 on it, so the gate holds
        return 1, repr(e)
    finally:
        sys.argv, gate.MODULE = old
    return status, out.getvalue().strip()


class Release:
    """A module folder and a zip made the way the release steps say."""

    def __init__(self, random, folder):
        self.folder = folder
        self.version = ".".join(number(random) for _ in range(random.randint(1, 4)))
        self.code = str(random.randint(1, 99999))
        self.app = ".".join(number(random) for _ in range(random.randint(1, 4)))
        os.mkdir(os.path.join(folder, "ksu"))
        self.prop = os.path.join(folder, "ksu/module.prop")
        self.update = os.path.join(folder, "update.json")
        self.log = os.path.join(folder, "CHANGELOG.md")
        text = read(os.path.join(SOURCE, "ksu/module.prop"))
        text = re.sub(r"(?m)^version=.*", "version=" + self.version, text)
        write(self.prop, re.sub(r"(?m)^versionCode=.*", "versionCode=" + self.code, text))
        write(self.log, "# changelog\n\n## Unreleased\n\n## %s\n\n- new\n\n## 0.0.0.0.1\n" % self.version)
        write(self.update, UPDATE.replace("11.22.33", self.version).replace("445566", self.code)
              .replace("77.88.99", self.app))
        self.zip = os.path.join(folder, "throwback32-%s.zip" % self.version)
        self.pack(read(self.prop))

    def pack(self, module_prop):
        with zipfile.ZipFile(self.zip, "w") as z:
            if module_prop is not None:
                z.writestr("module.prop", module_prop)
        with open(self.zip, "rb") as f:
            write(self.zip + ".sha256", "%s  %s\n" % (hashlib.sha256(f.read()).hexdigest(), os.path.basename(self.zip)))

    def gate(self):
        return check_gate(self.folder, "--zip", self.zip)


def release(body):
    def run(random):
        folder = tempfile.mkdtemp(prefix="tb32-release-")
        try:
            return body(random, Release(random, folder))
        finally:
            shutil.rmtree(folder)
    return run


def bumped_passes(random, r):
    if bump(random, r.version, r.code, r.app, r.update) != 0:
        return "bump refused %s (%s) app %s" % (r.version, r.code, r.app)
    status, out = r.gate()
    if status != 0:
        return "%s (%s): %s" % (r.version, r.code, out)
    info = json.loads(read(r.update))
    if info["version"] != r.version or info["versionCode"] != int(r.code) or not info["zipUrl"].endswith(
            "/v%s/%s" % (r.app, os.path.basename(r.zip))):
        return "%s (%s) became %s" % (r.version, r.code, info)


def other(random, value):
    """Another value that looks much like this one."""
    return random.choice([value + "0", value + ".0", "1" + value, value.replace(".", "-", 1) + "-", "", value + " x"])


def damage_prop(random, r):
    key = random.choice(["version", "versionCode", "updateJson"])
    text = read(r.prop)
    old = re.search(r"(?m)^%s=(.*)$" % key, text).group(1)
    if random.random() < 0.2:
        write(r.prop, re.sub(r"(?m)^%s=.*\n" % key, "", text))
        return "module.prop without " + key
    new = other(random, old)
    write(r.prop, re.sub(r"(?m)^%s=.*" % key, "%s=%s" % (key, new), text))
    return "module.prop %s=%s" % (key, new)


def damage_update(random, r):
    info = json.loads(read(r.update))
    key = random.choice(sorted(info))
    how = random.randrange(4)
    if how == 0:
        del info[key]
    elif how == 1:
        info[key] = int(r.code) + random.choice([-1, 1, 10]) if key == "versionCode" else other(random, info[key])
    elif how == 2:
        info["zipurl"] = info["zipUrl"]
    else:
        text = read(r.update).rstrip()
        text = text[:random.randrange(len(text))]
        write(r.update, text)
        return "update.json cut to %d bytes" % len(text)
    write(r.update, json.dumps(info))
    return "update.json is %s" % info


def damage_rest(random, r):
    how = random.randrange(6)
    if how == 5 and r.version != gate.OWN_PAGE:
        write(r.update, read(r.update).replace("/download/v%s/" % r.app, "/download/module-v%s/" % r.version))
        return "zipUrl on a module page"
    if how == 0:
        write(r.log, read(r.log).replace("## " + r.version, "## " + random.choice([r.version + "1", "9" + r.version])))
        return "no changelog entry"
    if how == 1:
        r.pack(read(r.prop).replace("versionCode=", "versionCode=7"))
        return "zip of another versionCode"
    if how == 2:
        r.pack(None)
        return "zip without module.prop"
    if how == 3:
        write(r.zip + ".sha256", random.choice(["", "0" * 64 + "  x\n"]))
        return "wrong .sha256 file"
    os.rename(r.zip, r.zip[:-4] + "-1.zip")
    os.rename(r.zip + ".sha256", r.zip[:-4] + "-1.zip.sha256")
    r.zip = r.zip[:-4] + "-1.zip"
    return "zip of another name"


def one_wrong_thing(random, r):
    what = random.choice([damage_prop, damage_update, damage_rest])(random, r)
    status, out = r.gate()
    if status == 0:
        return "%s (%s) passed with: %s" % (r.version, r.code, what)


def empty_files(random, r):
    # Readable, but with nothing in it: every comparison was skipped.
    if random.random() < 0.5:
        text = random.choice(["{}", "{ }\n", "[]", "null", "0", '""', "false"])
        write(r.update, text)
        what = "update.json is " + text
    else:
        text = random.choice(["", "\n", "# throwback32\n", "id\n"])
        r.pack(text)
        what = "the zip's module.prop is %r" % text
    status, out = r.gate()
    if status == 0:
        return "%s (%s) passed with: %s" % (r.version, r.code, what)


def bump_refuses(random):
    # A value bump takes is one the gate takes, and a refused one leaves the old file whole.
    version = "".join(random.choice("0129..-v \n") for _ in range(random.randint(0, 5)))
    code = "".join(random.choice("00129.-x") for _ in range(random.randint(0, 4)))
    app = "".join(random.choice("0129..-v \n") for _ in range(random.randint(0, 5)))
    if random.random() < 0.5:
        version = "0.2.%d" % random.randrange(30)
    if random.random() < 0.5:
        app = "0.1.%d" % random.randrange(30)
    dotted = r"[0-9]+(\.[0-9]+)*"
    good = re.fullmatch(dotted, version) and re.fullmatch(dotted, app) and re.fullmatch(r"[1-9][0-9]*", code)
    folder = tempfile.mkdtemp(prefix="tb32-release-")
    try:
        path = os.path.join(folder, "update.json")
        write(path, "old")
        status = bump(random, version, code, app, path)
        if (status == 0) != bool(good):
            return "bump %r %r %r: exit status %d" % (version, code, app, status)
        if not good and (read(path) != "old" or len(os.listdir(folder)) != 1):
            return "bump %r %r %r was refused but wrote" % (version, code, app)
    finally:
        shutil.rmtree(folder)


prop.check("a bumped release passes the gate", 60, release(bumped_passes))
prop.check("one wrong thing stops the release", 600, release(one_wrong_thing))
prop.check("an empty release file stops the release", 100, release(empty_files))
prop.check("bump takes what the gate takes", 150, bump_refuses)
prop.finish()

#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Release gate for the root module's update button (CI runs it; so can you).

Usage: check-update-json.py [--zip <throwback32-VERSION.zip>]

Always: module/update.json says the same version and versionCode as module/ksu/module.prop, its zipUrl and
changelog are the URLs bump-update-json.sh writes (0.2.5 keeps its own module-v0.2.5 page), module.prop's
updateJson points at update.json on main, and CHANGELOG.md has a "## VERSION" entry.
--zip: the zip holds the same module.prop and its .sha256 file matches the zip.
Exit 0 when every check passes; 1 and one line per failure otherwise. A bad update reaches every installed
copy at once, and the URL is baked into each of them, so this stays strict.
"""
import argparse
import hashlib
import json
import os
import re
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MODULE = os.path.dirname(HERE)
REPO_URL = "https://github.com/Khang5687/throwback32"
RAW = "https://raw.githubusercontent.com/Khang5687/throwback32/main/module"
# The last module with a release page of its own; later ones are on the app's page, v<app version>.
OWN_PAGE = "0.2.5"


def props(text):
    out = {}
    for line in text.splitlines():
        if "=" in line and not line.lstrip().startswith("#"):
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zip")
    args = ap.parse_args()
    bad = []

    prop_text = open(os.path.join(MODULE, "ksu", "module.prop")).read()
    prop = props(prop_text)
    version, code = prop.get("version", ""), prop.get("versionCode", "")
    if not re.fullmatch(r"\d+(\.\d+)*", version):
        bad.append(f"module.prop: bad version {version!r}")
    if not re.fullmatch(r"[1-9]\d*", code):
        bad.append(f"module.prop: bad versionCode {code!r}")
    if prop.get("updateJson") != f"{RAW}/update.json":
        bad.append(f"module.prop: updateJson is {prop.get('updateJson')!r}, want {RAW}/update.json")

    try:
        upd = json.load(open(os.path.join(MODULE, "update.json")))
    except (OSError, ValueError) as e:
        upd = None
        bad.append(f"update.json: unreadable ({e})")
    else:
        if not isinstance(upd, dict):
            upd = None
            bad.append("update.json: not an object")
    if upd is not None:
        if upd.get("version") != version:
            bad.append(f"update.json: version {upd.get('version')!r} != module.prop {version!r}")
        if str(upd.get("versionCode")) != code:
            bad.append(f"update.json: versionCode {upd.get('versionCode')!r} != module.prop {code!r}")
        page = r"v\d+(\.\d+)*"
        if version == OWN_PAGE:
            page = f"({page}|module-v{re.escape(version)})"
        want_zip = f"{REPO_URL}/releases/download/v<app version>/throwback32-{version}.zip"
        pattern = re.escape(want_zip).replace(re.escape("v<app version>"), page)
        if not re.fullmatch(pattern, str(upd.get("zipUrl"))):
            bad.append(f"update.json: zipUrl {upd.get('zipUrl')!r}, want {want_zip}")
        if upd.get("changelog") != f"{RAW}/CHANGELOG.md":
            bad.append(f"update.json: changelog {upd.get('changelog')!r}, want {RAW}/CHANGELOG.md")
        extra = sorted(set(upd) - {"version", "versionCode", "zipUrl", "changelog"})
        if extra:
            bad.append(f"update.json: unknown fields {extra}")

    log = open(os.path.join(MODULE, "CHANGELOG.md")).read()
    if not re.search(rf"^## {re.escape(version)}\s*$", log, re.M):
        bad.append(f"CHANGELOG.md: no '## {version}' entry")

    if args.zip:
        try:
            with zipfile.ZipFile(args.zip) as z:
                inner = props(z.read("module.prop").decode())
        except (OSError, KeyError, zipfile.BadZipFile) as e:
            inner = None
            bad.append(f"zip: cannot read module.prop ({e})")
        if inner is not None and (inner.get("version"), inner.get("versionCode")) != (version, code):
            bad.append(f"zip: module.prop {inner.get('version')} ({inner.get('versionCode')}) != {version} ({code})")
        want_name = f"throwback32-{version}.zip"
        if os.path.basename(args.zip) != want_name:
            bad.append(f"zip: named {os.path.basename(args.zip)}, want {want_name}")
        try:
            have = hashlib.sha256(open(args.zip, "rb").read()).hexdigest()
            listed = open(args.zip + ".sha256").read().split()[0]
            if have != listed:
                bad.append(f"zip: sha256 {have} != {listed} in {os.path.basename(args.zip)}.sha256")
        except (OSError, IndexError) as e:
            bad.append(f"zip: no usable .sha256 file ({e})")

    for line in bad:
        print("FAIL " + line)
    if not bad:
        print(f"ok: module {version} ({code}), update.json matches")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

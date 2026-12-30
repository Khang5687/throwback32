#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""check_fixes.py [file]: refuses a broken list of fixed games (fixes.json, DEVELOPING.md "Fix notices").

Stricter than the app, which ignores a key it does not know: a typo there would
quietly drop a fix."""
import json
import re
import sys
import unicodedata

MAX_BYTES, MAX_FIXES, MAX_TEXT = 64 * 1024, 500, 200
LANGUAGES = {"en", "es", "hi", "ru", "zh"}


def need(ok, what):
    if not ok:
        raise ValueError(what)


def keys(value, allowed, where):
    need(isinstance(value, dict), f"{where}: not an object")
    need(set(value) <= allowed, f"{where}: unknown {sorted(set(value) - allowed)}")


def text(value, limit, where):
    need(isinstance(value, str) and value.strip() and len(value) <= limit
         and not any(unicodedata.category(c) == "Cc" for c in value), f"{where}: needs 1 to {limit} characters of plain text")


def check(data):
    need(len(data) <= MAX_BYTES, f"the file is over {MAX_BYTES} bytes")
    top = json.loads(data.decode("utf-8"))
    keys(top, {"format", "fixes"}, "the file")
    need(type(top.get("format")) is int and top["format"] == 1, "format must be the number 1")
    fixes = top.get("fixes")
    need(isinstance(fixes, list) and len(fixes) <= MAX_FIXES, f"fixes must be a list of at most {MAX_FIXES}")
    for n, fix in enumerate(fixes, 1):
        where = f"fix {n}"
        keys(fix, {"package", "versions", "app", "module", "tip"}, where)
        text(fix.get("package"), MAX_TEXT, f"{where} package")
        need(re.fullmatch(r"[A-Za-z0-9_]+(\.[A-Za-z0-9_]+)+", fix["package"]), f"{where}: not a package name")
        need(isinstance(fix.get("versions", []), list), f"{where} versions: not a list")
        for version in fix.get("versions", []):
            text(version, 64, f"{where} versions")
        need("app" in fix or "module" in fix, f"{where}: needs app, module or both")
        for side in ("app", "module"):
            if side in fix:
                keys(fix[side], {"code", "name"}, f"{where} {side}")
                need(type(fix[side].get("code")) is int and fix[side]["code"] > 0, f"{where} {side}: code must be a number above 0")
                text(fix[side].get("name"), 32, f"{where} {side} name")
        keys(fix.get("tip", {}), LANGUAGES, f"{where} tip")
        for language, line in fix.get("tip", {}).items():
            text(line, MAX_TEXT, f"{where} tip {language}")
    return len(fixes)


if __name__ == "__main__":
    path = sys.argv[1] if len(sys.argv) > 1 else "fixes.json"
    try:
        with open(path, "rb") as file:
            count = check(file.read())
    except (OSError, ValueError) as error:
        sys.exit(f"{path}: refused: {error}")
    print(f"{path}: {count} fixes, fine")

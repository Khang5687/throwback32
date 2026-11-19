# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Turn app-sweep.sh CSV rows into one markdown summary.

    python3 app-sweep-summary.py sweep.csv [more.csv ...] [-o summary.md]

A package that appears in several files (or twice in one) keeps its last row,
so a re-run of a few apps can be passed after the full sweep. A row from a
sweep before the screen column gets it from its folder's view dumps
(app_sweep_screen.py), with the same effect on alive_end and first_error.

Verdicts, first match wins:
    timeout    the app's run passed app-sweep.sh's --row-timeout and was killed
    not run    the import (APK or obb) failed, no APK, or the phone was PIN-locked
    owner busy the owner used the phone by hand during the run, so it was cut
               short (app-sweep.sh runs such an app once more; this shows
               only when that run was cut short too)
    killed     a "guest killed" / "guest exited" line
    picker     the container's own UI is on screen at the end: the guest did
               not start or ended (its launch error is the first problem)
    crash      crash lines in logcat
    gone       no crash lines, but the app is not running at the end (or the
               home screen is in front)
    anr        an ANR for our app
    restarted  alive at the end, but not the process that was launched
    runs       alive, same process, no crash lines: still needs a look at
               the screenshots (s20/s50/s90.png in the app's folder) to say
               whether it draws and plays
"""

import argparse
import collections
import csv
import os
import sys

import app_sweep_screen

ORDER = ["runs", "restarted", "anr", "gone", "crash", "picker", "killed", "timeout", "owner busy", "not run"]


def fill_screen(row, csv_path):
    """Gives a row from a sweep before the screen column what app-sweep.sh now records."""
    if row.get("screen") or row.get("import") != "ok":
        return
    folder = row.get("out") or ""
    if not os.path.isdir(folder):
        folder = os.path.join(os.path.dirname(os.path.abspath(csv_path)), row["package"])
    screen, error = app_sweep_screen.screen_of(folder)
    row["screen"] = screen
    if screen in ("picker", "launcher"):
        row["alive_end"] = "no"
    if error:
        row["first_error"] = "picker: " + " ".join(error.split())


def verdict(row):
    if row.get("import", "").startswith("row timeout"):
        return "timeout"
    if row.get("import", "") != "ok":
        return "not run"
    if row.get("screen") == "owner-busy":
        return "owner busy"
    if row.get("guest_killed"):
        return "killed"
    if row.get("screen") == "picker":
        return "picker"
    if row.get("crash_lines", "0") not in ("", "0"):
        return "crash"
    if row.get("alive_end") != "yes":
        return "gone"
    if row.get("anr") == "yes":
        return "anr"
    if row.get("same_pid") != "yes":
        return "restarted"
    return "runs"


def cell(text, limit=90):
    text = (text or "").replace("|", "\\|").replace("\n", " ").strip()
    return text if len(text) <= limit else text[: limit - 1] + "…"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("csv", nargs="+")
    parser.add_argument("-o", "--out", help="write here instead of stdout")
    args = parser.parse_args()

    rows = collections.OrderedDict()
    for path in args.csv:
        with open(path, newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                fill_screen(row, path)
                rows.pop(row["package"], None)
                rows[row["package"]] = row

    for row in rows.values():
        row["verdict"] = verdict(row)
    counts = collections.Counter(row["verdict"] for row in rows.values())
    libs = collections.Counter()
    syms = collections.Counter()
    for row in rows.values():
        libs.update(set((row.get("missing_libs") or "").split()))
        syms.update(set((row.get("unimplemented") or "").split()))

    out = []
    out.append("# App sweep summary\n")
    out.append(f"{len(rows)} apps: " + ", ".join(f"{counts[v]} {v}" for v in ORDER if counts[v]) + "\n")
    out.append("| package | verdict | screen | fps avg / median | taps | missing libraries | unimplemented | first problem |")
    out.append("|---|---|---|---|---|---|---|---|")
    for row in sorted(rows.values(), key=lambda r: (ORDER.index(r["verdict"]), r["package"])):
        fps = f"{row['fps_avg']} / {row['fps_median']}" if row.get("fps_avg") else "-"
        unimpl = (row.get("unimplemented") or "").split()
        unimpl_text = f"{len(unimpl)}: " + " ".join(unimpl[:4]) + (" …" if len(unimpl) > 4 else "") if unimpl else "-"
        if row["verdict"] in ("not run", "timeout"):
            problem = row.get("import", "")
        elif row["verdict"] == "owner busy":
            problem = row.get("notes") or ""
        elif row["verdict"] == "picker":
            problem = row.get("first_error") or row.get("guest_killed") or row.get("notes") or ""
        else:
            problem = row.get("guest_killed") or row.get("first_error") or row.get("notes") or ""
        out.append(
            "| " + " | ".join([
                row["package"], row["verdict"], row.get("screen") or "-", fps, cell(row.get("taps"), 50) or "-",
                cell(row.get("missing_libs"), 60) or "-", cell(unimpl_text, 70), cell(problem) or "-",
            ]) + " |")
    if libs:
        out.append("\n## Missing libraries and symbols, by number of apps\n")
        out.extend(f"- {name}: {n}" for name, n in libs.most_common())
    if syms:
        out.append("\n## Unimplemented calls, by number of apps (top 40)\n")
        out.extend(f"- {name}: {n}" for name, n in syms.most_common(40))
    text = "\n".join(out) + "\n"
    if args.out:
        with open(args.out, "w", encoding="utf-8") as handle:
            handle.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()

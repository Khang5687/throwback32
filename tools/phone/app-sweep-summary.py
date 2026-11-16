# Throwback32 file, GPL-3; see COPYING.
"""Turn app-sweep.sh CSV rows into one markdown summary.

    python3 app-sweep-summary.py sweep.csv [more.csv ...] [-o summary.md]

A package that appears in several files (or twice in one) keeps its last row,
so a re-run of a few apps can be passed after the full sweep.

Verdicts, first match wins:
    timeout    the app's run passed app-sweep.sh's --row-timeout and was killed
    not run    the import (APK or obb) failed, no APK, or the phone was PIN-locked
    killed     a "guest killed" / "guest exited" line
    crash      crash lines in logcat
    gone       no crash lines, but the app is not running at the end
    anr        an ANR for our app
    restarted  alive at the end, but not the process that was launched
    runs       alive, same process, no crash lines: still needs a look at
               the screenshots (s20/s50/s90.png in the app's folder) to say
               whether it draws and plays
"""

import argparse
import collections
import csv
import sys

ORDER = ["runs", "restarted", "anr", "gone", "crash", "killed", "timeout", "not run"]


def verdict(row):
    if row.get("import", "").startswith("row timeout"):
        return "timeout"
    if row.get("import", "") != "ok":
        return "not run"
    if row.get("guest_killed"):
        return "killed"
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
    out.append("| package | verdict | fps avg / median | taps | missing libraries | unimplemented | first problem |")
    out.append("|---|---|---|---|---|---|---|")
    for row in sorted(rows.values(), key=lambda r: (ORDER.index(r["verdict"]), r["package"])):
        fps = f"{row['fps_avg']} / {row['fps_median']}" if row.get("fps_avg") else "-"
        unimpl = (row.get("unimplemented") or "").split()
        unimpl_text = f"{len(unimpl)}: " + " ".join(unimpl[:4]) + (" …" if len(unimpl) > 4 else "") if unimpl else "-"
        if row["verdict"] in ("not run", "timeout"):
            problem = row.get("import", "")
        else:
            problem = row.get("guest_killed") or row.get("first_error") or row.get("notes") or ""
        out.append(
            "| " + " | ".join([
                row["package"], row["verdict"], fps, cell(row.get("taps"), 50) or "-",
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

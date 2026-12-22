#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: one table for a baseline set. Reads <mode folder>/work/<game id>/run-1/metrics.json
# (what launchbench_report.py wrote) and writes <mode folder>/summary.md.
#
#   baseline_summary.py <mode folder> [game id ...]     default ids: the five website games
#
# Columns: first frame and frame 600 in seconds after the launch; fps playing (the speed while the game
# draws), 1% low and the screen's refresh rate over the playing window (150 s from frame 600); frames
# over 33 and 100 ms in that window; translate = dynarmic guest-to-IR plus host emit seconds up to the
# window's end; shader = ms in glCompileShader, glLinkProgram and glProgramBinary (container only).
import json
import os
import sys

IDS = ["subway", "hillclimb", "stackball", "ppsspp", "helix"]


def f(v, nd=1, scale=1.0):
    if v is None:
        return "-"
    v = v / scale
    return f"{v:.{nd}f}" if nd else f"{int(round(v))}"


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    root = sys.argv[1].rstrip("/")
    ids = sys.argv[2:] or IDS
    rows, notes = [], []
    for gid in ids:
        p = os.path.join(root, "work", gid, "run-1", "metrics.json")
        if not os.path.exists(p):
            rows.append(f"| {gid} | not run | | | | | | | | | |")
            continue
        m = json.load(open(p))
        rows.append("| {} | {} | {} | {} | {} | {} | {} | {} | {} | {} | {} |".format(
            gid, f(m.get("first_frame_ms"), 1, 1000), f(m.get("frame600_ms"), 1, 1000), f(m.get("fps_playing"), 1),
            f(m.get("low1_fps"), 1), f(m.get("panel_hz"), 0), f(m.get("over_33ms"), 0), f(m.get("over_100ms"), 0),
            f(m.get("translate_ms"), 1, 1000), f(m.get("shader_ms"), 0), f(m.get("frames"), 0)))
        if m.get("front_at_end") not in (None, "yes"):
            notes.append(f"- {gid}: the game was not in front at the end.")
    mode = json.load(open(os.path.join(root, "work", ids[0], "run-1", "metrics.json")))["mode"] \
        if os.path.exists(os.path.join(root, "work", ids[0], "run-1", "metrics.json")) else os.path.basename(root)
    out = [f"# Throwback32 baseline, {mode} mode, one run per game", "",
           "| game | first frame s | frame 600 s | fps playing | 1% low fps | screen Hz | frames > 33 ms | frames > 100 ms | translate s | shader ms | frames in window |",
           "|---|---|---|---|---|---|---|---|---|---|---|"] + rows + [""] + notes
    open(os.path.join(root, "summary.md"), "w").write("\n".join(out) + "\n")
    print("\n".join(out))


if __name__ == "__main__":
    main()

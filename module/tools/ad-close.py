#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Pick where to tap to close a full-screen ad, from a uiautomator dump on stdin.

Prints "x y why" or nothing. Order: a node named close/skip/dismiss, then a small clickable node in a top
corner (right corner first; nodes named report/feedback/privacy/info/mute are skipped: Mintegral's top-left
"!" opens a "Report Ads" box), then (with --blind N) a blind top-corner tap that alternates right and left by N.
"""
import re
import sys
import xml.etree.ElementTree as ET

NAMED = re.compile(r"close|skip|dismiss|关闭|跳过|^[x×✕╳ⓧ]$", re.IGNORECASE)
NOT_CLOSE = re.compile(r"report|feedback|privacy|adchoice|info|mute|sound|volume", re.IGNORECASE)


def words_of(node):
    return " ".join(node.get(k, "") for k in ("text", "content-desc", "resource-id")).strip()


def bounds(node):
    m = re.match(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", node.get("bounds", ""))
    return tuple(int(v) for v in m.groups()) if m else None


def main():
    blind = None
    if len(sys.argv) == 3 and sys.argv[1] == "--blind":
        blind = int(sys.argv[2])
    try:
        root = ET.fromstring(sys.stdin.read())
    except ET.ParseError:
        return
    nodes = [n for n in root.iter("node") if n.get("package") != "com.android.systemui" and bounds(n)]
    if not nodes:
        return
    width = max(bounds(n)[2] for n in nodes)
    height = max(bounds(n)[3] for n in nodes)
    for node in nodes:
        words = words_of(node)
        b = bounds(node)
        if b[2] > b[0] and b[3] > b[1] and any(NAMED.search(w) for w in (words, node.get("text", "").strip())):
            print((b[0] + b[2]) // 2, (b[1] + b[3]) // 2, "named: " + words[:60].replace(" ", "_"))
            return
    corner = []
    for node in nodes:
        b = bounds(node)
        w, h = b[2] - b[0], b[3] - b[1]
        x, y = (b[0] + b[2]) // 2, (b[1] + b[3]) // 2
        words = " ".join(words_of(n) for n in node.iter("node"))  # a frame's name can be on its child
        if node.get("clickable") == "true" and 0 < w <= width // 5 and 0 < h <= width // 5 \
                and y < height * 0.15 and (x < width * 0.2 or x > width * 0.8) and not NOT_CLOSE.search(words):
            corner.append((x < width * 0.2, x, y, node.get("class", "?").rsplit(".", 1)[-1]))
    if corner:
        _, x, y, cls = min(corner)
        print(x, y, "corner: " + cls)
        return
    if blind is not None:
        x, y = width - width // 14 if blind % 2 == 0 else width // 14, int(height * 0.065)
        under = [n for n in nodes if bounds(n)[0] <= x <= bounds(n)[2] and bounds(n)[1] <= y <= bounds(n)[3]]
        if not any(NOT_CLOSE.search(words_of(n)) for n in under):
            print(x, y, "blind corner")


if __name__ == "__main__":
    main()

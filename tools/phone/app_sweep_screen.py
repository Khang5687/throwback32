# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""Which screen an app-sweep.sh run ended on, from its last view dump.

    python3 app_sweep_screen.py <app out folder> [container package]

The container package defaults to $APP_PKG, else dev.armbat.debug.

Prints "<screen>\t<launch error>" (the error may be empty). Screens:
    guest     the container shows the guest's activity
    picker    the container shows its own UI (app list, details): the guest
              did not start or ended, whether or not the container process lives
    launcher  the phone's home screen is in front
    other     another app's window is in front (a system permission box, a
              browser the guest opened), or the last look is a note
              (ui-<seconds>.txt) that app-sweep.sh did not dump the screen
              because another app, the shade or the lock screen was in front
    none      no readable view dump

The container hosts a guest by making the guest's frame its content view
(GuestLauncher.settle), so the container's own Compose UI is the first child
of its content view only while no guest is shown. Builds from patch 18 on
also tag the launch error text (LAUNCH_ERROR_TAG, exposed as the view id);
older dumps fall back to the first text in the container UI that names an
exception or error.
"""

import os
import re
import sys
import xml.etree.ElementTree as ET

LAUNCH_ERROR_ID = "armbat-launch-error"
COMPOSE_VIEW = "androidx.compose.ui.platform.ComposeView"
ERROR_TEXT = re.compile(r"\b\w*(Exception|Error)\b|\bfailed\b")


def last_dump(folder):
    """The ui-<seconds>.xml or ui-<seconds>.txt note with the largest seconds, or None."""
    best = None
    for name in os.listdir(folder) if os.path.isdir(folder) else ():
        match = re.fullmatch(r"ui-(\d+)\.(xml|txt)", name)
        if match and (best is None or int(match.group(1)) > best[0]):
            best = (int(match.group(1)), name)
    return os.path.join(folder, best[1]) if best else None


CONTAINER = os.environ.get("APP_PKG") or "dev.armbat.debug"


def classify(xml_path, container=CONTAINER):
    """(screen, launch error) for one uiautomator dump."""
    try:
        root = ET.parse(xml_path).getroot()
    except (OSError, ET.ParseError):
        return "none", ""
    nodes = list(root.iter("node"))
    if not nodes:
        return "none", ""
    ours = [n for n in nodes if n.get("package") == container]
    if not ours:
        packages = {n.get("package", "") for n in nodes}
        return ("launcher" if any("launcher" in p for p in packages) else "other"), ""

    tagged = next((n for n in ours if n.get("resource-id") == LAUNCH_ERROR_ID), None)
    content = next((n for n in ours if n.get("resource-id") == "android:id/content"), None)
    first = next(iter(content), None) if content is not None else None
    if tagged is None and (first is None or first.get("class") != COMPOSE_VIEW):
        return "guest", ""
    if tagged is not None:
        return "picker", tagged.get("text", "")
    for node in first.iter("node"):
        text = node.get("text", "")
        if text and ERROR_TEXT.search(text):
            return "picker", text
    return "picker", ""


def screen_of(folder, container=CONTAINER):
    dump = last_dump(folder)
    if dump is None:
        return "none", ""
    if dump.endswith(".txt"):
        return "other", ""
    return classify(dump, container)


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__.splitlines()[2].strip())
    screen, error = screen_of(*sys.argv[1:])
    print(f"{screen}\t{' '.join(error.split())}")


if __name__ == "__main__":
    main()

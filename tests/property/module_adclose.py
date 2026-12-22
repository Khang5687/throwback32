#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""ad-close.py on made-up ad screens: it finds the close button and never taps a report button."""

import contextlib
import io
import os
import sys
from xml.sax.saxutils import quoteattr

import module_common as prop

sys.path.insert(0, os.path.join(prop.ROOT, "module/tools"))
ad_close = __import__("ad-close")

CLOSE = [("Close", ""), ("", "Skip ad"), ("×", ""), ("X", ""), ("跳过", ""), ("", "close_button"), ("", "")]
# What SDKs put in the other top corner: a tap there opens a box over the ad.
NOT_CLOSE = [("Report Ads", ""), ("", "Report this ad"), ("", "Feedback"), ("Privacy", ""), ("", "AdChoices"),
             ("", "Ad info"), ("", "Mute"), ("", "Sound on"), ("", "volume")]


class Screen:
    """Boxes that do not overlap, in one full-screen frame. The rules are checked against these boxes,
    never against the dump."""

    def __init__(self, random):
        self.width, self.height = random.choice([(1440, 3168), (1080, 2400), (720, 1280), (2400, 1080), (2208, 1840)])
        self.nodes = []
        self.boxes = []

    def add(self, role, box, text="", desc="", clickable=True, label_in_child=False):
        self.boxes.append((role, box))
        bounds = "[%d,%d][%d,%d]" % box
        inner = ""
        if label_in_child:
            inner = self.node(bounds, text, desc, False)
            text = desc = ""
        self.nodes.append(self.node(bounds, text, desc, clickable, inner))

    @staticmethod
    def node(bounds, text, desc, clickable, inner=""):
        return '<node text=%s content-desc=%s resource-id="" class="android.widget.ImageView" package="com.game" ' \
               'clickable="%s" bounds="%s">%s</node>' % (
                   quoteattr(text), quoteattr(desc), "true" if clickable else "false", bounds, inner)

    def corner(self, random, left):
        """A small button in a top corner."""
        size = random.randint(30, min(self.width, self.height) // 8)
        x = random.randint(0, self.width // 12)
        y = random.randint(0, self.height // 20)
        x = x if left else self.width - x - size
        return x, y, x + size, y + size

    def dump(self, random):
        random.shuffle(self.nodes)
        return "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?><hierarchy rotation=\"0\">" + \
            self.node("[0,0][%d,%d]" % (self.width, self.height), "", "", False, "".join(self.nodes)) + "</hierarchy>"

    def at(self, x, y):
        return [role for role, (x1, y1, x2, y2) in self.boxes if x1 <= x < x2 and y1 <= y < y2]


def pick(dump, blind=None):
    """The point ad-close.py prints, or None."""
    out = io.StringIO()
    old = sys.argv, sys.stdin
    sys.argv = ["ad-close.py"] + ([] if blind is None else ["--blind", str(blind)])
    sys.stdin = io.StringIO(dump)
    try:
        with contextlib.redirect_stdout(out):
            ad_close.main()
    finally:
        sys.argv, sys.stdin = old
    return tuple(int(v) for v in out.getvalue().split()[:2]) or None


def body_text(screen, random):
    """The ad itself: words and a big button in the middle of the screen."""
    w, h = screen.width, screen.height
    screen.add("ad", (w // 4, h // 3, w // 2, h // 2), random.choice(["Install", "Play now", "4.5 stars", ""]))
    screen.add("ad", (w // 4, h * 2 // 3, w * 3 // 4, h * 3 // 4), "", "Download", random.random() < 0.5)


def close_found(random):
    # Mintegral's top-left "!" was tapped as if it were the close button and opened a "Report Ads" box.
    screen = Screen(random)
    body_text(screen, random)
    left = random.random() < 0.5
    text, desc = random.choice(CLOSE)
    screen.add("close", screen.corner(random, left), text, desc)
    if random.random() < 0.8:
        screen.add("report", screen.corner(random, not left), *random.choice(NOT_CLOSE))
    dump = screen.dump(random)
    point = pick(dump, random.choice([None, 0, 1]))
    if point is None or screen.at(*point) != ["close"]:
        return "tapped %s, not the close button; boxes %s" % (point, screen.boxes)


def no_report_tap(random):
    # No close button yet: nothing to tap, and the report button is no stand-in for it.
    screen = Screen(random)
    body_text(screen, random)
    text, desc = random.choice(NOT_CLOSE)
    screen.add("report", screen.corner(random, random.random() < 0.7), text, desc)
    point = pick(screen.dump(random))
    if point is not None:
        return "tapped %s with only %r on the screen; boxes %s" % (point, text or desc, screen.boxes)


def no_blind_report_tap(random):
    # The blind tap goes to the corner the step before just refused.
    screen = Screen(random)
    body_text(screen, random)
    text, desc = random.choice(NOT_CLOSE)
    screen.add("report", screen.corner(random, random.random() < 0.7), text, desc)
    blind = random.randrange(6)
    point = pick(screen.dump(random), blind)
    if point is not None and "report" in screen.at(*point):
        return "blind tap %d at %s hit %r; boxes %s" % (blind, point, text or desc, screen.boxes)


def no_wrapped_report_tap(random):
    # A clickable frame with no words around the picture that has them.
    screen = Screen(random)
    body_text(screen, random)
    text, desc = random.choice(NOT_CLOSE)
    screen.add("report", screen.corner(random, random.random() < 0.7), text, desc, True, True)
    point = pick(screen.dump(random))
    if point is not None and "report" in screen.at(*point):
        return "tapped %s, the frame around %r; boxes %s" % (point, text or desc, screen.boxes)


def blind_alternates(random):
    # With nothing to go by, two tries in a row reach both top corners.
    screen = Screen(random)
    body_text(screen, random)
    dump = screen.dump(random)
    n = random.randrange(100)
    sides = set()
    for blind in (n, n + 1):
        point = pick(dump, blind)
        if point is None or not 0 <= point[0] < screen.width or not 0 <= point[1] < screen.height * 0.15:
            return "blind tap %d at %s on %dx%d" % (blind, point, screen.width, screen.height)
        sides.add(point[0] < screen.width // 2)
    if len(sides) != 2:
        return "blind taps %d and %d went to the same side" % (n, n + 1)


prop.check("ad-close taps the close button", 2000, close_found)
prop.check("ad-close taps nothing when only a report button is there", 2000, no_report_tap)
prop.check("ad-close blind tap misses the report button", 2000, no_blind_report_tap)
prop.check("ad-close sees the words inside a corner frame", 2000, no_wrapped_report_tap)
prop.check("ad-close blind taps alternate", 500, blind_alternates)
prop.finish()

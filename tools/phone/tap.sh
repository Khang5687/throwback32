#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: tap one thing on the phone's screen inside the Throwback32 debug
# app, for run scripts that have to get past a guest's start screen. Runs on
# the computer the phone is plugged into; talks to the phone only through adb.
#
#   tap.sh text <label>      a view whose text or description is <label>
#                            (case-insensitive; an exact match wins over a
#                            partial one), found with `uiautomator dump`
#   tap.sh guest <fx> <fy>   a point on the guest's own canvas, as fractions
#                            0..1 of its width and height (for screens a game
#                            draws itself, where uiautomator sees nothing)
#   tap.sh screen <fx> <fy>  a point as fractions of the whole screen
#   tap.sh swipe <fx1> <fy1> <fx2> <fy2>
#                            a 250 ms swipe between two points given as
#                            fractions of the whole screen (lane changes etc.)
#   tap.sh allow-once x      "Only this time" on Android's permission box, only
#                            when the box asks for our app ("Throwback32 Debug",
#                            or "Armbat Debug" for a build from before the rename);
#                            owner decision permission-only-this-time (Q658)
#
# Options (before the mode): --wait <s> keeps looking for a `text` label up to
# <s> seconds (default 0: one look); --hold <ms> keeps the finger down that long
# (an `input swipe` that does not move; a game that polls its buttons once per
# frame can miss an `input tap`, whose down and up come within one frame);
# --dry-run finds and prints the point but does not tap.
#
# Env: SERIAL (default: the one attached phone), APP_PKG the container build to drive
# (default dev.armbat.debug; a tagged build is dev.armbat.debug.<tag>, the
# release build dev.throwback32).
#
# It taps only while that build is the resumed activity and holds the
# focus (no lock screen, shade or other app on top), and in `text` mode only a
# view of that package. Exit codes: 0 tapped (or found, with --dry-run),
# 2 the app is not in front, 3 not found, 4 usage.
#
# What it changes on the phone: one `input tap` (or `input swipe`, also for --hold); `text` mode also writes the
# view dump to /data/local/tmp/open-tango32/ui.xml and deletes it again. Never
# su, never a prop, never a setting.
#
# `guest` reads the newest "guest surface WxH at Fx, shift X,Y" line of the
# app's log and assumes the guest frame fills the screen, which is how the
# app shows a guest.

set -u
if [ -z "${SERIAL:-}" ]; then
    # No SERIAL: use the phone when exactly one is attached.
    if [ "$(adb devices 2>/dev/null | awk 'NR > 1 && $2 == "device"' | wc -l)" -eq 1 ]; then
        SERIAL=$(adb get-serialno)
    else
        echo "$(basename "$0"): set SERIAL (adb devices shows no single attached phone)" >&2
        exit 2
    fi
fi
[ -z "${APP_ID:-}" ] || { echo "tap: APP_ID is now APP_PKG" >&2; exit 2; }
PKG=${APP_PKG:-dev.armbat.debug}
case "$PKG" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*) ;; *) echo "tap: APP_PKG $PKG is not a container build" >&2; exit 2 ;; esac
case "$PKG" in *[!A-Za-z0-9._]*) echo "tap: APP_PKG $PKG is not a package name" >&2; exit 2 ;; esac
LOG=/sdcard/Android/data/$PKG/files/logs/current.log
DUMP=/data/local/tmp/open-tango32/ui.xml

A() { adb -s "$SERIAL" "$@"; }
usage() { echo "usage: $0 [--wait s] [--hold ms] [--dry-run] text <label> | guest <fx> <fy> | screen <fx> <fy> | swipe <fx1> <fy1> <fx2> <fy2> | allow-once x" >&2; exit 4; }

WAIT=0
DRY=0
HOLD=0
while [ $# -gt 0 ]; do
    case "$1" in
        --wait) [ $# -ge 2 ] || usage; WAIT=$2; shift 2 ;;
        --hold) [ $# -ge 2 ] && [ "$2" -gt 0 ] 2>/dev/null || usage; HOLD=$2; shift 2 ;;
        --dry-run) DRY=1; shift ;;
        *) break ;;
    esac
done
[ $# -ge 2 ] || usage
MODE=$1
shift

is_fraction() {
    awk -v v="$1" 'BEGIN { exit !(v ~ /^[0-9]*\.?[0-9]+$/ && v + 0 >= 0 && v + 0 <= 1) }'
}

in_front() {
    local top focus
    top=$(A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=')
    # Every display's focus line: OnePlus lists more than one, and the first can
    # read null while our app is the top resumed activity (turn 13). Block only
    # when a shade, status bar or lock screen holds focus on any display.
    focus=$(A shell dumpsys window | tr -d '\r' | grep 'mCurrentFocus=' | tr '\n' ' ')
    case "$top" in *"$PKG/"*) ;; *) echo "tap: our app is not in front ($top)" >&2; return 1 ;; esac
    case "$focus" in
        *NotificationShade*|*StatusBar*|*Keyguard*)
            echo "tap: something covers our app ($focus)" >&2; return 1 ;;
    esac
    return 0
}

# The screen size in the current orientation, as "W H".
screen_size() {
    local size rot w h
    size=$(A shell wm size | tr -d '\r' | tail -1 | sed 's/.*: //')
    w=${size%x*}
    h=${size#*x}
    rot=$(A shell dumpsys window displays | tr -d '\r' | grep -m1 -oE 'mCurrentRotation=[A-Z_0-9]+' | grep -oE '[0-9]+$')
    case "$rot" in 90|270|1|3) echo "$h $w" ;; *) echo "$w $h" ;; esac
}

# Prints "x y" of the first view of our package labelled $1, exact match first.
find_text() {
    A shell "mkdir -p ${DUMP%/*} && uiautomator dump $DUMP" >/dev/null 2>&1 || return 1
    A exec-out cat "$DUMP" 2>/dev/null | awk -v want="$1" -v pkg="$PKG" '
        function attr(rec, name,    p, rest) {
            p = index(rec, " " name "=\"")
            if (p == 0) return ""
            rest = substr(rec, p + length(name) + 3)
            rest = substr(rest, 1, index(rest, "\"") - 1)
            gsub(/&lt;/, "<", rest); gsub(/&gt;/, ">", rest); gsub(/&quot;/, "\"", rest)
            gsub(/&#39;|&apos;/, "\047", rest); gsub(/&amp;/, "\\&", rest)
            return rest
        }
        BEGIN { RS = "<node "; want = tolower(want) }
        NR > 1 && attr($0, "package") == pkg {
            text = tolower(attr($0, "text")); desc = tolower(attr($0, "content-desc"))
            bounds = attr($0, "bounds")
            if (bounds == "" || (text == "" && desc == "")) next
            if (text == want || desc == want) { if (exact == "") exact = bounds }
            else if (index(text, want) || index(desc, want)) { if (partial == "") partial = bounds }
        }
        END {
            b = exact != "" ? exact : partial
            if (b == "") exit 1
            gsub(/[\[\]]/, " ", b); gsub(/,/, " ", b); split(b, v, " ")
            if (v[3] <= v[1] || v[4] <= v[2]) exit 1
            printf "%d %d\n", (v[1] + v[3]) / 2, (v[2] + v[4]) / 2
        }'
    local found=$?
    A shell rm -f "$DUMP" >/dev/null 2>&1
    return $found
}

# Prints "x y" of the permission box's one-time button, only when the box is
# on top, holds the focus, and its message names our app.
find_allow_once() {
    local top
    top=$(A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=')
    case "$top" in *permissioncontroller*GrantPermissionsActivity*) ;; *) echo "tap: no permission box on top ($top)" >&2; return 2 ;; esac
    A shell "mkdir -p ${DUMP%/*} && uiautomator dump $DUMP" >/dev/null 2>&1 || return 1
    A exec-out cat "$DUMP" 2>/dev/null | awk '
        function attr(rec, name,    p, rest) {
            p = index(rec, " " name "=\"")
            if (p == 0) return ""
            rest = substr(rec, p + length(name) + 3)
            return substr(rest, 1, index(rest, "\"") - 1)
        }
        # Our debug app by its label: "Throwback32 Debug", or "Armbat Debug"
        # for a build from before the rename (drop that one after a cycle).
        function ours_text(t) { return index(t, "Throwback32 Debug") || index(t, "Armbat Debug") }
        BEGIN { RS = "<node " }
        NR > 1 && attr($0, "package") ~ /permissioncontroller/ {
            if (attr($0, "resource-id") ~ /permission_message$/ && ours_text(attr($0, "text"))) ours = 1
            if (attr($0, "resource-id") ~ /permission_allow_one_time_button$/) b = attr($0, "bounds")
        }
        END {
            if (!ours || b == "") exit 1
            gsub(/[\[\]]/, " ", b); gsub(/,/, " ", b); split(b, v, " ")
            if (v[3] <= v[1] || v[4] <= v[2]) exit 1
            printf "%d %d\n", (v[1] + v[3]) / 2, (v[2] + v[4]) / 2
        }'
    local found=$?
    A shell rm -f "$DUMP" >/dev/null 2>&1
    return $found
}

case "$MODE" in
    text)
        LABEL=$1
        deadline=$(( $(date +%s) + WAIT ))
        while :; do
            in_front || exit 2
            POINT=$(find_text "$LABEL") && break
            [ "$(date +%s)" -lt "$deadline" ] || { echo "tap: no view labelled '$LABEL'" >&2; exit 3; }
            sleep 2
        done
        ;;
    guest)
        [ $# -ge 2 ] && is_fraction "$1" && is_fraction "$2" || usage
        in_front || exit 2
        SURFACE=$(A shell "grep 'guest surface ' $LOG" 2>/dev/null | tr -d '\r' | tail -1)
        POINT=$(printf '%s\n' "$SURFACE" | sed -nE 's/.*guest surface ([0-9]+)x([0-9]+) at ([0-9.]+)x, shift (-?[0-9.]+),(-?[0-9.]+).*/\1 \2 \3 \4 \5/p' |
            awk -v fx="$1" -v fy="$2" '{ printf "%d %d\n", $4 + fx * $1 * $3, $5 + fy * $2 * $3 }')
        [ -n "$POINT" ] || { echo "tap: no 'guest surface' line in $LOG" >&2; exit 3; }
        ;;
    screen)
        [ $# -ge 2 ] && is_fraction "$1" && is_fraction "$2" || usage
        in_front || exit 2
        POINT=$(screen_size | awk -v fx="$1" -v fy="$2" '{ printf "%d %d\n", fx * $1, fy * $2 }')
        ;;
    swipe)
        [ $# -ge 4 ] && is_fraction "$1" && is_fraction "$2" && is_fraction "$3" && is_fraction "$4" || usage
        in_front || exit 2
        POINT=$(screen_size | awk -v fx="$1" -v fy="$2" '{ printf "%d %d\n", fx * $1, fy * $2 }')
        END=$(screen_size | awk -v fx="$3" -v fy="$4" '{ printf "%d %d\n", fx * $1, fy * $2 }')
        ;;
    allow-once)
        deadline=$(( $(date +%s) + WAIT ))
        while :; do
            POINT=$(find_allow_once) && break
            [ "$(date +%s)" -lt "$deadline" ] || { echo "tap: no 'Only this time' box for our app" >&2; exit 3; }
            sleep 2
        done
        ;;
    *) usage ;;
esac

X=${POINT% *}
Y=${POINT#* }
if [ "$DRY" = 1 ]; then
    echo "tap: $MODE $* -> $X,$Y (dry run)"
    exit 0
fi
# The check again right before the tap: the look above may have taken seconds.
if [ "$MODE" = allow-once ]; then
    find_allow_once >/dev/null || exit 2
else
    in_front || exit 2
fi
if [ "$MODE" = swipe ]; then
    A shell input swipe "$X" "$Y" ${END% *} ${END#* } 250 || exit 1
    echo "tap: swipe $* -> $X,$Y to $END"
    exit 0
fi
if [ "$HOLD" -gt 0 ]; then
    A shell input swipe "$X" "$Y" "$X" "$Y" "$HOLD" || exit 1
    echo "tap: $MODE $* -> $X,$Y held ${HOLD} ms"
    exit 0
fi
A shell input tap "$X" "$Y" || exit 1
echo "tap: $MODE $* -> $X,$Y"

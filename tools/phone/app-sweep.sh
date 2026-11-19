#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: run many 32-bit apps under the debug app, one after the other,
# and write one CSV row per app. Runs on the computer the phone is plugged
# into; talks to the phone only through adb.
#
#   app-sweep.sh [options] [package...]
#
#   --apks DIR      folder with one sub-folder per package, holding that
#                   package's APK set (a base APK, or a base plus splits);
#                   required
#   --list FILE     take the packages from FILE: every token on a line that
#                   names a sub-folder of --apks counts (plain lists and
#                   markdown tables both work); lines starting with # are skipped
#   --out DIR       where the results go (default ./sweep-<date>-<time>); an
#                   existing DIR resumes: a package that already has a row in
#                   its sweep.csv is skipped (a "pin-locked" or "owner-busy" row
#                   does not count; delete a package's rows to run it again)
#   --secs N        how long each app runs after launch (default 90)
#   --row-timeout N seconds one app may hold the phone, imports included
#                   (default --secs + 1800); past it the app's run is killed,
#                   the app force-stopped, and its row says "row timeout"
#   --no-taps       never tap; only dump the screen
#   package...      run only these (they must be sub-folders of --apks)
#
#   With neither --list nor packages, every sub-folder of --apks runs.
#
# Env:
#   PHONE_LOCK   required: the lock file every phone user shares; each app
#                runs under `flock -o PHONE_LOCK`, so other phone jobs wait
#                between apps, never in the middle of one
#   SERIAL       default: the one attached phone
#   APP_PKG      the container build to drive (default dev.armbat.debug; a
#                tagged build is dev.armbat.debug.<tag>, the release build
#                dev.throwback32); passed on with SERIAL to import-apks.sh and
#                import-obb.sh
#   IMPORT_APKS  default import-apks.sh next to this script
#   IMPORT_OBB   default import-obb.sh next to this script
#   TIMEOUT      seconds import-apks.sh and import-obb.sh wait for the app's
#                answer (default 900 and 600)
#
# Per app, under the lock (the lock is taken per app, and the row timeout
# only starts once it is held, so another job's turn never counts against it):
#   1. force-stops the app, wakes the screen and swipes away a lock screen
#      without a PIN (stops when a PIN is needed)
#   2. imports the APK set with import-apks.sh (splits and all), then, when
#      the package's folder has obb/*.obb, its expansion files with
#      import-obb.sh: they land in the guest's Android/obb/<package> under the
#      app's tree, the folder the guest's Environment root and getObbDir lead
#      to (a file already there with the same size is not copied again)
#   3. launches it, then every 10 s: notes the pid, checks the owner is not
#      using the phone (below), takes a screenshot at 20, 50 and 90 s
#      (scaled when --secs differs), dumps the view tree, and taps at most one
#      safe first-run button (below)
#   4. saves logcat since the launch (logcat -d -T, never -c) and the app's
#      own logs, force-stops the app, and appends one row to <out>/sweep.csv
#
# The owner at the phone. The phone is the owner's own (a run on 2026-11-17
# kept screenshotting his wallet and photos while he used it). Every 10 s the
# row checks, from logcat since its launch, for an activity START from a
# launcher icon (bnds=) that neither the shell (uid 2000) nor our app sent,
# and for another app in front (not ours, not the permission box, not the
# home screen) that our app did not open (itself, or through an app it
# opened, like the chooser opening a browser). An app in front after our
# app's launched process ended (gone or replaced by a restart) or after its
# last activity closed is no owner: the platform brought back the task that
# was behind ours, often the app the phone showed before the sweep. That row
# stops with screen "exited" and alive_end no. Only with our process and
# activity still there does another app in front mean the owner. On
# either, the row stops at once, captures nothing more and is written with
# screen "owner-busy"; the sweep then waits (a look every 30 s, at most 20
# min) until the screen is off or our app or the home screen is back with no
# new launcher START, and runs that app once more. Whatever the reason, a
# screenshot or view dump is only kept while our app, the permission box or
# the home screen is in front before and after it (and the dump holds no
# other app's view); otherwise s<N>.txt or ui-<N>.txt holds a one-line note
# instead.
#
# Safe taps. A view is tapped only when all of these hold:
#   - the container build is the resumed activity and holds the focus
#   - the view belongs to the container build
#   - its whole text or description, trimmed and lower-cased, is one of the
#     labels in SAFE below (exact, never a part)
#   - neither its own text nor any text on the screen names a payment (DENY)
# Android's permission box for our app gets "Only this time" (owner decision
# Q658); a box without that button (notifications) is closed with BACK, which
# answers nothing. Nothing outside our app is ever tapped.
#
# Columns of sweep.csv:
#   package, import, alive_end, same_pid, crash_lines, guest_killed, fps_avg,
#   fps_median, unimplemented, missing_libs, anr, first_error, taps, notes, out,
#   screen
#   - alive_end: the app's main process runs at the end and the last view
#     dump shows neither the container's own UI nor the home screen (the
#     container process outlives a guest that failed to start)
#   - same_pid: one main process from launch to end (no restart)
#   - crash_lines: FATAL/SIGSEGV/SIGABRT/Abort message/ANR lines and a
#     tombstone's " backtrace:" line of our processes in logcat (plus
#     tombstone lines naming our app); a bare "backtrace" is no crash (Facebook
#     apps load a libfbandroid_native_backtrace_backtrace.so)
#   - guest_killed: the first "guest killed" or "guest exited" line
#   - fps: from the app log's "gfx: eglSwapBuffers N" or "gfx: vkQueuePresentKHR
#     N" lines (same math as fps.sh; the counter with more samples wins). Only
#     the every-60th lines count: the counter also logs frames 1 to 3, and a
#     2 -> 3 step one frame apart read as 100 fps for a game that stopped
#     drawing after its third frame. Empty means fewer than 120 frames.
#   - unimplemented: "hle: unimplemented" names and JNIEnv entries
#   - missing_libs: library "X" not found, and sym:S for cannot locate symbol
#   - first_error: the launch error the container's UI shows ("picker: ..."),
#     else the first E/ line of this run's app log
#   - screen: what the last view dump shows: guest, picker (the container's
#     own UI), launcher, other (another app's window, or a note that it was
#     not dumped) or none (app_sweep_screen.py); owner-busy when the owner's
#     use of the phone stopped the row; exited when our app ended and the
#     platform put another app in front (alive_end is then no)
#
# What it changes on the phone: what import-apks.sh changes, the app's
# launches and force-stops, screenshots and view dumps under
# /data/local/tmp/open-tango32 (deleted again), and the taps above. Never su,
# never a prop, never a setting, never logcat -c, never an install.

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
[ -z "${APP_ID:-}" ] || { echo "app-sweep: APP_ID is now APP_PKG" >&2; exit 2; }
PKG=${APP_PKG:-dev.armbat.debug}
case "$PKG" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*) ;; *) echo "app-sweep: APP_PKG $PKG is not a container build" >&2; exit 2 ;; esac
case "$PKG" in *[!A-Za-z0-9._]*) echo "app-sweep: APP_PKG $PKG is not a package name" >&2; exit 2 ;; esac
# Each app's run under the lock and the import helpers drive the same phone and build.
export SERIAL APP_PKG=$PKG
D=$(cd "$(dirname "$0")" && pwd)
SELF="$D/$(basename "$0")"
IMPORT_APKS=${IMPORT_APKS:-$D/import-apks.sh}
IMPORT_OBB=${IMPORT_OBB:-$D/import-obb.sh}
LOGS=/sdcard/Android/data/$PKG/files/logs
TMPDIR_PHONE=/data/local/tmp/open-tango32
export LC_ALL=C.UTF-8

A() { adb -s "$SERIAL" "$@"; }
die() { echo "app-sweep: $*" >&2; exit 1; }

# Exact labels, lower case. English, then Vietnamese.
SAFE='accept
agree
i agree
ok
okay
continue
skip
not now
no thanks
no, thanks
later
close
only this time
play
start
tap to start
chấp nhận
đồng ý
tôi đồng ý
tiếp tục
bỏ qua
không phải bây giờ
để sau
không, cảm ơn
không cảm ơn
sau
đóng
chỉ lần này
chơi
bắt đầu
chạm để bắt đầu'
# A payment, sign-in or install word anywhere in the label blocks the tap; a
# payment word anywhere on the screen blocks every tap on that screen.
# (No backslashes: awk -v would eat them, so a dollar sign is written [$].)
DENY_LABEL='buy|purchase|pay|subscri|install|sign ?in|log ?in|login|[$]|€|£|₫|price|mua|thanh toán|đăng ký|cài đặt|đăng nhập|giá'
DENY_SCREEN='buy|purchase|pay|subscri|[$][0-9]|[0-9] ?₫|€|£|price|mua |thanh toán|giá'

# ---------------------------------------------------------------- one app --

in_front() {
    local top focus
    top=$(A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=')
    focus=$(A shell dumpsys window | tr -d '\r' | grep 'mCurrentFocus=' | tr '\n' ' ')
    case "$top" in *"$PKG/"*) ;; *) return 1 ;; esac
    case "$focus" in *NotificationShade*|*StatusBar*|*Keyguard*) return 1 ;; esac
    return 0
}

top_activity() {
    A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=' |
        sed -E 's/.* ([^ ]+\/[^ }]+).*/\1/'
}

main_pid() {
    A shell pidof "$PKG" 2>/dev/null | tr -d '\r' | awk '{print $1}'
}

phone_now() {
    A shell "date '+%m-%d %H:%M:%S.000'" | tr -d '\r'
}

# The home screen's package (HOME_PKG) and our app's uid (OUR_UID), once per
# process. A home screen that needs a chooser answers "android": then any
# package with "launcher" in its name counts as the home screen.
phone_ids() {
    [ -n "${OUR_UID:-}" ] && return 0
    HOME_PKG=$(A shell cmd package resolve-activity --brief -a android.intent.action.MAIN \
                   -c android.intent.category.HOME 2>/dev/null | tr -d '\r' | tail -1)
    HOME_PKG=${HOME_PKG%%/*}
    case "$HOME_PKG" in android|*[!A-Za-z0-9._]*) HOME_PKG="" ;; esac
    OUR_UID=$(pkg_uid "$PKG")
    OUR_UID=${OUR_UID:-none}
}

pkg_uid() {
    A shell cmd package list packages -U "$1" 2>/dev/null | tr -d '\r' |
        sed -nE "s/^package:${1//./\\.} uid:([0-9]+).*/\1/p" | head -1
}

# Whether a screen of package $1 may be captured: ours, the permission box or
# the home screen.
allowed_pkg() {
    case "$1" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*|*permissioncontroller*) return 0 ;; "") return 1 ;; esac
    if [ -n "$HOME_PKG" ]; then [ "$1" = "$HOME_PKG" ]; else case "$1" in *launcher*) return 0 ;; esac; return 1; fi
}

# The package in front, or nothing while the notification shade or the lock
# screen holds the focus (both show the owner's messages).
front_pkg() {
    local focus top
    focus=$(A shell dumpsys window | tr -d '\r' | grep 'mCurrentFocus=' | tr '\n' ' ')
    case "$focus" in *NotificationShade*|*StatusBar*|*Keyguard*) return 0 ;; esac
    top=$(top_activity)
    printf '%s\n' "${top%%/*}"
}

# ActivityTaskManager START lines since phone time $1.
starts_since() {
    A logcat -d -T "$1" -s ActivityTaskManager:I 2>/dev/null | tr -d '\r' | grep ' START u0 '
}

# Whether START lines on stdin hold a launcher icon tap: bnds= (the icon's
# bounds) from a uid that is neither the shell's nor our app's.
user_start() {
    grep ' bnds=' | grep -vE "from uid (2000|$OUR_UID)[ )]" | grep -q .
}

# Prints why and returns 0 when the owner is using the phone by hand since
# phone time $1 (see "The owner at the phone" above); prints why and returns
# 2 when another app is in front because ours ended: the launched main
# process $2 is no longer the one running ($3 is the main process now), or
# no activity of ours is left. No package names: the row's files must not
# say which of the owner's apps he opened.
owner_busy() {
    local starts acts top opened p uid
    starts=$(starts_since "$1")
    if printf '%s\n' "$starts" | user_start; then echo "an app was started from the home screen"; return 0; fi
    acts=$(A shell dumpsys activity activities | tr -d '\r')
    top=$(printf '%s\n' "$acts" | grep -m1 -E 'topResumedActivity=|mResumedActivity=' | sed -E 's/.* ([^ ]+\/[^ }]+).*/\1/')
    top=${top%%/*}
    [ -z "$top" ] && return 1
    allowed_pkg "$top" && return 1
    # A guest may open an outside app itself (a browser, the Play Store from
    # an ad): the platform logs that START with our uid. Only the apps it
    # opened, and what those opened in turn (the chooser, "android", opens the
    # browser), count; the owner may switch to his own app from there.
    opened=$(printf '%s\n' "$starts" | grep -E "from uid $OUR_UID[ )]|realCallingUid=$OUR_UID[ )]" |
                 grep -oE 'cmp=[^/ }]+' | sed 's/^cmp=//' | grep -v '^dev\.armbat' | sort -u)
    for p in $opened; do
        [ "$p" = "$top" ] && return 1
        uid=$(pkg_uid "$p")
        [ -n "$uid" ] && printf '%s\n' "$starts" | grep -E "from uid $uid[ )]" | grep -qF "cmp=$top/" && return 1
    done
    # Our app ended (crash, its own exit, a kill): the task behind it comes
    # forward by itself. run145 marked three such rows owner-busy, each time
    # with the app the phone showed before the sweep in front.
    if [ -z "$3" ] || [ "$3" != "$2" ]; then
        echo "our app's process ended and another app came forward"; return 2
    fi
    # The tasks' activities are the "* Hist #N: ActivityRecord{...}" lines
    # (other lines may still name a finished record). A dump without such
    # lines proves nothing, and the owner gets the benefit of the doubt.
    if printf '%s\n' "$acts" | grep -qE 'Hist +#[0-9]+: ActivityRecord\{' &&
       ! printf '%s\n' "$acts" | grep -E 'Hist +#[0-9]+: ActivityRecord\{' | grep -qF " u0 $PKG/"; then
        echo "our app closed its last activity and another app came forward"; return 2
    fi
    echo "another app is in front and our app did not open it"
    return 0
}

# Waits until the owner is done: the screen is off, or our app or the home
# screen is in front with no launcher START since the previous look. A look
# every 30 s, at most 20 min; returns 1 when he is still busy at the end.
wait_owner() {
    local since now i top back
    phone_ids
    since=$(phone_now)
    for (( i = 1; i <= 40; i++ )); do
        sleep 30
        now=$(phone_now)
        if A shell dumpsys power | grep -qE 'mWakefulness=(Asleep|Dozing)'; then
            echo "app-sweep: the screen is off; going on"; return 0
        fi
        top=$(top_activity); top=${top%%/*}
        case "$top" in
            ""|*permissioncontroller*) back=0 ;;
            *) back=0; allowed_pkg "$top" && back=1 ;;
        esac
        if [ "$back" = 1 ] && ! starts_since "$since" | user_start; then
            echo "app-sweep: our app or the home screen is back; going on"; return 0
        fi
        since=$now
    done
    echo "app-sweep: the owner still uses the phone after 20 min; going on"
    return 1
}

# Dumps the view tree to $1 on the computer; fails when uiautomator cannot.
dump_ui() {
    A shell "mkdir -p $TMPDIR_PHONE && uiautomator dump $TMPDIR_PHONE/sweep-ui.xml" >/dev/null 2>&1 || return 1
    A exec-out cat "$TMPDIR_PHONE/sweep-ui.xml" > "$1" 2>/dev/null
    A shell rm -f "$TMPDIR_PHONE/sweep-ui.xml" >/dev/null 2>&1
    [ -s "$1" ]
}

# Whether every view in dump $1 belongs to a package that may be captured (or
# to the system UI's bars).
dump_ours() {
    local p
    for p in $(grep -oE ' package="[^"]*"' "$1" | sort -u | sed -E 's/ package="([^"]*)"/\1/'); do
        [ "$p" = com.android.systemui ] || allowed_pkg "$p" || return 1
    done
}

# Screenshot s$1.png, kept only when a screen that may be captured is in
# front before and after it; else s$1.txt says why there is none.
shot() {
    local t=$1 f="$OUT/s$1.png"
    if allowed_pkg "$(front_pkg)"; then
        A exec-out screencap -p > "$f.part"
        if allowed_pkg "$(front_pkg)"; then mv "$f.part" "$f"; return; fi
        rm -f "$f.part"
    fi
    echo "== $t s: no screenshot: another app, the shade or the lock screen in front"
    echo "not taken: another app, the shade or the lock screen was in front" > "$OUT/s$t.txt"
}

# Prints "x y label" for the first safe view of package $2 in dump $1.
# Exit 1: nothing safe; exit 3: the screen names a payment.
pick_safe() {
    awk -v pkg="$2" -v safe="$SAFE" -v deny_label="$DENY_LABEL" -v deny_screen="$DENY_SCREEN" '
        function attr(rec, name,    p, rest) {
            p = index(rec, " " name "=\"")
            if (p == 0) return ""
            rest = substr(rec, p + length(name) + 3)
            return substr(rest, 1, index(rest, "\"") - 1)
        }
        function norm(s) {
            gsub(/&amp;/, "\\&", s); gsub(/&quot;/, "\"", s); gsub(/&#39;|&apos;/, "'"'"'", s)
            gsub(/[ \t\r\n]+/, " ", s); sub(/^ /, "", s); sub(/ $/, "", s)
            return tolower(s)
        }
        BEGIN {
            RS = "<node "
            n = split(safe, s, "\n")
            for (i = 1; i <= n; i++) ok[s[i]] = 1
        }
        NR > 1 {
            text = norm(attr($0, "text")); desc = norm(attr($0, "content-desc"))
            if (text ~ deny_screen || desc ~ deny_screen) paid = 1
            if (attr($0, "package") != pkg || pick != "") next
            label = (text in ok) ? text : ((desc in ok) ? desc : "")
            if (label == "" || text ~ deny_label || desc ~ deny_label) next
            if (attr($0, "enabled") == "false") next
            b = attr($0, "bounds")
            gsub(/[\[\]]/, " ", b); gsub(/,/, " ", b); split(b, v, " ")
            if (v[3] <= v[1] || v[4] <= v[2]) next
            pick = sprintf("%d %d %s", (v[1] + v[3]) / 2, (v[2] + v[4]) / 2, label)
        }
        END {
            if (paid) exit 3
            if (pick == "") exit 1
            print pick
        }' "$1"
}

# Prints "x y" of the permission box button: allow_one_time for "Only this
# time", or "back" when the box for our app has no such button.
pick_permission() {
    awk '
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
            if (!ours) exit 1
            if (b == "") { print "back"; exit 0 }
            gsub(/[\[\]]/, " ", b); gsub(/,/, " ", b); split(b, v, " ")
            if (v[3] <= v[1] || v[4] <= v[2]) exit 1
            printf "%d %d\n", (v[1] + v[3]) / 2, (v[2] + v[4]) / 2
        }' "$1"
}

# One look at the screen at second $1: dump it, maybe tap once. Nothing is
# dumped while a screen that may not be captured is in front.
ui_pass() {
    local t=$1 xml="$OUT/ui-$1.xml" top pick rc x y
    top=$(top_activity)
    if ! allowed_pkg "$(front_pkg)"; then
        echo "== $t s: another app, the shade or the lock screen in front (top ${top:-?}); no view dump"
        echo "not dumped: another app, the shade or the lock screen was in front" > "$OUT/ui-$t.txt"
        case "$top" in ""|*"$PKG/"*) ;; *) case " $NOTES " in *" left:$top "*) ;; *) NOTES="$NOTES left:$top" ;; esac ;; esac
        return
    fi
    if ! dump_ui "$xml.part"; then
        rm -f "$xml.part"
        echo "== $t s: no view dump (top $(top_activity))"
        return
    fi
    if ! allowed_pkg "$(front_pkg)" || ! dump_ours "$xml.part"; then
        rm -f "$xml.part"
        echo "== $t s: view dump dropped: another app came in front"
        echo "not kept: another app came in front during the dump" > "$OUT/ui-$t.txt"
        return
    fi
    mv "$xml.part" "$xml"
    top=$(top_activity)
    case "$top" in
        *permissioncontroller*)
            pick=$(pick_permission "$xml") || { echo "== $t s: permission box not ours"; return; }
            [ "$NOTAPS" = 1 ] && { echo "== $t s: permission box (no taps)"; return; }
            case "$(top_activity)" in *permissioncontroller*) ;; *) echo "== $t s: permission box went away"; return ;; esac
            if [ "$pick" = back ]; then
                A shell input keyevent KEYCODE_BACK
                echo "== $t s: closed permission box with BACK"; TAPS="$TAPS back@$t"
            else
                A shell input tap $pick
                echo "== $t s: permission: only this time"; TAPS="$TAPS only-this-time@$t"
            fi
            return ;;
        *"$PKG/"*) ;;
        *)
            echo "== $t s: another app on top: $top"
            case " $NOTES " in *" left:$top "*) ;; *) NOTES="$NOTES left:$top" ;; esac
            return ;;
    esac
    pick=$(pick_safe "$xml" "$PKG"); rc=$?
    case $rc in
        3) echo "== $t s: payment words on screen, no tap"; return ;;
        0) ;;
        *) return ;;
    esac
    [ "$NOTAPS" = 1 ] && { echo "== $t s: would tap '${pick#* * }' (no taps)"; return; }
    x=${pick%% *}; y=${pick#* }; y=${y%% *}
    in_front || { echo "== $t s: app left the front before the tap"; return; }
    A shell input tap "$x" "$y"
    echo "== $t s: tapped '${pick#* * }' at $x,$y"
    TAPS="$TAPS ${pick#* * }@$t"
}

# Lines of the app's own log files that belong to the pids in $1 (space
# separated): a file holds one section per process start, each opened by
# "======== armbat <ver> pid=<pid> <date> ========". Each stream (current,
# slotN) rotates to <stream>.1.log .. <stream>.4.log, so its files are read
# oldest first and a section may run on from one file into the next.
own_log() {
    local files=() f stream i
    for stream in current $(ls "$OUT/app-logs" 2>/dev/null | sed -nE 's/^(slot[0-9]+)\.log$/\1/p' | sort -u); do
        for i in 9 8 7 6 5 4 3 2 1; do
            [ -f "$OUT/app-logs/$stream.$i.log" ] && files+=("$OUT/app-logs/$stream.$i.log")
        done
        [ -f "$OUT/app-logs/$stream.log" ] && files+=("$OUT/app-logs/$stream.log")
    done
    [ ${#files[@]} -gt 0 ] || return 0
    awk -v pids=" $1 " '
        FNR == 1 {
            stream = FILENAME; sub(/.*\//, "", stream); sub(/(\.[0-9]+)?\.log$/, "", stream)
            if (stream != last) keep = 0
            last = stream
        }
        /^======== armbat .* pid=[0-9]+ / {
            match($0, /pid=[0-9]+/); p = substr($0, RSTART + 4, RLENGTH - 4)
            keep = index(pids, " " p " ") > 0
        }
        keep' "${files[@]}"
}

csv() {
    local out="" v
    for v in "$@"; do
        v=${v//$'\r'/}; v=${v//$'\n'/ }; v=${v//\"/\"\"}
        out="$out${out:+,}\"$v\""
    done
    printf '%s\n' "$out"
}

run_one() {
    local gpkg=$1 dir=$2 csvfile=$3 secs=$4
    OUT=$5
    TAPS=""; NOTES=""
    mkdir -p "$OUT"
    exec 3>&1 > "$OUT/run.log" 2>&1
    echo "== $gpkg from $dir ($(date '+%F %T'))"
    local import=ok pid0="" pid pids="" t next shots s1 s2 s3 t0 started now busy="" gone="" why rc watch
    A shell am force-stop "$PKG"
    if A shell dumpsys power | grep -q 'mWakefulness=Asleep'; then A shell input keyevent KEYCODE_WAKEUP; sleep 1; echo "== woke screen"; fi
    if A shell dumpsys window | grep -q 'isKeyguardShowing=true'; then
        if A shell dumpsys trust | grep -q 'deviceLocked=0'; then
            A shell input swipe 540 2000 540 600 250; sleep 1; echo "== swiped lock screen"
        else
            echo "== PIN lock showing: cannot run"
            csv "$gpkg" "pin-locked" "" "" "" "" "" "" "" "" "" "" "" "" "$OUT" >> "$csvfile"
            exec 1>&3 3>&-; echo "$gpkg: PIN lock showing, stopped"; return 5
        fi
    fi
    if ! SERIAL=$SERIAL bash "$IMPORT_APKS" "$gpkg" "$dir" > "$OUT/import.log" 2>&1; then
        import="failed: $(grep -v '^== ' "$OUT/import.log" | tail -1 | cut -c1-160)"
        echo "== import $import"
        csv "$gpkg" "$import" "" "" "" "" "" "" "" "" "" "" "" "" "$OUT" >> "$csvfile"
        A shell am force-stop "$PKG"
        exec 1>&3 3>&-; echo "$gpkg: import failed"; return 0
    fi
    tail -2 "$OUT/import.log"
    if ls "$dir"/obb/*.obb >/dev/null 2>&1; then
        if ! SERIAL=$SERIAL bash "$IMPORT_OBB" "$dir"/obb/*.obb > "$OUT/import-obb.log" 2>&1; then
            import="obb failed: $(grep -v '^== ' "$OUT/import-obb.log" | tail -1 | cut -c1-160)"
            echo "== import $import"
            csv "$gpkg" "$import" "" "" "" "" "" "" "" "" "" "" "" "" "$OUT" >> "$csvfile"
            A shell am force-stop "$PKG"
            exec 1>&3 3>&-; echo "$gpkg: obb import failed"; return 0
        fi
        tail -1 "$OUT/import-obb.log"
        NOTES="$NOTES obb:$(ls "$dir"/obb/*.obb | wc -l)"
    fi
    phone_ids
    t0=$(phone_now)
    A shell am start -W -n "$PKG/dev.armbat.MainActivity" -e launch "$gpkg"
    started=$(date +%s)
    for _ in 1 2 3 4 5; do pid0=$(main_pid); [ -n "$pid0" ] && break; sleep 1; done
    pids="$pid0"
    echo "== pid after launch: ${pid0:-none}"
    # Screenshots at 20/50/90 of 90 s, scaled to --secs.
    s1=$(( secs * 20 / 90 / 10 * 10 )); s2=$(( secs * 50 / 90 / 10 * 10 )); s3=$secs
    shots=" $s1 $s2 $s3 "
    for (( t = 10; t <= secs; t += 10 )); do
        now=$(date +%s); next=$(( started + t ))
        [ "$now" -lt "$next" ] && sleep $(( next - now ))
        pid=$(main_pid)
        echo "== $t s: pid ${pid:-none}"
        [ -n "$pid" ] && case " $pids " in *" $pid "*) ;; *) pids="$pids $pid" ;; esac
        # The process whose end means "our app ended": the launched one, or
        # the first one seen when it was slow to show.
        watch=${pid0:-${watch:-$pid}}
        why=$(owner_busy "$t0" "$watch" "$pid"); rc=$?
        if [ $rc -eq 0 ]; then
            busy=$why
            echo "== $t s: owner-busy: $busy; row stopped, nothing more captured"
            break
        fi
        if [ $rc -eq 2 ]; then
            gone=$why
            echo "== $t s: exited: $gone; row stopped, nothing more captured"
            break
        fi
        case "$shots" in *" $t "*) shot "$t" ;; esac
        ui_pass "$t"
    done
    pid=$(main_pid)
    echo "== pid at end: ${pid:-none}"
    A logcat -d -T "$t0" > "$OUT/logcat.txt"
    # Every process of ours that started in this run (guest services run in
    # processes of their own).
    pids="$pids $(sed -nE 's/.*Start proc ([0-9]+):dev\.armbat\.debug[:/ ].*/\1/p' "$OUT/logcat.txt" | tr '\n' ' ')"
    mkdir -p "$OUT/app-logs"
    local f
    for f in $(A shell "ls $LOGS" 2>/dev/null | tr -d '\r'); do
        case "$f" in
            current.log|current.[0-9].log|slot*.log) A pull "$LOGS/$f" "$OUT/app-logs/$f" >/dev/null 2>&1 ;;
        esac
    done
    A shell am force-stop "$PKG"
    exec 1>&3 3>&-

    # ------------------------------------------------------------ the row --
    local own alive same crash killed fps avg med unimpl missing anr firsterr
    own=$(own_log "$pids")
    printf '%s\n' "$own" > "$OUT/app-log-this-run.txt"
    alive=no; [ -n "$pid" ] && alive=yes
    same=no; [ -n "$pid0" ] && [ "$pid" = "$pid0" ] && same=yes
    # logcat -v threadtime: date time pid tid level tag: message. The
    # container's "signals: SIGSEGV handler at" startup line is not a crash.
    awk -v pids=" $pids " '
        { ours = index(pids, " " $3 " ") > 0 }
        / F DEBUG / && /dev\.armbat\.debug/ { tomb = 1 }
        /signals: SIG[A-Z]+ handler at/ { next }
        /FATAL|SIGSEGV|SIGABRT|Abort message| backtrace:|ANR in/ {
            if (ours || /dev\.armbat\.debug/) print
            else if ($5 == "F" && $6 ~ /^DEBUG/) d[++nd] = $0
        }
        END { if (tomb) for (i = 1; i <= nd; i++) print d[i] }' "$OUT/logcat.txt" > "$OUT/crash.txt"
    crash=$(wc -l < "$OUT/crash.txt" | tr -d ' ')
    killed=$(printf '%s\n' "$own" | grep -m1 -oE '(signal: guest killed by .*|guest exited code .*)' | cut -c1-200)
    fps=$(printf '%s\n' "$own" | grep -hE "gfx: (eglSwapBuffers|vkQueuePresentKHR) [0-9]+$" | awk '
        {k=$(NF-1); split($2,t,":"); s=t[1]*3600+t[2]*60+t[3]; n=$NF; if (n < 60) next
         if (ps[k] && s>ps[k] && n>pn[k]) {f=(n-pn[k])/(s-ps[k]); c[k]++; sum[k]+=f; v[k, c[k]]=f} ps[k]=s; pn[k]=n}
        END {for (k in c) if (b == "" || c[k] > c[b]) b=k; if (b == "") exit
             for (i = 1; i <= c[b]; i++) w[i]=v[b, i]; asort(w); printf "%.1f %.1f\n", sum[b]/c[b], w[int(c[b]/2)+1]}')
    avg=${fps% *}; med=${fps#* }
    unimpl=$( { printf '%s\n' "$own" | grep -oE 'hle: unimplemented [A-Za-z0-9_]+' | awk '{print $3}'
                printf '%s\n' "$own" | grep -oE 'jni: unimplemented JNIEnv entry #[0-9]+' | awk '{print "JNIEnv" $NF}'; } |
              sort -u | tr '\n' ' ' | sed 's/ $//')
    # From the app's own log only: the host's nativeloader logs a "not found"
    # for every guest library a Java System.loadLibrary hands to the container.
    missing=$(printf '%s\n' "$own" |
              grep -oE 'library "[^"]+" not found|cannot locate symbol "[^"]+"' |
              sed -E 's/library "([^"]+)" not found/\1/; s/cannot locate symbol "([^"]+)"/sym:\1/' |
              sort -u | tr '\n' ' ' | sed 's/ $//')
    anr=no; grep -qE 'ANR in dev\.armbat\.debug|am_anr.*dev\.armbat\.debug' "$OUT/logcat.txt" && anr=yes
    # The guest's own E/Guest lines start with linker notes (unsupported
    # DT_FLAGS_1 bits, split over several lines), so another tag's error wins
    # and an E/Guest line is only the fallback.
    firsterr=$(printf '%s\n' "$own" | awk '
        $3 ~ /^E\// && $3 !~ /^E\/Guest/ { print; found = 1; exit }
        $3 ~ /^E\/Guest/ && guest == "" && !/linker|armbat_boot|DT_FLAGS|^[^ ]+ [^ ]+ E\/Guest +tid=[0-9]+ [^ ]+ +0x[0-9a-f]+$/ { guest = $0 }
        END { if (!found && guest != "") print guest }' | cut -c1-240)
    # Two GL contexts in use at once: the GL binding cache is per container.
    printf '%s\n' "$own" | grep -q 'gles: multi-context' && NOTES="$NOTES multi-context"
    local screen pickerr
    IFS=$'\t' read -r screen pickerr < <(python3 "$D/app_sweep_screen.py" "$OUT" "$PKG")
    case "$screen" in picker|launcher) alive=no ;; esac
    [ -n "$pickerr" ] && firsterr="picker: $(printf '%s' "$pickerr" | cut -c1-232)"
    [ -n "$gone" ] && { alive=no; screen=exited; NOTES="$NOTES exited:$gone"; }
    [ -n "$busy" ] && { screen=owner-busy; NOTES="$NOTES owner-busy:$busy"; }
    csv "$gpkg" "$import" "$alive" "$same" "$crash" "$killed" "$avg" "$med" "$unimpl" "$missing" "$anr" \
        "$firsterr" "${TAPS# }" "${NOTES# }" "$OUT" "$screen" >> "$csvfile"
    echo "$gpkg: alive=$alive screen=${screen:--} same_pid=$same crash=$crash anr=$anr fps=${avg:--} taps=[${TAPS# }] killed=${killed:--}"
    # 6: the owner's use of the phone spoiled the row; the sweep waits for him
    # and runs the app again.
    [ -n "$busy" ] && return 6
    return 0
}

# ------------------------------------------------------------- the sweep --

# Rows of package $1 in CSV $2 that count as done: csv() quotes every field,
# so the first one is exactly "<package>" and the last one the screen. A
# pin-locked row ran nothing; an owner-busy row was cut short by the owner.
rows_done() {
    awk -F, -v p="\"$1\"" '$1 == p && $2 != "\"pin-locked\"" && $NF != "\"owner-busy\"" { n++ } END { print n + 0 }' "$2"
}

if [ "${1:-}" = "--one" ]; then
    # Internal: one app, already under the lock.
    shift
    NOTAPS=$1; shift
    run_one "$@"
    exit $?
fi

if [ "${1:-}" = "--row" ]; then
    # Internal: one app under the lock, with the row timeout. timeout runs the
    # app's run in a process group of its own and signals the whole group, so
    # its adb and sleep children end with it; this wrapper stays to clean up.
    # Arguments: row-timeout, then the --one arguments (notaps package dir
    # csv secs out).
    shift
    rowt=$1; shift
    gpkg=$2; csvfile=$4; out=$6
    before=$(rows_done "$gpkg" "$csvfile")
    timeout -k 30 "$rowt" bash "$SELF" --one "$@"
    rc=$?
    if [ $rc -eq 124 ] || [ $rc -eq 137 ]; then
        A shell am force-stop "$PKG"
        if [ "$(rows_done "$gpkg" "$csvfile")" -eq "$before" ]; then
            csv "$gpkg" "row timeout after $rowt s" "" "" "" "" "" "" "" "" "" "" "" "" "$out" >> "$csvfile"
        fi
        echo "$gpkg: row timeout after $rowt s; force-stopped"
        exit 0
    fi
    exit $rc
fi

if [ "${1:-}" = "--wait-owner" ]; then
    # Internal: wait_owner under the lock.
    wait_owner
    exit 0
fi

APKS=""; LIST=""; OUTROOT=""; SECS=90; ROWT=""; NOTAPS=0; ONLY=()
while [ $# -gt 0 ]; do
    case "$1" in
        --apks) [ $# -ge 2 ] || die "--apks needs a folder"; APKS=$2; shift 2 ;;
        --list) [ $# -ge 2 ] || die "--list needs a file"; LIST=$2; shift 2 ;;
        --out) [ $# -ge 2 ] || die "--out needs a folder"; OUTROOT=$2; shift 2 ;;
        --secs) [ $# -ge 2 ] && [ "$2" -ge 10 ] 2>/dev/null || die "--secs needs a number >= 10"; SECS=$2; shift 2 ;;
        --row-timeout) [ $# -ge 2 ] && [ "$2" -ge 60 ] 2>/dev/null || die "--row-timeout needs a number >= 60"; ROWT=$2; shift 2 ;;
        --no-taps) NOTAPS=1; shift ;;
        -h|--help) sed -n '2,/^set -u/p' "$0" | sed '$d'; exit 0 ;;
        -*) die "unknown option $1" ;;
        *) ONLY+=("$1"); shift ;;
    esac
done
[ -n "$APKS" ] && [ -d "$APKS" ] || die "--apks <folder> is required"
APKS=$(cd "$APKS" && pwd)
[ -n "${PHONE_LOCK:-}" ] || die "set PHONE_LOCK to the shared phone lock file"
[ -f "$IMPORT_APKS" ] || die "no $IMPORT_APKS"
command -v flock >/dev/null || die "flock is missing"
command -v timeout >/dev/null || die "timeout is missing"
command -v python3 >/dev/null || die "python3 is missing (app_sweep_screen.py reads the view dumps)"
ROWT=${ROWT:-$(( SECS + 1800 ))}
OUTROOT=${OUTROOT:-./sweep-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$OUTROOT" || die "cannot make $OUTROOT"
OUTROOT=$(cd "$OUTROOT" && pwd)

pkgs=()
if [ ${#ONLY[@]} -gt 0 ]; then
    pkgs=("${ONLY[@]}")
elif [ -n "$LIST" ]; then
    [ -f "$LIST" ] || die "no $LIST"
    while IFS= read -r p; do
        case " ${pkgs[*]-} " in *" $p "*) ;; *) pkgs+=("$p") ;; esac
    done < <(grep -v '^[[:space:]]*#' "$LIST" | grep -oE '[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z0-9_]+)+' |
             while IFS= read -r tok; do [ -d "$APKS/$tok" ] && echo "$tok"; done)
else
    for d in "$APKS"/*/; do
        [ -d "$d" ] && pkgs+=("$(basename "$d")")
    done
fi
[ ${#pkgs[@]} -gt 0 ] || die "no packages to run"

CSV="$OUTROOT/sweep.csv"
[ -f "$CSV" ] || echo 'package,import,alive_end,same_pid,crash_lines,guest_killed,fps_avg,fps_median,unimplemented,missing_libs,anr,first_error,taps,notes,out,screen' > "$CSV"
already=0
for gpkg in "${pkgs[@]}"; do
    [ "$(rows_done "$gpkg" "$CSV")" -gt 0 ] && already=$((already + 1))
done
echo "app-sweep: ${#pkgs[@]} app(s), $already already in $CSV; ${SECS} s each, at most ${ROWT} s per app; results in $OUTROOT"
for gpkg in "${pkgs[@]}"; do
    case "$gpkg" in *[!A-Za-z0-9._]*|'') echo "$gpkg: not a package name, skipped"; continue ;; esac
    if [ "$(rows_done "$gpkg" "$CSV")" -gt 0 ]; then
        echo "$gpkg: already in sweep.csv, skipped"
        continue
    fi
    dir="$APKS/$gpkg"
    if [ ! -d "$dir" ] || ! ls "$dir"/*.apk >/dev/null 2>&1; then
        echo "$gpkg: no .apk in $dir, skipped"
        csv "$gpkg" "no apk" "" "" "" "" "" "" "" "" "" "" "" "" "" >> "$CSV"
        continue
    fi
    # An owner-busy row (6): wait for the owner under the lock, so no other
    # phone job starts while he holds the phone, then run the app once more.
    for try in 1 2; do
        out="$OUTROOT/$gpkg"
        [ -e "$out" ] && out="$out-$(date +%H%M%S)"
        flock -o "$PHONE_LOCK" bash "$SELF" --row "$ROWT" "$NOTAPS" "$gpkg" "$dir" "$CSV" "$SECS" "$out"
        rc=$?
        [ $rc -eq 5 ] && die "the phone is PIN-locked; stopped before $gpkg"
        [ $rc -eq 6 ] || break
        echo "$gpkg: the owner is using the phone; waiting (at most 20 min)"
        flock -o "$PHONE_LOCK" bash "$SELF" --wait-owner
        [ "$try" = 1 ] && echo "$gpkg: running it once more"
    done
done
echo "app-sweep: done; $CSV"
echo "summary: python3 $D/app-sweep-summary.py $CSV"

#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: the long play test. Plays one 32-bit game inside the debug app
# for N minutes with gentle scripted taps and logs how it holds up: one CSV row
# a minute, a screenshot every 10 minutes, and a summary at the end. Runs on
# the computer the phone is plugged into; talks to the phone only through adb.
#
#   soak.sh <apk | folder of split APKs> <package> <minutes> [tap file]
#
# Env:
#   PHONE_LOCK     required: the lock file every phone user shares. The whole
#                  run holds it (`flock -o`), so no other phone job starts in
#                  the middle. adb's server is started before the lock is taken
#                  (a server started under the lock would keep it forever).
#   SERIAL         default: the one attached phone
#   APP_PKG        the container build to drive (default dev.armbat.debug; a
#                  tagged build is dev.armbat.debug.<tag>, the release build
#                  dev.throwback32); passed on with SERIAL to import-apks.sh
#                  and tap.sh
#   OUT            result folder (default ./soak-<package>-<date>-<time>)
#   NO_IMPORT=1    the game is already in the app's library: launch only
#   LAUNCH_EXTRAS  more `am start` arguments, e.g. RetroArch's core and ROM
#   SWITCHES       debug switches for this run, "name[=value] ...", e.g.
#                  "debug.armbat.vulkan": each is written to the app's switch
#                  folder before the launch and deleted at the end (made
#                  readable for all: adb's shell makes it shell:ext_data_rw
#                  0660, which the app's own uid cannot read)
#   IMPORT_APKS    default import-apks.sh next to this script
#   TAP            default tap.sh next to this script
#   TIMEOUT        import wait in seconds, passed to import-apks.sh
#
# Tap file: one entry per line, `#` starts a comment. Only points given as
# fractions 0..1 of the screen or of the guest's canvas; no text taps, no
# permission answers. tap.sh taps only while the container build is in front and
# holds the focus, so nothing outside our app is ever touched. Pick points on
# the play field only: never a purchase, ad, sign-in or confirm button.
#   wait <s>                    periodic taps start <s> s after the launch
#   at <s> <tap>                one tap at <s> s after the launch (start
#                               screens)
#   every <s>[+<o>] <tap>       a tap every <s> s (at least 2), the first one
#                               <o> s after `wait`
#   game-activity <class>       one more guest activity that is the game's own
#                               (see the ad guard)
#   <tap> is: [hold=<ms>] screen <fx> <fy> | [hold=<ms>] guest <fx> <fy> |
#             swipe <fx1> <fy1> <fx2> <fy2>
#
# The ad guard: before every tap and every minute, the guest's activity in
# front is read from the app log's newest "guest activity shown: <class>" line
# (the container writes one each time an activity becomes the visible one,
# also when a finished one uncovers the one below). The game's own activities
# are the ones shown in the first max(wait, 60) s that do not look like an ad,
# web page or store page (AD_PKG_RE, AD_CLASS_RE), plus `game-activity` lines.
# While an ad, web or store activity is in front, no tap goes in at all: it
# gets BACK instead (one per 5 s, 6 at most per activity), and "ad closed"
# goes into the minute's note once the game is back. Any other unknown
# activity is only noted (BACK could quit the game) and taps go on. Play Store
# or a browser in front of our app (an ad's Install or link button) gets BACK
# at the next refused tap or the next minute. The CSV's guest_activity column
# says game/ad/other.
#
# Every minute (samples.csv): the app's main pid (and whether it changed),
# whether our app is in front, screen state, fps over that minute from the app
# log's "gfx: eglSwapBuffers N" / "gfx: vkQueuePresentKHR N" counters (the
# lines fps.sh reads; every presented frame counts, menus and loading screens
# too), fps of our surface from SurfaceFlinger's frame times (for games whose
# Java side swaps buffers, where the counter sees nothing; every layer of our
# app is tried and the busiest wins, the layer list goes to sf-layers.txt),
# PSS/RSS from `dumpsys meminfo` of the main process and all its slot
# processes, threads and open fds of the main process with the fds counted
# by kind (fd_kinds: socket, pipe, sync_file fence, dmabuf, other anon_inode,
# memfd, /dev, file), thermal status and temperatures from
# `dumpsys thermalservice`, battery temperature, crash lines new in logcat,
# guest-handled faults, the taps done/refused, and the guest activity in
# front (game:<name> or other:<name>). Logcat streams to
# logcat.txt from the launch on (`logcat -T`, never `-c`). Screenshots at
# minute 1, every 10 minutes and at the end. At the start and the end,
# tango.txt records each of our processes' executable and how many of its
# mappings name Tango or a 32-bit platform library (the proof that Tango and
# the 32-bit driver stay out of our processes), and the names of the mappings
# that matched "tango", so a hit can be checked by eye. The run ends early
# when the app is gone for two samples in a row or a PIN lock shows. Then
# soak-summary.py writes summary.md: fps over time, memory growth slope, pid
# changes, crashes, thermals, ads closed.
#
# What it changes on the phone: what import-apks.sh changes, the switch files
# named in SWITCHES (deleted at the end), the app's launch and force-stop,
# screenshots (piped, nothing stored on the phone), the taps above, waking the
# screen and swiping away a lock screen without a PIN, BACK on Android's
# permission box for our app (it answers nothing), BACK on a guest ad, web or
# store activity, and BACK on Play Store or a browser in front of our
# app. Never su, never a prop, never a setting, never logcat -c, never an
# install.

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
[ -z "${APP_ID:-}" ] || { echo "soak: APP_ID is now APP_PKG" >&2; exit 2; }
PKG=${APP_PKG:-dev.armbat.debug}
case "$PKG" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*) ;; *) echo "soak: APP_PKG $PKG is not a container build" >&2; exit 2 ;; esac
case "$PKG" in *[!A-Za-z0-9._]*) echo "soak: APP_PKG $PKG is not a package name" >&2; exit 2 ;; esac
# The run under the lock, import-apks.sh and tap.sh drive the same phone and build.
export SERIAL APP_PKG=$PKG
D=$(cd "$(dirname "$0")" && pwd)
SELF="$D/$(basename "$0")"
IMPORT_APKS=${IMPORT_APKS:-$D/import-apks.sh}
TAP=${TAP:-$D/tap.sh}
LOGS=/sdcard/Android/data/$PKG/files/logs
SW=$LOGS/switches
export LC_ALL=C.UTF-8

A() { adb -s "$SERIAL" "$@" < /dev/null; }
die() { echo "soak: $*" >&2; exit 1; }
usage() { die "usage: $0 <apk | folder of APKs> <package> <minutes> [tap file]"; }

# ------------------------------------------------------------- the tap file --

is_fraction() { [[ $1 =~ ^(0|1|0?\.[0-9]+|1\.0+)$ ]]; }
is_int() { [[ $1 =~ ^[0-9]+$ ]]; }

# Fills T_KIND/T_PERIOD/T_OFF/T_HOLD/T_ARGS and TAPWAIT; dies on a bad line.
TAPWAIT=0
GAME_ACTS=""
T_KIND=(); T_PERIOD=(); T_OFF=(); T_HOLD=(); T_ARGS=()
load_taps() {
    local file=$1 line no=0 kind when hold mode n
    set -f
    while IFS= read -r line || [ -n "$line" ]; do
        no=$((no + 1))
        line=${line%%#*}
        # shellcheck disable=SC2086
        set -- $line
        [ $# -eq 0 ] && continue
        case "$1" in
            wait) [ $# -eq 2 ] && is_int "$2" || die "$file:$no: wait <seconds>"; TAPWAIT=$2; continue ;;
            game-activity) [ $# -eq 2 ] && [[ $2 =~ ^[A-Za-z0-9_.\$]+$ ]] || die "$file:$no: game-activity <class>"; GAME_ACTS="$GAME_ACTS $2"; continue ;;
            at|every) [ $# -ge 4 ] || die "$file:$no: too short" ;;
            *) die "$file:$no: unknown entry '$1'" ;;
        esac
        kind=$1; when=$2; shift 2
        hold=0
        case "$1" in hold=*) hold=${1#hold=}; is_int "$hold" || die "$file:$no: hold=<ms>"; shift ;; esac
        mode=${1:-}; shift
        case "$mode" in
            screen|guest) n=2 ;;
            swipe) n=4; [ "$hold" = 0 ] || die "$file:$no: hold does not go with swipe" ;;
            *) die "$file:$no: '$mode': only screen, guest and swipe taps" ;;
        esac
        [ $# -eq "$n" ] || die "$file:$no: $mode takes $n fractions"
        for f in "$@"; do is_fraction "$f" || die "$file:$no: '$f' is not a fraction 0..1"; done
        n=${#T_KIND[@]}
        T_KIND[n]=$kind; T_HOLD[n]=$hold; T_ARGS[n]="$mode $*"
        if [ "$kind" = at ]; then
            is_int "$when" || die "$file:$no: at <seconds>"
            T_PERIOD[n]=0; T_OFF[n]=$when
        else
            [[ $when =~ ^([0-9]+)(\+([0-9]+))?$ ]] || die "$file:$no: every <s>[+<offset>]"
            T_PERIOD[n]=${BASH_REMATCH[1]}; T_OFF[n]=${BASH_REMATCH[3]:-0}
            [ "${T_PERIOD[n]}" -ge 2 ] || die "$file:$no: every needs at least 2 s"
        fi
    done < "$file"
    set +f
}

# ------------------------------------------------------------ before the lock --

if [ "${1:-}" != "--locked" ]; then
    [ $# -ge 3 ] && [ $# -le 4 ] || usage
    [ -e "$1" ] || die "no $1"
    [[ $2 =~ ^[A-Za-z0-9._]+$ ]] || die "$2: not a package name"
    is_int "$3" && [ "$3" -ge 1 ] || die "$3: minutes must be a whole number >= 1"
    [ $# -lt 4 ] || [ -f "$4" ] || die "no tap file $4"
    [ $# -lt 4 ] || load_taps "$4"
    [ -n "${PHONE_LOCK:-}" ] || die "set PHONE_LOCK to the shared phone lock file"
    command -v flock >/dev/null || die "flock is missing"
    [ -f "$TAP" ] || die "no $TAP"
    [ "${NO_IMPORT:-0}" = 1 ] || [ -f "$IMPORT_APKS" ] || die "no $IMPORT_APKS"
    [ -f "$D/soak-summary.py" ] || die "no $D/soak-summary.py"
    OUT=${OUT:-./soak-$2-$(date +%Y%m%d-%H%M%S)}
    mkdir -p "$OUT/shots" || die "cannot make $OUT"
    OUT=$(cd "$OUT" && pwd)
    export OUT
    APK=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
    adb start-server >/dev/null 2>&1
    echo "soak: $2 for $3 min, results in $OUT (waiting for $PHONE_LOCK)"
    exec flock -o "$PHONE_LOCK" bash "$SELF" --locked "$APK" "$2" "$3" ${4:+"$(cd "$(dirname "$4")" && pwd)/$(basename "$4")"}
fi

# ------------------------------------------------------------- under the lock --

shift
APK=$1; GPKG=$2; MINUTES=$3; TAPFILE=${4:-}
[ -n "$TAPFILE" ] && load_taps "$TAPFILE"
exec > >(tee -a "$OUT/run.log") 2>&1
CSV=$OUT/samples.csv
META=$OUT/meta.txt
note() { echo "$(date +%T) $*"; NOTE="$NOTE${NOTE:+; }$*"; }
meta() { printf '%s=%s\n' "$1" "$2" >> "$META"; }

LCPID=""; SWITCHED=""; ENDED=""
switches_off() {
    local s
    for s in $SWITCHED; do A shell "rm -f $SW/$s"; done
    SWITCHED=""
}
cleanup() {
    [ -n "$LCPID" ] && kill "$LCPID" 2>/dev/null
    LCPID=""
    switches_off
}
trap 'cleanup' EXIT
trap 'ENDED="interrupted"' INT TERM

# Our main-process pids, sorted (a guest fork can add a second process of the
# same name).
main_pids() { A shell pidof "$PKG" 2>/dev/null | tr -d '\r' | tr ' ' '\n' | grep -E '^[0-9]+$' | sort -n | xargs; }
# "pid name" for our main and slot processes.
our_procs() { A shell ps -A -o PID,NAME 2>/dev/null | tr -d '\r' | awk -v p="$PKG" '$2 == p || index($2, p ":") == 1 { print $1, $2 }'; }

in_front() {
    local top focus
    top=$(A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=')
    focus=$(A shell dumpsys window | tr -d '\r' | grep 'mCurrentFocus=' | tr '\n' ' ')
    case "$top" in *"$PKG/"*) ;; *) return 1 ;; esac
    case "$focus" in *NotificationShade*|*StatusBar*|*Keyguard*) return 1 ;; esac
    return 0
}

# Wakes the screen and swipes away a lock screen without a PIN.
# Prints asleep/awake; returns 5 on a PIN lock.
wake() {
    local state=awake
    if A shell dumpsys power | grep -q 'mWakefulness=Asleep'; then
        A shell input keyevent KEYCODE_WAKEUP; sleep 1; state=asleep
    fi
    if A shell dumpsys window | grep -q 'isKeyguardShowing=true'; then
        A shell dumpsys trust | grep -q 'deviceLocked=0' || { echo "$state"; return 5; }
        A shell input swipe 540 2000 540 600 250; sleep 1
    fi
    echo "$state"
}

# Android's permission box for our app on top: BACK closes it unanswered.
close_permission_box() {
    if A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=' | grep -q permissioncontroller; then
        A shell input keyevent KEYCODE_BACK
        note "closed a permission box with BACK"
    fi
}

# An ad's Install or link button can open Play Store or a browser over our
# app: BACK returns to it.
leave_store() {
    local top
    top=$(A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=' |
        grep -oE '[A-Za-z0-9_.]+/[A-Za-z0-9_.$]+' | head -1)
    case "${top%%/*}" in
        com.android.vending|com.android.chrome|*browser*)
            A shell input keyevent KEYCODE_BACK
            note "left ${top%%/*} with BACK" ;;
    esac
}

# What is not the game: ad SDK packages (whole class name) and ad, web or
# store pages (the class's own name; a game's package may say "browser").
AD_PKG_RE='[.]ads?[.]|[.]ad[.]|adunit|adplayer|adrenderer|inneractive|fyber|applovin|vungle|ironsource|mbridge|moloco|bidmachine|inmobi|chartboost|adcolony|ysonetwork|bytedance|pangle|mintegral|tapjoy|startapp|facebook[.]ads|unity3d[.]services|unity3d[.]ads'
AD_CLASS_RE='^Ad[A-Z]|AdActivity|Interstitial|Rewarded|Browser|WebView|Webview|Vast|Mraid|StoreWebpage|OpenUrl|PlayCore'

# The guest's activity in front, from the app log (read only): sets G_TOP
# (class, empty before the first one shows) and G_KIND (game: learned or
# listed; ad: an ad, web or store class; other: neither), and adds the game's
# activities learned so far to GAME_ACTS. LEARN_TS ends the learning time
# (phone clock).
G_TOP=""; G_KIND=""; LEARN_TS=""
guest_state() {
    local out
    out=$(A shell "cd $LOGS && grep -h 'guest activity shown: ' current.1.log current.log 2>/dev/null" | tr -d '\r' |
        awk -v t0="$T0LOG" -v learn="$LEARN_TS" -v game=" $GAME_ACTS " -v pre="$AD_PKG_RE" -v cre="$AD_CLASS_RE" '
            function ad(n,   s) { s = n; sub(/.*[.]/, "", s); return n ~ pre || s ~ cre }
            { ts = substr($0, 1, 23) }
            ts < t0 { next }
            { a = $NF; if (ts < learn && !ad(a) && index(game, " " a " ") == 0) game = game a " " }
            END { print game; if (a != "") print a, (index(game, " " a " ") ? "game" : (ad(a) ? "ad" : "other")) }')
    GAME_ACTS=$(head -1 <<< "$out" | xargs)
    read -r G_TOP G_KIND <<< "$(sed -n 2p <<< "$out")"
}

# Before each tap and each minute. Returns 0 when a tap may go in. An ad
# activity in front gets BACK instead (one per 5 s, 6 at most per activity)
# and no tap. An unknown activity ("other") is only noted: BACK there could
# quit the game.
AD_TOP=""; AD_BACKS=0; AD_LAST=0; OTHER_TOP=""
ad_guard() {
    local now
    guest_state
    if [ "$G_KIND" = other ] && [ "$G_TOP" != "$OTHER_TOP" ]; then
        note "unknown guest activity in front: $G_TOP (taps go on)"
    fi
    [ "$G_KIND" = other ] && OTHER_TOP=$G_TOP
    if [ "$G_KIND" != ad ]; then
        [ -n "$AD_TOP" ] && note "ad closed: $AD_TOP after $AD_BACKS BACK"
        AD_TOP=""; AD_BACKS=0
        return 0
    fi
    if [ "$G_TOP" != "$AD_TOP" ]; then
        [ -n "$AD_TOP" ] && note "ad closed: $AD_TOP after $AD_BACKS BACK"
        AD_TOP=$G_TOP; AD_BACKS=0
        note "not the game in front: $G_TOP"
    fi
    now=$(date +%s)
    if [ "$AD_BACKS" -lt 6 ] && [ $((now - AD_LAST)) -ge 5 ] && in_front; then
        A shell input keyevent KEYCODE_BACK
        AD_BACKS=$((AD_BACKS + 1)); AD_LAST=$now
        echo "$(date +%T) BACK $AD_BACKS on $G_TOP" >> "$OUT/taps.log"
        [ "$AD_BACKS" = 6 ] && note "still in front after 6 BACK: $G_TOP (the game's own? add 'game-activity $G_TOP' to the tap file)"
    fi
    return 1
}

# "TOTAL PSS RSS SWAPPSS" in kB of one process, from dumpsys meminfo.
meminfo() {
    A shell dumpsys meminfo "$1" 2>/dev/null | tr -d '\r' | awk '
        /TOTAL PSS:/ {
            for (i = 1; i < NF; i++) {
                if ($i == "PSS:" && $(i - 1) == "TOTAL" && $(i - 2) == "SWAP") sw = $(i + 1)
                else if ($i == "PSS:" && $(i - 1) == "TOTAL") pss = $(i + 1)
                else if ($i == "RSS:" && $(i - 1) == "TOTAL") rss = $(i + 1)
            }
        }
        $1 == "TOTAL" && $2 ~ /^[0-9]+$/ && tpss == "" { tpss = $2 }
        END { if (pss == "") pss = tpss; print pss + 0, rss + 0, sw + 0 }'
}

# "threads fds kinds" of one of our processes (run-as reads the app's own
# /proc). kinds counts the fd links by what they point at, so a growing fd
# count names its leak: sock (socket:), pipe (pipe:), sync (anon_inode:
# sync_file, a GPU fence), dmabuf (a graphics or camera buffer), anon (other
# anon_inode: eventfd, epoll, timerfd...), memfd, dev (/dev/*), file (a path)
# and other. One space-separated "kind=n" list, every kind always present.
procstat() {
    A shell "run-as $PKG sh -c 'grep ^Threads: /proc/$1/status; ls -l /proc/$1/fd'" 2>/dev/null | tr -d '\r' |
        awk '
            /^Threads:/ { t = $2; next }
            / -> / {
                f++; l = $0; sub(/.* -> /, "", l)
                if (l ~ /^socket:/) k = "sock"
                else if (l ~ /^pipe:/) k = "pipe"
                else if (l ~ /sync_file/) k = "sync"
                else if (l ~ /dmabuf/) k = "dmabuf"
                else if (l ~ /^anon_inode:/) k = "anon"
                else if (l ~ /^\/memfd:/) k = "memfd"
                else if (l ~ /^\/dev\//) k = "dev"
                else if (l ~ /^\//) k = "file"
                else k = "other"
                n[k]++
            }
            END {
                s = ""
                if (f != "") {
                    split("sock pipe sync dmabuf anon memfd dev file other", ks, " ")
                    for (i = 1; i <= 9; i++) s = s (i > 1 ? " " : "") ks[i] "=" (n[ks[i]] + 0)
                }
                print (t == "" ? "-" : t), (f == "" ? "-" : f), s
            }'
}

# "status,cpu_max,gpu_max,skin" from dumpsys thermalservice: the HAL's current
# temperatures (types 0 CPU, 1 GPU, 3 skin), else the cached ones.
thermal() {
    A shell dumpsys thermalservice 2>/dev/null | tr -d '\r' | awk '
        function take(line, which,   v, t) {
            v = line; sub(/.*mValue=/, "", v); sub(/,.*/, "", v)
            t = line; sub(/.*mType=/, "", t); sub(/,.*/, "", t)
            if (!((which, t) in m) || v + 0 > m[which, t]) m[which, t] = v + 0
            seen[which] = 1
        }
        /^Thermal Status:/ { st = $3 }
        /^Cached temperatures:/ { sec = "cache"; next }
        /^Current temperatures from HAL:/ { sec = "hal"; next }
        /^[A-Z]/ { sec = "" }
        sec != "" && /Temperature\{/ { take($0, sec) }
        END {
            w = ("hal" in seen) ? "hal" : "cache"
            printf "%s,%s,%s,%s\n", st, ((w, 0) in m ? m[w, 0] : ""), ((w, 1) in m ? m[w, 1] : ""),
                ((w, 3) in m ? m[w, 3] : "")
        }'
}

# "temp_c level" from dumpsys battery.
battery() {
    A shell dumpsys battery 2>/dev/null | tr -d '\r' | awk '
        $1 == "temperature:" { t = $2 / 10 } $1 == "level:" { l = $2 } END { print t "," l }'
}

# fps of our surface from SurfaceFlinger's last 127 frame times (read only):
# every layer of our app is asked and the busiest one wins (a SurfaceView has
# a container layer with no buffers next to its BLAST layer). The first list
# goes to sf-layers.txt. Empty when no layer has frames.
sf_fps() {
    local layers layer f best=""
    # Newer SurfaceFlinger lists "RequestedLayerState{<name> parentId=.. z=..}";
    # --latency wants the bare <name>.
    layers=$(A shell dumpsys SurfaceFlinger --list 2>/dev/null | tr -d '\r' | grep -F "$PKG" |
        sed -E 's/^RequestedLayerState\{//; s/( (parentId|relativeParentId|z)=[^ ]*)*\}$//')
    [ -n "$layers" ] || return 0
    [ -s "$OUT/sf-layers.txt" ] || printf '%s\n' "$layers" > "$OUT/sf-layers.txt"
    while IFS= read -r layer; do
        case "$layer" in ""|*"'"*) continue ;; esac
        f=$(A shell "dumpsys SurfaceFlinger --latency '$layer'" 2>/dev/null | tr -d '\r' | awk '
            NR > 1 && NF == 3 && $2 > 0 && $2 < 9000000000000000000 { t[++n] = $2 }
            END {
                if (n < 2) exit
                lo = t[1]; hi = t[1]
                for (i = 2; i <= n; i++) { if (t[i] < lo) lo = t[i]; if (t[i] > hi) hi = t[i] }
                if (hi > lo) printf "%.1f\n", (n - 1) / ((hi - lo) / 1e9)
            }')
        [ -n "$f" ] && awk -v a="$f" -v b="${best:-0}" 'BEGIN { exit !(a > b) }' && best=$f
    done <<< "$layers"
    echo "$best"
}

# Appends the counter lines newer than the last saved one to swaps.txt.
SWAPS=$OUT/swaps.txt
pull_swaps() {
    local last=""
    [ -s "$SWAPS" ] && last=$(tail -1 "$SWAPS" | cut -c1-23)
    A shell "cd $LOGS && cat \$(ls -r current.[0-9].log 2>/dev/null) current.log 2>/dev/null | grep -E 'gfx: (eglSwapBuffers|vkQueuePresentKHR) [0-9]+\$'" |
        tr -d '\r' | awk -v t0="$T0LOG" -v last="$last" '{ ts = substr($0, 1, 23) } ts >= t0 && ts > last' >> "$SWAPS"
}

# "fps counter" over the counter pairs that end in (lo, hi]: per counter and
# thread, frames between two lines over their time; the busiest one wins.
window_fps() {
    [ -s "$SWAPS" ] || return 0
    awk -v lo="$1" -v hi="$2" '
        function secs(d, t,   a, b) { split(d, a, "-"); split(t, b, ":"); return ((a[2] * 31 + a[3]) * 24 + b[1]) * 3600 + b[2] * 60 + b[3] }
        {
            tid = ""; for (i = 3; i <= NF; i++) if ($i ~ /^tid=/) { tid = $i; break }
            k = $(NF - 1) " " tid; s = secs($1, $2); n = $NF; ts = $1 " " $2
            if ((k in ps) && n > pn[k] && s > ps[k] && s - ps[k] <= 120 && ts > lo && ts <= hi) {
                fr[k] += n - pn[k]; tm[k] += s - ps[k]
            }
            ps[k] = s; pn[k] = n
        }
        END {
            for (k in fr) if (b == "" || fr[k] > fr[b]) b = k
            if (b != "" && tm[b] > 0) { split(b, w, " "); printf "%.1f %s\n", fr[b] / tm[b], w[1] }
        }' "$SWAPS"
}

# Crash lines in the logcat lines added since the last look, for our pids:
# sets CR_NEW (crash lines) and CR_FAULTS (faults the guest's own handler
# took). Runs in the main shell: it keeps LCLINES and PIDSEEN.
LC=$OUT/logcat.txt
LCLINES=0
PIDSEEN=""
CR_NEW=0; CR_FAULTS=0
crash_scan() {
    local now
    CR_NEW=0; CR_FAULTS=0
    now=$(wc -l < "$LC" 2>/dev/null || echo 0)
    [ "$now" -gt "$LCLINES" ] || return 0
    sed -n "$((LCLINES + 1)),${now}p" "$LC" > "$OUT/.chunk"
    LCLINES=$now
    PIDSEEN="$PIDSEEN $(sed -nE "s/.*Start proc ([0-9]+):$PKG[:/ ].*/\1/p" "$OUT/.chunk" | tr '\n' ' ')"
    # logcat -v threadtime: date time pid tid level tag: message. The
    # container's "signals: SIGSEGV handler at" startup line is not a crash.
    # A tombstone is written by crash_dump (F DEBUG, its own pid) for any
    # process on the phone: its "pid: N, ... >>> name <<<" line says whose it
    # is, and only ours count (H8: Brave's JNI abort was read as a container
    # crash). A tombstone whose header was in an earlier chunk still counts.
    awk -v pids=" $PIDSEEN " -v pkg="$PKG" -v tomb="${TOMB:--1}" -v state="$OUT/.tomb" '
        { ours = index(pids, " " $3 " ") > 0 }
        $5 == "F" && $6 ~ /^DEBUG/ && / pid: [0-9]+, tid: / {
            owner = $0; sub(/.* pid: /, "", owner); sub(/,.*/, "", owner)
            name = $0; sub(/.*>>> /, "", name); sub(/ <<<.*/, "", name)
            tomb = (index(pids, " " owner " ") > 0 || index(name, pkg) == 1) ? 1 : 0
        }
        /signals: SIG[A-Z]+ handler at/ { next }
        /FATAL|SIGSEGV|SIGABRT|Abort message| backtrace:|ANR in|guest killed|guest exited/ {
            if (ours || index($0, pkg)) print
            else if ($5 == "F" && $6 ~ /^DEBUG/ && tomb != 0) print
        }
        END { print tomb > state }' "$OUT/.chunk" > "$OUT/.crash"
    TOMB=$(cat "$OUT/.tomb") # whose tombstone the last line was in: the next look can start in its middle
    CR_NEW=$(wc -l < "$OUT/.crash")
    cat "$OUT/.crash" >> "$OUT/crash.txt"
    CR_FAULTS=$(grep -c 'taken by the guest' "$OUT/.chunk")
    rm -f "$OUT/.chunk" "$OUT/.crash"
}

# Keeps `logcat -T` streaming into logcat.txt; restarts it from the last line
# it wrote when adb dropped it.
logcat_stream() {
    local from=$1
    A logcat -v threadtime -T "$from" >> "$LC" 2>> "$OUT/logcat.err" &
    LCPID=$!
}
logcat_alive() {
    [ -n "$LCPID" ] && kill -0 "$LCPID" 2>/dev/null && return
    local from
    from=$(grep -E '^[0-9]{2}-[0-9]{2} [0-9:.]{12} ' "$LC" 2>/dev/null | tail -1 | cut -c1-18)
    [ -n "$from" ] || from=$T0LC
    note "logcat stream restarted from $from"
    logcat_stream "$from"
}

tango_check() {
    local tag=$1 pid name
    our_procs | while read -r pid name; do
        A shell "run-as $PKG sh -c 'echo \$(readlink /proc/$pid/exe) \$(grep -ci tango /proc/$pid/maps) \$(grep -cE \" /(system|system_ext|product|vendor|odm)/lib/\" /proc/$pid/maps)'" 2>/dev/null |
            tr -d '\r' | awk -v t="$tag" -v p="$pid" -v n="$name" 'NF == 3 { print t, p, n, "exe=" $1, "tango_maps=" $2, "lib32_maps=" $3 }'
        A shell "run-as $PKG grep -i tango /proc/$pid/maps" 2>/dev/null | tr -d '\r' |
            awk -v t="$tag" -v p="$pid" 'NF >= 6 { $1 = $2 = $3 = $4 = $5 = ""; sub(/^ +/, ""); if (!($0 in seen)) { seen[$0] = 1; print t, p, "map:", $0 } }'
    done >> "$OUT/tango.txt"
}

shot() { A exec-out screencap -p > "$OUT/shots/$1.png" 2>/dev/null; }

# Runs tap entry $1; counts it as done or refused.
TAPS_OK=0; TAPS_NO=0
run_tap() {
    local i=$1 rc
    if ! ad_guard; then
        TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) held back (not the game in front): ${T_ARGS[i]}" >> "$OUT/taps.log"
        return
    fi
    # shellcheck disable=SC2086
    if [ "${T_HOLD[i]}" -gt 0 ]; then
        SERIAL=$SERIAL bash "$TAP" --hold "${T_HOLD[i]}" ${T_ARGS[i]} >> "$OUT/taps.log" 2>&1; rc=$?
    else
        SERIAL=$SERIAL bash "$TAP" ${T_ARGS[i]} >> "$OUT/taps.log" 2>&1; rc=$?
    fi
    if [ "$rc" = 0 ]; then
        TAPS_OK=$((TAPS_OK + 1))
    else
        TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) refused ($rc): ${T_ARGS[i]}" >> "$OUT/taps.log"
        leave_store
    fi
}

# ------------------------------------------------------------------- start --

: > "$META"
meta package "$GPKG"; meta apk "$APK"; meta minutes "$MINUTES"; meta tapfile "$TAPFILE"
meta switches "${SWITCHES:-}"; meta launch_extras "${LAUNCH_EXTRAS:-}"; meta serial "$SERIAL"
meta tapwait "$TAPWAIT"
meta app "$(A shell dumpsys package $PKG | tr -d '\r' | grep -m2 -E 'versionName=|lastUpdateTime=' | xargs)"
meta device "$(A shell getprop ro.product.model | tr -d '\r') $(A shell getprop ro.build.display.id | tr -d '\r')"
meta screen_off_timeout "$(A shell dumpsys power | tr -d '\r' | grep -m1 -oE 'mScreenOffTimeoutSetting=[0-9]+' | cut -d= -f2)"
echo "== soak $GPKG for $MINUTES min from $APK"
A shell am force-stop "$PKG"
NOTE=""
state=$(wake); [ $? = 5 ] && { meta end_reason "PIN lock showing at the start"; echo "== PIN lock showing: cannot run"; exit 5; }
if [ -n "${SWITCHES:-}" ]; then
    for s in $SWITCHES; do
        name=${s%%=*}; val=""; [ "$name" != "$s" ] && val=${s#*=}
        [[ $name =~ ^debug\.armbat\.[A-Za-z0-9_.]+$ ]] || die "switch '$name': must be debug.armbat.<name>"
        [[ $val =~ ^[A-Za-z0-9_.,:=-]*$ ]] || die "switch '$name': value '$val' has odd characters"
        if [ -z "$val" ]; then
            A shell "mkdir -p $SW && touch $SW/$name && chmod 666 $SW/$name" || die "cannot write switch $name"
        else
            A shell "mkdir -p $SW && echo $val > $SW/$name && chmod 666 $SW/$name" || die "cannot write switch $name"
        fi
        SWITCHED="$SWITCHED $name"
        echo "== switch $name=${val:-on}"
    done
fi
if [ "${NO_IMPORT:-0}" != 1 ]; then
    if ! SERIAL=$SERIAL bash "$IMPORT_APKS" "$GPKG" "$APK" > "$OUT/import.log" 2>&1; then
        meta end_reason "import failed: $(tail -1 "$OUT/import.log" | cut -c1-160)"
        echo "== import failed"; tail -3 "$OUT/import.log"
        python3 "$D/soak-summary.py" "$OUT"
        exit 1
    fi
    tail -1 "$OUT/import.log"
fi

now_phone=$(A shell "date '+%Y-%m-%d %H:%M:%S'" | tr -d '\r')
T0LOG="$now_phone.000"; T0LC="${now_phone:5}.000"
meta start "$now_phone"
logcat_stream "$T0LC"
# shellcheck disable=SC2086
A shell am start -W -n "$PKG/dev.armbat.MainActivity" -e launch "$GPKG" ${LAUNCH_EXTRAS:-}
START=$(date +%s)
END=$((START + MINUTES * 60))
# The game's own activities are learned until max(wait, 60) s after the launch.
LEARN_TS="$(date -d "@$(( $(date -d "$now_phone" +%s) + (TAPWAIT > 60 ? TAPWAIT : 60) ))" '+%Y-%m-%d %H:%M:%S').000"

T_DUE=()
for i in "${!T_KIND[@]}"; do
    if [ "${T_KIND[i]}" = at ]; then T_DUE[i]=$((START + T_OFF[i])); else T_DUE[i]=$((START + TAPWAIT + T_OFF[i])); fi
done

echo 'minute,host_time,phone_time,main_pids,pid_changed,front,screen,fps,fps_counter,sf_fps,pss_kb,rss_kb,swap_pss_kb,slot_pss_kb,procs,threads,fds,fd_kinds,thermal_status,cpu_max_c,gpu_max_c,skin_c,battery_c,battery_pct,crash_new,guest_faults_new,taps_ok,taps_refused,guest_activity,note' > "$CSV"

PID0=""; LASTPIDS=""; GONE=0; PREV_TS=$T0LOG
sample() {
    local m=$1 phone pids changed=no front=no screen fps fpsk sf pss=0 rss=0 swp=0 slotpss=0 procs=0 thr="" fds="" kinds="" th bat p a b c
    NOTE=${NOTE:-}
    screen=$(wake); [ $? = 5 ] && { ENDED="PIN lock showing at minute $m"; }
    [ "$screen" = asleep ] && note "screen was asleep, woke it"
    close_permission_box
    leave_store
    phone=$(A shell "date '+%Y-%m-%d %H:%M:%S'" | tr -d '\r')
    pids=$(main_pids)
    [ -z "$PID0" ] && PID0=$pids
    if [ -n "$pids" ] && [ "$pids" != "$PID0" ]; then changed=yes; fi
    [ -n "$LASTPIDS" ] && [ "$pids" != "$LASTPIDS" ] && note "main pid ${LASTPIDS:-none} -> ${pids:-none}"
    LASTPIDS=$pids
    if [ -z "$pids" ]; then GONE=$((GONE + 1)); note "app not running"; else GONE=0; fi
    in_front && front=yes
    ad_guard || true
    logcat_alive
    pull_swaps
    read -r fps fpsk <<< "$(window_fps "$PREV_TS" "$phone.999")"
    PREV_TS="$phone.999"
    sf=$(sf_fps)
    for p in $pids; do
        read -r a b c <<< "$(meminfo "$p")"
        pss=$((pss + a)); rss=$((rss + b)); swp=$((swp + c))
    done
    [ -n "$pids" ] || { pss=""; rss=""; swp=""; }
    if [ -n "$pids" ]; then
        read -r thr fds kinds <<< "$(procstat "${pids%% *}")"
        [ "$thr" = - ] && thr=""
        [ "$fds" = - ] && fds=""
    fi
    while read -r p a; do
        [ -n "$p" ] || continue
        procs=$((procs + 1))
        PIDSEEN="$PIDSEEN $p"
        case "$a" in *:slot*) read -r b _ _ <<< "$(meminfo "$p")"; slotpss=$((slotpss + b)) ;; esac
    done <<< "$(our_procs)"
    th=$(thermal); bat=$(battery)
    crash_scan
    if [ "$m" = 1 ] || [ $((m % 10)) = 0 ]; then shot "$(printf 'm%03d' "$m")"; fi
    # 26 values; thermal (4 fields) and battery (2) come comma-joined: 30 columns.
    printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,"%s"\n' \
        "$m" "$(date '+%F %T')" "$phone" "$pids" "$changed" "$front" "$screen" "${fps:-}" "${fpsk:-}" "$sf" \
        "$pss" "$rss" "$swp" "$slotpss" "$procs" "$thr" "$fds" "$kinds" "${th:-,,,}" "${bat:-,}" "$CR_NEW" "$CR_FAULTS" \
        "$TAPS_OK" "$TAPS_NO" "${G_KIND:+$G_KIND:}${G_TOP##*.}" "${NOTE//\"/}" >> "$CSV"
    echo "$(date +%T) min $m: pid ${pids:-none} front=$front guest=${G_TOP##*.} fps=${fps:--} sf=${sf:--} pss=${pss:--} kB threads=${thr:--} thermal=${th%%,*} crash=$CR_NEW taps=$TAPS_OK/$TAPS_NO"
    TAPS_OK=0; TAPS_NO=0; NOTE=""
}

sleep 20
tango_check start
k=1; NEXT=$((START + 60))
while [ -z "$ENDED" ]; do
    now=$(date +%s)
    for i in "${!T_DUE[@]}"; do
        [ "${T_DUE[i]}" -gt 0 ] && [ "$now" -ge "${T_DUE[i]}" ] || continue
        run_tap "$i"
        if [ "${T_PERIOD[i]}" -gt 0 ]; then
            T_DUE[i]=$((T_DUE[i] + T_PERIOD[i]))
            now=$(date +%s)
            while [ "${T_DUE[i]}" -le "$now" ]; do T_DUE[i]=$((T_DUE[i] + T_PERIOD[i])); done
        else
            T_DUE[i]=0
        fi
    done
    now=$(date +%s)
    if [ "$now" -ge "$NEXT" ]; then
        sample "$k"
        [ "$GONE" -ge 2 ] && ENDED="app gone since minute $((k - 1))"
        [ -n "$ENDED" ] || [ "$k" -ge "$MINUTES" ] && break
        k=$((k + 1)); NEXT=$((START + 60 * k))
    fi
    nxt=$NEXT
    for i in "${!T_DUE[@]}"; do
        [ "${T_DUE[i]}" -gt 0 ] && [ "${T_DUE[i]}" -lt "$nxt" ] && nxt=${T_DUE[i]}
    done
    now=$(date +%s)
    [ "$nxt" -gt "$now" ] && [ -z "$ENDED" ] && sleep $((nxt - now))
done

# --------------------------------------------------------------------- end --

meta end_reason "${ENDED:-ran the full $MINUTES min}"
meta minutes_ran "$(($(wc -l < "$CSV") - 1))"
meta end "$(A shell "date '+%Y-%m-%d %H:%M:%S'" | tr -d '\r')"
meta end_pids "$(main_pids)"
shot end
tango_check end
sleep 2
cleanup
mkdir -p "$OUT/app-logs"
for f in $(A shell "ls $LOGS" 2>/dev/null | tr -d '\r'); do
    case "$f" in current.log|current.[0-9].log|slot*.log) A pull "$LOGS/$f" "$OUT/app-logs/$f" >/dev/null 2>&1 ;; esac
done
A shell am force-stop "$PKG"
gzip -f "$LC" 2>/dev/null
python3 "$D/soak-summary.py" "$OUT"
echo "== done: $OUT/summary.md"

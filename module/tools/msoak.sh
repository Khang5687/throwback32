#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32 root module: the long play test for a 32-bit game installed as a normal app (it runs in the
# module's second zygote, no container). Same idea and the same samples.csv columns as tools/phone/soak.sh, so
# tools/phone/soak-summary.py writes the summary: one CSV row a minute, a screenshot at minute 1, every 10
# minutes and at the end. Runs on the computer the phone is plugged into.
#
#   msoak.sh <package> <minutes> [tap file]
#
# Env:
#   PHONE_LOCK     required: the shared phone lock file; the whole run holds it (flock -o)
#   SERIAL         default: the one attached phone
#   OUT            result folder (default ./msoak-<package>-<date>-<time>)
#   ACTIVITY       component to start (default: the package's launcher activity)
#   LAUNCH_EXTRAS  more `am start` arguments
#   SOAK_SUMMARY   soak-summary.py (default ../../tools/phone/soak-summary.py from this file)
#
# Tap file: the soak.sh format (wait / at / every / game-activity; screen, guest and swipe points as fractions).
# Here the game's window is the whole screen, so `guest` points are fractions of the screen too. Taps go in
# only while the game's own activity is the resumed one and holds the focus. An activity of the game whose
# class looks like an ad, web or store page gets BACK (one per 5 s, 3 at most), then taps on its close or skip
# control (tools/ad-close.py, one per 6 s); Play Store or a browser over the game gets BACK.
#
# Per minute: the game's main pid, in front or not, SurfaceFlinger fps of its busiest layer (last 127 frames),
# PSS/RSS, threads and fds (root), thermals, battery, crash lines new in logcat for the game's pids, taps.
# At the start and the end, tango.txt records each game process's executable, its parent, and how many
# mappings name Tango, a 32-bit platform library or Throwback32 (read as root): the proof that the game runs
# in our zygote with our runtime and without Tango.
# At the start (before the game) and the end (after it), tools/webview64-check.sh: a 64-bit app still loads
# WebView with the module on (the module must not change 64-bit apps); plus the run's count of logcat lines
# "is 32-bit instead of 64-bit" from any process. Results in meta.txt and at the end of summary.md.
#
# What it changes on the phone: force-stop and start of the game and of the check app dev.throwback32.wv64,
# taps, BACK as above, OK on Android's "This is a 32-bit app" box if it shows (the module hides it; the
# platform remembers an OK per app), waking the screen and swiping away a lock screen without a PIN,
# screenshots (piped), /data/local/tmp/tb32-msoak.sh (a read-only root helper) and a UI dump, both deleted
# again. Never a prop, a setting, logcat -c or an install.

set -u
if [ -z "${SERIAL:-}" ]; then
    if [ "$(adb devices 2>/dev/null | awk 'NR > 1 && $2 == "device"' | wc -l)" -eq 1 ]; then
        SERIAL=$(adb get-serialno)
    else
        echo "msoak: set SERIAL" >&2
        exit 2
    fi
fi
D=$(cd "$(dirname "$0")" && pwd)
SELF="$D/$(basename "$0")"
SOAK_SUMMARY=${SOAK_SUMMARY:-$D/../../tools/phone/soak-summary.py}
HELPER=/data/local/tmp/tb32-msoak.sh
export LC_ALL=C.UTF-8

A() { adb -s "$SERIAL" "$@" < /dev/null; }
die() { echo "msoak: $*" >&2; exit 1; }

is_fraction() { [[ $1 =~ ^(0|1|0?\.[0-9]+|1\.0+)$ ]]; }
is_int() { [[ $1 =~ ^[0-9]+$ ]]; }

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
            game-activity) [ $# -eq 2 ] || die "$file:$no: game-activity <class>"; GAME_ACTS="$GAME_ACTS $2"; continue ;;
            at|every) [ $# -ge 4 ] || die "$file:$no: too short" ;;
            *) die "$file:$no: unknown entry '$1'" ;;
        esac
        kind=$1; when=$2; shift 2
        hold=0
        case "$1" in hold=*) hold=${1#hold=}; is_int "$hold" || die "$file:$no: hold=<ms>"; shift ;; esac
        mode=${1:-}; shift
        case "$mode" in
            screen|guest) n=2 ;;
            swipe) n=4 ;;
            *) die "$file:$no: '$mode': only screen, guest and swipe" ;;
        esac
        [ $# -eq "$n" ] || die "$file:$no: $mode takes $n fractions"
        for f in "$@"; do is_fraction "$f" || die "$file:$no: '$f' is not a fraction"; done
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
    [ $# -ge 2 ] && [ $# -le 3 ] || die "usage: $0 <package> <minutes> [tap file]"
    [[ $1 =~ ^[A-Za-z0-9._]+$ ]] || die "$1: not a package name"
    is_int "$2" && [ "$2" -ge 1 ] || die "$2: minutes must be a whole number >= 1"
    [ $# -lt 3 ] || [ -f "$3" ] || die "no tap file $3"
    [ $# -lt 3 ] || load_taps "$3"
    [ -n "${PHONE_LOCK:-}" ] || die "set PHONE_LOCK"
    [ -f "$SOAK_SUMMARY" ] || die "no $SOAK_SUMMARY (set SOAK_SUMMARY)"
    OUT=${OUT:-./msoak-$1-$(date +%Y%m%d-%H%M%S)}
    mkdir -p "$OUT/shots" || die "cannot make $OUT"
    OUT=$(cd "$OUT" && pwd)
    export OUT SOAK_SUMMARY
    adb start-server >/dev/null 2>&1
    echo "msoak: $1 for $2 min, results in $OUT (waiting for $PHONE_LOCK)"
    exec flock -o "$PHONE_LOCK" bash "$SELF" --locked "$1" "$2" ${3:+"$(cd "$(dirname "$3")" && pwd)/$(basename "$3")"}
fi

# ------------------------------------------------------------- under the lock --

shift
PKG=$1; MINUTES=$2; TAPFILE=${3:-}
[ -n "$TAPFILE" ] && load_taps "$TAPFILE"
exec > >(tee -a "$OUT/run.log") 2>&1
CSV=$OUT/samples.csv
META=$OUT/meta.txt
NOTE=""
note() { echo "$(date +%T) $*"; NOTE="$NOTE${NOTE:+; }$*"; }
meta() { printf '%s=%s\n' "$1" "$2" >> "$META"; }

LCPID=""; ENDED=""
cleanup() {
    [ -n "$LCPID" ] && kill "$LCPID" 2>/dev/null
    LCPID=""
}
trap 'cleanup' EXIT
trap 'ENDED="interrupted"' INT TERM

# The root helper: "pid exe ppid ppid_name threads fds tango lib32 tb32 kinds" for each pid given.
cat > "$OUT/.helper" <<'EOF'
for p in "$@"; do
  [ -d /proc/$p ] || continue
  pp=$(awk '/^PPid:/ { print $2 }' /proc/$p/status)
  th=$(awk '/^Threads:/ { print $2 }' /proc/$p/status)
  kinds=$(ls -l /proc/$p/fd 2>/dev/null | awk '
    / -> / { f++; l = $0; sub(/.* -> /, "", l)
      if (l ~ /^socket:/) k = "sock"; else if (l ~ /^pipe:/) k = "pipe"; else if (l ~ /sync_file/) k = "sync"
      else if (l ~ /dmabuf/) k = "dmabuf"; else if (l ~ /^anon_inode:/) k = "anon"; else if (l ~ /^\/memfd:/) k = "memfd"
      else if (l ~ /^\/dev\//) k = "dev"; else if (l ~ /^\//) k = "file"; else k = "other"; n[k]++ }
    END { s = ""; split("sock pipe sync dmabuf anon memfd dev file other", ks, " ")
      for (i = 1; i <= 9; i++) s = s (i > 1 ? " " : "") ks[i] "=" (n[ks[i]] + 0); print f + 0, s }')
  echo "$p $(readlink /proc/$p/exe) $pp $(cat /proc/$pp/cmdline 2>/dev/null | tr '\0' ' ' | awk '{ print $1 }') $th $kinds" \
       "tango=$(grep -ci tango /proc/$p/maps) lib32=$(grep -cE ' /(system|system_ext|product|vendor|odm)/lib/' /proc/$p/maps) tb32=$(grep -c tb32 /proc/$p/maps)"
  grep -i tango /proc/$p/maps | awk '{ print "map:", $6 }' | sort -u
done
EOF
A push "$OUT/.helper" "$HELPER" >/dev/null || die "cannot push the helper"
rm -f "$OUT/.helper"
rootinfo() { A shell "su -c 'sh $HELPER $*'" 2>/dev/null | tr -d '\r'; }

main_pids() { A shell pidof "$PKG" 2>/dev/null | tr -d '\r' | tr ' ' '\n' | grep -E '^[0-9]+$' | sort -n | xargs; }
our_procs() { A shell ps -A -o PID,NAME 2>/dev/null | tr -d '\r' | awk -v p="$PKG" '$2 == p || index($2, p ":") == 1 { print $1, $2 }'; }

top_activity() {
    A shell dumpsys activity activities | tr -d '\r' | grep -m1 -E 'topResumedActivity=|mResumedActivity=' |
        grep -oE '[A-Za-z0-9_.]+/[A-Za-z0-9_.$]+' | head -1
}
in_front() {
    local top focus
    top=$(top_activity)
    focus=$(A shell dumpsys window | tr -d '\r' | grep 'mCurrentFocus=' | tr '\n' ' ')
    [ "${top%%/*}" = "$PKG" ] || return 1
    case "$focus" in *NotificationShade*|*StatusBar*|*Keyguard*|*DeprecatedAbiDialog*) return 1 ;; esac
    return 0
}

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

# Android's "This is a 32-bit app" box (AppWarnings' DeprecatedAbiDialog) over the game: its OK button, the
# answer a user gives once per app (the platform then never shows it for this package again).
ABI_UI=/data/local/tmp/tb32-msoak-ui.xml
answer_abi_box() {
    local b x y
    A shell dumpsys window | tr -d '\r' | grep 'mCurrentFocus=' | grep -q DeprecatedAbiDialog || return 0
    A shell uiautomator dump "$ABI_UI" >/dev/null 2>&1
    b=$(A shell cat "$ABI_UI" 2>/dev/null | tr -d '\r' | grep -oE '<node [^>]*text="OK"[^>]*package="android"[^>]*>' |
        grep -oE 'bounds="\[[0-9]+,[0-9]+\]\[[0-9]+,[0-9]+\]"' | head -1 | grep -oE '[0-9]+' | xargs)
    A shell rm -f "$ABI_UI"
    # shellcheck disable=SC2086
    set -- $b
    [ $# = 4 ] || { note "32-bit box showing, OK button not found"; return 0; }
    x=$((($1 + $3) / 2)); y=$((($2 + $4) / 2))
    A shell input tap "$x" "$y"
    note "answered the 32-bit app box with OK"
    sleep 1
}

close_permission_box() {
    case "$(top_activity)" in
        *permissioncontroller*) A shell input keyevent KEYCODE_BACK; note "closed a permission box with BACK" ;;
    esac
}

leave_store() {
    local top
    top=$(top_activity)
    case "${top%%/*}" in
        com.android.vending|com.android.chrome|*browser*)
            A shell input keyevent KEYCODE_BACK
            note "left ${top%%/*} with BACK" ;;
    esac
}

AD_PKG_RE='[.]ads?[.]|[.]ad[.]|adunit|adplayer|adrenderer|inneractive|fyber|applovin|vungle|ironsource|mbridge|moloco|bidmachine|inmobi|chartboost|adcolony|ysonetwork|bytedance|pangle|mintegral|tapjoy|startapp|facebook[.]ads|unity3d[.]services|unity3d[.]ads'
AD_CLASS_RE='^Ad[A-Z]|AdActivity|Interstitial|Rewarded|Browser|WebView|Webview|Vast|Mraid|StoreWebpage|OpenUrl|PlayCore'
is_ad() { local c=$1 s=${1##*.}; [[ $c =~ $AD_PKG_RE ]] || [[ $s =~ $AD_CLASS_RE ]]; }

# The game's activity in front: G_TOP (class) and G_KIND game/ad/other. Activities of the game seen before
# LEARN_END that do not look like ads are the game's own.
G_TOP=""; G_KIND=""; LEARN_END=0
game_state() {
    local top cls
    top=$(top_activity)
    G_TOP=""; G_KIND=""
    [ "${top%%/*}" = "$PKG" ] || return 0
    cls=${top#*/}; case "$cls" in .*) cls=$PKG$cls ;; esac
    G_TOP=$cls
    if [[ " $GAME_ACTS " == *" $cls "* ]]; then G_KIND=game
    elif is_ad "$cls"; then G_KIND=ad
    elif [ "$(date +%s)" -lt "$LEARN_END" ]; then GAME_ACTS="$GAME_ACTS $cls"; G_KIND=game
    else G_KIND=other
    fi
}

AD_TOP=""; AD_BACKS=0; AD_LAST=0; OTHER_TOP=""
ad_guard() {
    local now
    game_state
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
    if [ "$AD_BACKS" -lt 3 ] && [ $((now - AD_LAST)) -ge 5 ] && in_front; then
        A shell input keyevent KEYCODE_BACK
        AD_BACKS=$((AD_BACKS + 1)); AD_LAST=$now
        echo "$(date +%T) BACK $AD_BACKS on $G_TOP" >> "$OUT/taps.log"
    elif [ "$AD_BACKS" -ge 3 ] && [ "$AD_BACKS" -lt 40 ] && [ $((now - AD_LAST)) -ge 6 ] && in_front; then
        ad_close
        AD_BACKS=$((AD_BACKS + 1)); AD_LAST=$now
        [ "$AD_BACKS" = 40 ] && note "still in front after 3 BACK and 37 close taps: $G_TOP"
    fi
    return 1
}

# BACK did not close the ad: tap its close or skip control, like a player would (tools/ad-close.py picks it;
# with nothing found it taps the top corners blind, right then left, from the 4th try on).
ad_close() {
    local pick
    A shell uiautomator dump "$ABI_UI" >/dev/null 2>&1
    pick=$(A shell cat "$ABI_UI" 2>/dev/null | python3 "$D/ad-close.py" --blind "$AD_BACKS")
    A shell rm -f "$ABI_UI"
    # shellcheck disable=SC2086
    set -- $pick
    [ $# -ge 3 ] || return 0
    case "$3" in blind*) [ "$AD_BACKS" -ge 6 ] || return 0 ;; esac
    A shell input tap "$1" "$2"
    echo "$(date +%T) ad close tap $1 $2 ($3) on $G_TOP" >> "$OUT/taps.log"
}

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

battery() {
    A shell dumpsys battery 2>/dev/null | tr -d '\r' | awk '
        $1 == "temperature:" { t = $2 / 10 } $1 == "level:" { l = $2 } END { print t "," l }'
}

sf_fps() {
    local layers layer f best=""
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
    awk -v pids=" $PIDSEEN " -v pkg="$PKG" '
        BEGIN { tomb = -1 }
        { ours = index(pids, " " $3 " ") > 0 }
        $5 == "F" && $6 ~ /^DEBUG/ && / pid: [0-9]+, tid: / {
            owner = $0; sub(/.* pid: /, "", owner); sub(/,.*/, "", owner)
            name = $0; sub(/.*>>> /, "", name); sub(/ <<<.*/, "", name)
            tomb = (index(pids, " " owner " ") > 0 || index(name, pkg) == 1) ? 1 : 0
        }
        /signals: SIG[A-Z]+ handler at/ { next }
        /FATAL|SIGSEGV|SIGABRT|Abort message|backtrace|ANR in|guest killed|guest exited/ {
            if (ours || index($0, pkg)) print
            else if ($5 == "F" && $6 ~ /^DEBUG/ && tomb != 0) print
        }' "$OUT/.chunk" > "$OUT/.crash"
    CR_NEW=$(wc -l < "$OUT/.crash")
    cat "$OUT/.crash" >> "$OUT/crash.txt"
    CR_FAULTS=$(grep -c 'taken by the guest' "$OUT/.chunk")
    rm -f "$OUT/.chunk" "$OUT/.crash"
}

logcat_stream() {
    # adb itself in the background (not through A): $! must be adb's pid so cleanup can stop it.
    adb -s "$SERIAL" logcat -v threadtime -T "$1" < /dev/null >> "$LC" 2>> "$OUT/logcat.err" &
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

# tango.txt: soak-summary.py reads tango_maps= and lib32_maps=; exe, parent and tb32 maps are the module proof.
tango_check() {
    local tag=$1 pids
    pids=$(our_procs | awk '{ print $1 }' | xargs)
    [ -n "$pids" ] || return 0
    rootinfo "$pids" | awk -v t="$tag" '
        NF >= 16 { print t, $1, "exe=" $2, "parent=" $3 "(" $4 ")", "threads=" $5, "fds=" $6, "tango_maps=" substr($16, 7), "lib32_maps=" substr($17, 7), "tb32_maps=" substr($18, 6) }
        $1 == "map:" { print t, "map:", $2 }' >> "$OUT/tango.txt"
}

shot() { A exec-out screencap -p > "$OUT/shots/$1.png" 2>/dev/null; }

# "W H" of the screen in its current orientation.
screen_size() {
    A shell dumpsys window displays | tr -d '\r' | grep -m1 -oE 'cur=[0-9]+x[0-9]+' | sed -E 's/cur=([0-9]+)x([0-9]+)/\1 \2/'
}
SW=0; SH=0
px() { awk -v f="$1" -v n="$2" 'BEGIN { printf "%d", f * n }'; }

TAPS_OK=0; TAPS_NO=0
run_tap() {
    local i=$1 mode x1 y1 x2 y2
    answer_abi_box
    if ! ad_guard; then
        TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) held back (not the game in front): ${T_ARGS[i]}" >> "$OUT/taps.log"
        return
    fi
    if ! in_front; then
        TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) refused (game not in front): ${T_ARGS[i]}" >> "$OUT/taps.log"
        leave_store
        return
    fi
    read -r SW SH <<< "$(screen_size)"
    # shellcheck disable=SC2086
    set -- ${T_ARGS[i]}
    mode=$1; shift
    x1=$(px "$1" "$SW"); y1=$(px "$2" "$SH")
    if [ "$mode" = swipe ]; then
        x2=$(px "$3" "$SW"); y2=$(px "$4" "$SH")
        A shell input swipe "$x1" "$y1" "$x2" "$y2" 250
    elif [ "${T_HOLD[i]}" -gt 0 ]; then
        A shell input swipe "$x1" "$y1" "$x1" "$y1" "${T_HOLD[i]}"
    else
        A shell input tap "$x1" "$y1"
    fi
    TAPS_OK=$((TAPS_OK + 1))
    echo "$(date +%T) tap: ${T_ARGS[i]} -> $x1,$y1 (screen ${SW}x$SH)" >> "$OUT/taps.log"
}

# ------------------------------------------------------------------- start --

: > "$META"
meta package "$PKG"; meta apk "installed"; meta minutes "$MINUTES"; meta tapfile "$TAPFILE"
meta switches ""; meta launch_extras "${LAUNCH_EXTRAS:-}"; meta serial "$SERIAL"
meta tapwait "$TAPWAIT"
meta app "$(A shell dumpsys package "$PKG" | tr -d '\r' | grep -m3 -E 'versionName=|lastUpdateTime=|primaryCpuAbi=' | xargs)"
meta device "$(A shell getprop ro.product.model | tr -d '\r') $(A shell getprop ro.build.display.id | tr -d '\r')"
meta zygote "$(A shell getprop init.svc.zygote_tango | tr -d '\r') abilist32=$(A shell getprop ro.product.cpu.abilist32 | tr -d '\r')"
echo "== msoak $PKG for $MINUTES min"
A shell am force-stop "$PKG"
state=$(wake); [ $? = 5 ] && { meta end_reason "PIN lock showing at the start"; echo "== PIN lock showing"; exit 5; }
COMP=${ACTIVITY:-$(A shell cmd package resolve-activity --brief -c android.intent.category.LAUNCHER "$PKG" | tr -d '\r' | tail -1)}
[[ $COMP == "$PKG"/* ]] || die "no launcher activity for $PKG ($COMP)"
meta activity "$COMP"
WV_START=$(SERIAL=$SERIAL bash "$D/webview64-check.sh"); echo "$WV_START"; meta webview64_start "$WV_START"

now_phone=$(A shell "date '+%Y-%m-%d %H:%M:%S'" | tr -d '\r')
T0LC="${now_phone:5}.000"
meta start "$now_phone"
logcat_stream "$T0LC"
# shellcheck disable=SC2086
A shell am start -W -n "$COMP" -a android.intent.action.MAIN -c android.intent.category.LAUNCHER ${LAUNCH_EXTRAS:-}
START=$(date +%s)
END=$((START + MINUTES * 60))
LEARN_END=$((START + (TAPWAIT > 60 ? TAPWAIT : 60)))

T_DUE=()
for i in "${!T_KIND[@]}"; do
    if [ "${T_KIND[i]}" = at ]; then T_DUE[i]=$((START + T_OFF[i])); else T_DUE[i]=$((START + TAPWAIT + T_OFF[i])); fi
done

echo 'minute,host_time,phone_time,main_pids,pid_changed,front,screen,fps,fps_counter,sf_fps,pss_kb,rss_kb,swap_pss_kb,slot_pss_kb,procs,threads,fds,fd_kinds,thermal_status,cpu_max_c,gpu_max_c,skin_c,battery_c,battery_pct,crash_new,guest_faults_new,taps_ok,taps_refused,guest_activity,note' > "$CSV"

PID0=""; LASTPIDS=""; GONE=0
sample() {
    local m=$1 phone pids changed=no front=no screen sf pss=0 rss=0 swp=0 procs=0 thr="" fds="" kinds="" th bat p a b c info
    NOTE=${NOTE:-}
    screen=$(wake); [ $? = 5 ] && { ENDED="PIN lock showing at minute $m"; }
    [ "$screen" = asleep ] && note "screen was asleep, woke it"
    close_permission_box
    answer_abi_box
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
    sf=$(sf_fps)
    for p in $pids; do
        read -r a b c <<< "$(meminfo "$p")"
        pss=$((pss + a)); rss=$((rss + b)); swp=$((swp + c))
    done
    [ -n "$pids" ] || { pss=""; rss=""; swp=""; }
    if [ -n "$pids" ]; then
        info=$(rootinfo "${pids%% *}" | head -1)
        thr=$(awk '{ print $5 }' <<< "$info"); fds=$(awk '{ print $6 }' <<< "$info")
        kinds=$(awk '{ print $7, $8, $9, $10, $11, $12, $13, $14, $15 }' <<< "$info")
    fi
    while read -r p a; do
        [ -n "$p" ] || continue
        procs=$((procs + 1)); PIDSEEN="$PIDSEEN $p"
    done <<< "$(our_procs)"
    th=$(thermal); bat=$(battery)
    crash_scan
    if [ "$m" = 1 ] || [ $((m % 10)) = 0 ]; then shot "$(printf 'm%03d' "$m")"; fi
    printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,"%s"\n' \
        "$m" "$(date '+%F %T')" "$phone" "$pids" "$changed" "$front" "$screen" "" "" "$sf" \
        "$pss" "$rss" "$swp" "0" "$procs" "$thr" "$fds" "$kinds" "${th:-,,,}" "${bat:-,}" "$CR_NEW" "$CR_FAULTS" \
        "$TAPS_OK" "$TAPS_NO" "${G_KIND:+$G_KIND:}${G_TOP##*.}" "${NOTE//\"/}" >> "$CSV"
    echo "$(date +%T) min $m: pid ${pids:-none} front=$front act=${G_TOP##*.} sf=${sf:--} pss=${pss:--} kB threads=${thr:--} thermal=${th%%,*} crash=$CR_NEW taps=$TAPS_OK/$TAPS_NO"
    TAPS_OK=0; TAPS_NO=0; NOTE=""
}

sleep 5
answer_abi_box
sleep 15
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
A shell am force-stop "$PKG"
WV_END=$(SERIAL=$SERIAL bash "$D/webview64-check.sh"); echo "$WV_END"; meta webview64_end "$WV_END"
LIB32_ERR=$(grep -c 'instead of 64-bit' "$LC" 2>/dev/null); meta lib32_errors_run "${LIB32_ERR:-0}"
A shell rm -f "$HELPER"
# Leave the launcher in front: another tester sharing the phone reads "launcher in front" as free.
A shell input keyevent KEYCODE_HOME
gzip -f "$LC" 2>/dev/null
python3 "$SOAK_SUMMARY" "$OUT"
{
    echo
    echo "## 64-bit apps unchanged (module check)"
    echo
    echo "- start: $WV_START"
    echo "- end: $WV_END"
    echo "- logcat lines \"is 32-bit instead of 64-bit\" during the run, any process: ${LIB32_ERR:-0}"
} >> "$OUT/summary.md"
echo "== done: $OUT/summary.md"

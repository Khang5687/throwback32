#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: the launch bench. Starts one 32-bit game cold, plays it with the
# same gentle taps as soak.sh, and measures what soak.sh does not: how long the
# first frame and the 600th frame take, how many frames are slow in the first
# 180 s, the 1% low fps, how long the JIT spent translating and how long the GL
# driver spent on shaders. Several runs, median last. Runs on the computer the
# phone is plugged into; talks to the phone only through adb.
#
#   launchbench.sh <package> <seconds> [tap file]            container (the app)
#   launchbench.sh --module <package> <seconds> [tap file]   root module (module/tools/mlaunchbench.sh)
#   launchbench.sh --resume [--module] <package> <seconds> [tap file]
#                  the same run, and at its end the way back to the live game:
#                  Home, a wait, the game again, RESUMES times; timed from the
#                  start command to the first new game frame
#
# 190 s covers the 180 s window. The tap file is soak.sh's (tools/phone/soak/*.taps).
#
# Env:
#   PHONE_LOCK     required: the lock file every phone user shares. Each run holds
#                  it (`flock -o`); the cool-down between runs does not.
#   SERIAL         default: the one attached phone
#   APP_PKG        container build to drive (default dev.armbat.debug; a tagged
#                  build is dev.armbat.debug.<tag>); same variable as soak.sh
#   APK            container: an APK or a folder of split APKs to import into the
#                  app's library before the first run (import-apks.sh). Without
#                  it the game must already be in the library.
#   RUNS           runs to make (default 3); the report takes the median
#   OUT            result folder (default ./launchbench-<package>-<mode>-<date>-<time>)
#   COOL_C         wait before each run until the battery is at most this many
#                  degrees C and the thermal status is 0 (default 38); COOL_MAX
#                  seconds at most (default 600)
#   RESUMES        --resume: times to come back per run (default 5)
#   RESUME_AWAY    --resume: seconds away before each (default 10)
#   LAUNCH_EXTRAS  more `am start` arguments
#   SWITCHES       debug switches for the run, "name[=value] ...", as in soak.sh
#
# Result folder: run-N/ (run.json, state.txt = battery, thermal status and CPU
# clocks at the start, 10 s later and at the end, resume-K.raw for --resume,
# frames.raw = SurfaceFlinger frame times,
# frames.csv, frametimes.png, app-logs/ or logcat.txt, taps.log, metrics.json,
# shots/), plus summary.md and results.csv for the whole set (see
# tools/bench/launchbench_report.py for what each number is).
#
# What it measures with: the runtime's "gfx: first eglSwapBuffers", "gfx:
# eglSwapBuffers N" and "bench:" lines (armbat/bench.h; a build from before
# those lines gives empty translate and shader columns), `am start -W`, and
# SurfaceFlinger's frame times, polled every ~0.6 s from the start (the only
# adb traffic during the run besides the taps, so the game is not disturbed by
# per-minute dumpsys calls as it is in soak.sh).
#
# What it changes on the phone: force-stop and start of the game (and of the
# container for container mode), what import-apks.sh changes, the taps, BACK on
# an ad, web or store page of the game, BACK on Play Store or a browser over
# it, waking the screen and swiping away a lock screen without a PIN, one
# screenshot (piped). Never su, never a prop, never a setting, never
# logcat -c, never an install.

set -u
MODE=container
RESUME=0
while :; do
    case "${1:-}" in
        --module) MODE=module; shift ;;
        --resume) RESUME=1; shift ;;
        *) break ;;
    esac
done
D=$(cd "$(dirname "$0")" && pwd)
SELF="$D/$(basename "$0")"
BENCH=$(cd "$D/../bench" && pwd)
TAP=${TAP:-$D/tap.sh}
IMPORT_APKS=${IMPORT_APKS:-$D/import-apks.sh}
export LC_ALL=C.UTF-8

die() { echo "launchbench: $*" >&2; exit 1; }
is_int() { [[ $1 =~ ^[0-9]+$ ]]; }
is_fraction() { [[ $1 =~ ^(0|1|0?\.[0-9]+|1\.0+)$ ]]; }

if [ -z "${SERIAL:-}" ]; then
    if [ "$(adb devices 2>/dev/null | awk 'NR > 1 && $2 == "device"' | wc -l)" -eq 1 ]; then
        SERIAL=$(adb get-serialno)
    else
        die "set SERIAL (adb devices shows no single attached phone)"
    fi
fi
APPPKG=${APP_PKG:-dev.armbat.debug}
[ "$MODE" = module ] || case "$APPPKG" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*) ;; *) die "APP_PKG $APPPKG is not a container build" ;; esac
export SERIAL APP_PKG=$APPPKG
A() { adb -s "$SERIAL" "$@" < /dev/null; }

# ------------------------------------------------------------- the tap file --

TAPWAIT=0
T_KIND=(); T_PERIOD=(); T_OFF=(); T_HOLD=(); T_ARGS=()
load_taps() {
    local file=$1 line no=0 kind when hold mode n f
    set -f
    while IFS= read -r line || [ -n "$line" ]; do
        no=$((no + 1)); line=${line%%#*}
        # shellcheck disable=SC2086
        set -- $line
        [ $# -eq 0 ] && continue
        case "$1" in
            wait) [ $# -eq 2 ] && is_int "$2" || die "$file:$no: wait <seconds>"; TAPWAIT=$2; continue ;;
            game-activity) continue ;;
            at|every) [ $# -ge 4 ] || die "$file:$no: too short" ;;
            *) die "$file:$no: unknown entry '$1'" ;;
        esac
        kind=$1; when=$2; shift 2
        hold=0
        case "$1" in hold=*) hold=${1#hold=}; is_int "$hold" || die "$file:$no: hold=<ms>"; shift ;; esac
        mode=${1:-}; shift
        case "$mode" in screen|guest) n=2 ;; swipe) n=4 ;; *) die "$file:$no: '$mode': only screen, guest and swipe taps" ;; esac
        [ $# -eq "$n" ] || die "$file:$no: $mode takes $n fractions"
        for f in "$@"; do is_fraction "$f" || die "$file:$no: '$f' is not a fraction 0..1"; done
        n=${#T_KIND[@]}
        T_KIND[n]=$kind; T_HOLD[n]=$hold; T_ARGS[n]="$mode $*"
        if [ "$kind" = at ]; then
            is_int "$when" || die "$file:$no: at <seconds>"; T_PERIOD[n]=0; T_OFF[n]=$when
        else
            [[ $when =~ ^([0-9]+)(\+([0-9]+))?$ ]] || die "$file:$no: every <s>[+<offset>]"
            T_PERIOD[n]=${BASH_REMATCH[1]}; T_OFF[n]=${BASH_REMATCH[3]:-0}
            [ "${T_PERIOD[n]}" -ge 2 ] || die "$file:$no: every needs at least 2 s"
        fi
    done < "$file"
    set +f
}

# ------------------------------------------------------- before the lock: all --

# Waits (no lock held) until the phone is cool: thermal status 0 and battery at
# most COOL_C degrees. Prints what it ended with.
wait_cool() {
    local limit=${COOL_C:-38} max=${COOL_MAX:-600} waited=0 st t
    while :; do
        st=$(A shell dumpsys thermalservice 2>/dev/null | tr -d '\r' | awk '/^Thermal Status:/ { print $3; exit }')
        t=$(A shell dumpsys battery 2>/dev/null | tr -d '\r' | awk '$1 == "temperature:" { printf "%.1f", $2 / 10 }')
        if [ "${st:-0}" = 0 ] && awk -v t="${t:-0}" -v l="$limit" 'BEGIN { exit !(t <= l) }'; then
            echo "cool: thermal status ${st:-?}, battery ${t:-?} C after ${waited}s"; return 0
        fi
        [ "$waited" -ge "$max" ] && { echo "NOT cool after ${waited}s: thermal status ${st:-?}, battery ${t:-?} C (limit $limit)"; return 0; }
        sleep 30; waited=$((waited + 30))
    done
}

if [ "${1:-}" != "--run" ]; then
    [ $# -ge 2 ] && [ $# -le 3 ] || die "usage: $0 [--resume] [--module] <package> <seconds> [tap file]"
    [[ $1 =~ ^[A-Za-z0-9._]+$ ]] || die "$1: not a package name"
    is_int "$2" && [ "$2" -ge 30 ] || die "$2: seconds must be a whole number >= 30"
    [ $# -lt 3 ] || [ -f "$3" ] || die "no tap file $3"
    [ $# -lt 3 ] || load_taps "$3"
    [ -n "${PHONE_LOCK:-}" ] || die "set PHONE_LOCK to the shared phone lock file"
    command -v flock >/dev/null || die "flock is missing"
    [ -f "$TAP" ] || die "no $TAP"
    [ -z "${APK:-}" ] || [ -e "$APK" ] || die "no $APK"
    [ -z "${APK:-}" ] || [ "$MODE" = container ] || die "APK is for container mode; a module game is installed already"
    RUNS=${RUNS:-3}
    is_int "$RUNS" && [ "$RUNS" -ge 1 ] || die "RUNS must be a whole number >= 1"
    is_int "${RESUMES:-5}" && is_int "${RESUME_AWAY:-10}" || die "RESUMES and RESUME_AWAY must be whole numbers"
    OUT=${OUT:-./launchbench-$1-$MODE-$(date +%Y%m%d-%H%M%S)}
    mkdir -p "$OUT" || die "cannot make $OUT"
    OUT=$(cd "$OUT" && pwd)
    export OUT
    [ -z "${APK:-}" ] || APK=$(cd "$(dirname "$APK")" && pwd)/$(basename "$APK")
    [ $# -lt 3 ] || TAPFILE=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
    export APK="${APK:-}" TAPFILE="${TAPFILE:-}"
    adb start-server >/dev/null 2>&1
    echo "launchbench: $1 ($MODE) $2 s x $RUNS, results in $OUT"
    for r in $(seq 1 "$RUNS"); do
        mkdir -p "$OUT/run-$r"
        echo "== run $r: $(wait_cool)" | tee "$OUT/run-$r/cooldown.txt"
        echo "waiting for $PHONE_LOCK"
        flock -o "$PHONE_LOCK" bash "$SELF" $([ "$MODE" = module ] && echo --module) $([ "$RESUME" = 1 ] && echo --resume) --run "$r" "$1" "$2" || echo "run $r failed ($?)"
    done
    python3 "$BENCH/launchbench_report.py" "$OUT"
    exit 0
fi

# ------------------------------------------------------------- under the lock --

shift
RUN=$1; GPKG=$2; SECONDS_TOTAL=$3
RD=$OUT/run-$RUN
[ -n "${TAPFILE:-}" ] && load_taps "$TAPFILE"
mkdir -p "$RD/shots"
exec > >(tee -a "$RD/run.log") 2>&1
if [ "$MODE" = module ]; then PKG=$GPKG; else PKG=$APPPKG; fi
LOGS=/sdcard/Android/data/$PKG/files/logs
NOTES=""
note() { echo "$(date +%T) $*"; NOTES="$NOTES${NOTES:+; }$*"; }
LCPID=""; POLLPID=""
cleanup() {
    [ -n "$POLLPID" ] && kill "$POLLPID" 2>/dev/null
    [ -n "$LCPID" ] && kill "$LCPID" 2>/dev/null
    POLLPID=""; LCPID=""
}
trap cleanup EXIT
trap 'note interrupted; exit 130' INT TERM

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
    if A shell dumpsys power | grep -q 'mWakefulness=Asleep'; then A shell input keyevent KEYCODE_WAKEUP; sleep 1; fi
    if A shell dumpsys window | grep -q 'isKeyguardShowing=true'; then
        A shell dumpsys trust | grep -q 'deviceLocked=0' || return 5
        A shell input swipe 540 2000 540 600 250; sleep 1
    fi
    return 0
}

# --- the phone's speed state -> state.txt -----------------------------------

# One block per call: battery and thermal status, and per CPU group its clock
# cap now, its highest clock, and the time it has spent at each clock so far.
# The report reads the clocks of the launch from the difference of two blocks.
# A file the phone does not let the shell read leaves its line out. The app's
# last update says which build ran; a module build has no such mark.
phone_state() {
    # shellcheck disable=SC2016
    A shell 'echo "# state '"$1"' $(date +%s%3N)"
        [ '"$MODE"' = container ] && echo "build $(dumpsys package '"$PKG"' | grep -m1 lastUpdateTime= | tr -d " ")"
        dumpsys battery | grep "^ *temperature:"
        dumpsys thermalservice | grep "^Thermal Status:"
        for p in /sys/devices/system/cpu/cpufreq/policy*; do
            [ -r $p/scaling_max_freq ] && echo "cap ${p##*/} $(cat $p/scaling_max_freq) $(cat $p/cpuinfo_max_freq)"
            [ -r $p/stats/time_in_state ] && while read -r f t; do echo "tis ${p##*/} $f $t"; done < $p/stats/time_in_state
        done' 2>/dev/null | tr -d '\r' >> "$RD/state.txt"
}

# --- coming back to the live game -> resume-K.raw ---------------------------

# Home, RESUME_AWAY seconds, then the game again. The container's -e launch
# brings a live game back and starts a dead one, so the process ids go in too,
# and the report reads the app log. The loop runs on the phone: the game gets a
# new layer when it returns, so every pass lists them again. The pass before the
# start says which frames are old.
resume_once() {
    local n=$1 before after
    A shell input keyevent KEYCODE_HOME
    sleep "${RESUME_AWAY:-10}"
    before=$(A shell pidof "$PKG" | tr -d '\r')
    if in_front; then note "resume $n: Home did not leave the game"; fi
    # shellcheck disable=SC2016
    A shell 'pass() {
            dumpsys SurfaceFlinger --list | grep -F "'"$PKG"'" | grep SurfaceView | grep -v "Background for" |
                sed -E "s/^RequestedLayerState\{//; s/( (parentId|relativeParentId|z)=[^ ]*)*\}$//" |
                while IFS= read -r l; do
                    echo "# layer $l"
                    dumpsys SurfaceFlinger --latency "$l"
                    echo "# seen $(date +%s%3N)"
                done
        }
        pass
        date "+# start %s%3N %F %T.%3N"
        { o=$('"$LAUNCH"' 2>&1); echo "$o" | sed "s/^/# am /"; } &
        end=$(($(date +%s) + 8))
        while [ $(date +%s) -lt $end ]; do pass; done
        wait' 2>/dev/null | tr -d '\r' > "$RD/resume-$n.raw"
    after=$(A shell pidof "$PKG" | tr -d '\r')
    echo "# pid ${before:-none} ${after:-none}" >> "$RD/resume-$n.raw"
    in_front || note "resume $n: the game is not in front"
}

# --- SurfaceFlinger frame times -> frames.raw -------------------------------

# The layer of the game that presented the most frames in the last 1.5 s. A layer
# that stopped drawing still reports its old frames, so counting frames is not
# enough: the newest frame time over all candidates is "now" (SurfaceFlinger's
# clock), and a layer scores the frames within 1.5 s before it.
find_layer() {
    local layers layer i=0 m ref=0 n best="" bestn=1
    layers=$(A shell dumpsys SurfaceFlinger --list 2>/dev/null | tr -d '\r' | grep -F "$PKG" |
        sed -E 's/^RequestedLayerState\{//; s/( (parentId|relativeParentId|z)=[^ ]*)*\}$//')
    while IFS= read -r layer; do
        case "$layer" in ""|*"'"*|"Background for"*) continue ;; esac
        i=$((i + 1))
        printf '%s\n' "$layer" > "$RD/.lat.$i.name"
        A shell "dumpsys SurfaceFlinger --latency '$layer'" 2>/dev/null | tr -d '\r' > "$RD/.lat.$i"
        m=$(awk 'NF == 3 && $2 > 0 && $2 < 9000000000000000000 && $2 > m { m = $2 } END { printf "%.0f", m }' "$RD/.lat.$i")
        [ "$m" -gt "$ref" ] && ref=$m
    done <<< "$layers"
    for n in $(seq 1 "$i"); do
        [ -f "$RD/.lat.$n" ] || continue
        m=$(awk -v ref="$ref" 'NF == 3 && $2 > 0 && $2 < 9000000000000000000 && $2 >= ref - 1500000000 { n++ } END { print n + 0 }' "$RD/.lat.$n")
        [ "$m" -gt "$bestn" ] && { bestn=$m; best=$(cat "$RD/.lat.$n.name"); }
    done
    rm -f "$RD"/.lat.*
    echo "$best"
}
poll_frames() {
    local layer="" polls=0 got
    : > "$RD/frames.raw"
    while :; do
        if [ -z "$layer" ] || [ $((polls % 40)) = 39 ]; then
            got=$(find_layer)
            if [ -n "$got" ] && [ "$got" != "$layer" ]; then
                layer=$got; echo "$(date +%T) $layer" >> "$RD/layers.txt"
            fi
        fi
        polls=$((polls + 1))
        if [ -n "$layer" ]; then
            A shell "date +%s%3N; dumpsys SurfaceFlinger --latency '$layer'" 2>/dev/null | tr -d '\r' |
                awk 'NR == 1 { print "# poll " $0; next } NF == 3 { print }' >> "$RD/frames.raw"
        fi
        sleep 0.6
    done
}

# --- ad guard (container: from the app log; module: the resumed activity) ----

AD_PKG_RE='[.]ads?[.]|[.]ad[.]|adunit|adplayer|adrenderer|inneractive|fyber|applovin|vungle|ironsource|mbridge|moloco|bidmachine|inmobi|chartboost|adcolony|ysonetwork|bytedance|pangle|mintegral|tapjoy|startapp|facebook[.]ads|unity3d[.]services|unity3d[.]ads'
AD_CLASS_RE='^Ad[A-Z]|AdActivity|Interstitial|Rewarded|Browser|WebView|Webview|Vast|Mraid|StoreWebpage|OpenUrl|PlayCore'
AD_BACKS=0; AD_LAST=0; AD_TOP=""
ad_front() {  # prints the class of an ad/web/store page in front, else nothing
    local cls
    if [ "$MODE" = module ]; then
        cls=$(top_activity); case "${cls%%/*}" in "$PKG") cls=${cls#*/} ;; *) return 0 ;; esac
    else
        cls=$(A shell "cd $LOGS && grep -h 'guest activity shown: ' current.log 2>/dev/null | tail -1" | tr -d '\r' | awk '{ print $NF }')
    fi
    [ -n "$cls" ] || return 0
    if [[ $cls =~ $AD_PKG_RE ]] || [[ ${cls##*.} =~ $AD_CLASS_RE ]]; then echo "$cls"; fi
}
leave_store() {
    local top
    top=$(top_activity)
    case "${top%%/*}" in com.android.vending|com.android.chrome|*browser*) A shell input keyevent KEYCODE_BACK; note "left ${top%%/*} with BACK" ;; esac
}
# 0: a tap may go in. An ad in front gets BACK (5 s apart, 6 per ad) and no tap.
ad_guard() {
    local ad now
    ad=$(ad_front)
    if [ -z "$ad" ]; then AD_TOP=""; AD_BACKS=0; return 0; fi
    [ "$ad" != "$AD_TOP" ] && { AD_TOP=$ad; AD_BACKS=0; note "not the game in front: $ad"; }
    now=$(date +%s)
    if [ "$AD_BACKS" -lt 6 ] && [ $((now - AD_LAST)) -ge 5 ] && in_front; then
        A shell input keyevent KEYCODE_BACK; AD_BACKS=$((AD_BACKS + 1)); AD_LAST=$now
        echo "$(date +%T) BACK $AD_BACKS on $ad" >> "$RD/taps.log"
    fi
    return 1
}

SW=0; SH=0
px() { awk -v f="$1" -v n="$2" 'BEGIN { printf "%d", f * n }'; }
TAPS_OK=0; TAPS_NO=0
run_tap() {
    local i=$1 rc mode x1 y1 x2 y2
    if ! ad_guard; then TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) held back (ad in front): ${T_ARGS[i]}" >> "$RD/taps.log"; return; fi
    if [ "$MODE" = container ]; then
        if [ "${T_HOLD[i]}" -gt 0 ]; then
            # shellcheck disable=SC2086
            bash "$TAP" --hold "${T_HOLD[i]}" ${T_ARGS[i]} >> "$RD/taps.log" 2>&1; rc=$?
        else
            # shellcheck disable=SC2086
            bash "$TAP" ${T_ARGS[i]} >> "$RD/taps.log" 2>&1; rc=$?
        fi
        if [ "$rc" = 0 ]; then TAPS_OK=$((TAPS_OK + 1)); else TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) refused ($rc): ${T_ARGS[i]}" >> "$RD/taps.log"; leave_store; fi
        return
    fi
    # Module: the game's window is the whole screen; taps only while it is in front.
    if ! in_front; then TAPS_NO=$((TAPS_NO + 1)); echo "$(date +%T) refused (game not in front): ${T_ARGS[i]}" >> "$RD/taps.log"; leave_store; return; fi
    read -r SW SH <<< "$(A shell dumpsys window displays | tr -d '\r' | grep -m1 -oE 'cur=[0-9]+x[0-9]+' | sed -E 's/cur=([0-9]+)x([0-9]+)/\1 \2/')"
    # shellcheck disable=SC2086
    set -- ${T_ARGS[i]}
    mode=$1; shift
    x1=$(px "$1" "$SW"); y1=$(px "$2" "$SH")
    if [ "$mode" = swipe ]; then
        x2=$(px "$3" "$SW"); y2=$(px "$4" "$SH"); A shell input swipe "$x1" "$y1" "$x2" "$y2" 250
    elif [ "${T_HOLD[i]}" -gt 0 ]; then
        A shell input swipe "$x1" "$y1" "$x1" "$y1" "${T_HOLD[i]}"
    else
        A shell input tap "$x1" "$y1"
    fi
    TAPS_OK=$((TAPS_OK + 1)); echo "$(date +%T) tap: ${T_ARGS[i]} -> $x1,$y1 (screen ${SW}x$SH)" >> "$RD/taps.log"
}

# ------------------------------------------------------------------- start --

wake; [ $? = 5 ] && { echo "== PIN lock showing: cannot run"; exit 5; }
FRONT_BEFORE=$(top_activity)
if [ "$MODE" = container ] && [ "$RUN" = 1 ] && [ -n "${APK:-}" ]; then
    SERIAL=$SERIAL bash "$IMPORT_APKS" "$GPKG" "$APK" > "$RD/import.log" 2>&1 || { echo "== import failed"; tail -3 "$RD/import.log"; exit 1; }
    tail -1 "$RD/import.log"
fi
A shell am force-stop "$PKG"
[ "$MODE" = module ] || A shell am force-stop "$GPKG" 2>/dev/null
# Debug switches are files in the app's switch folder (never a setprop); deleted again at the end.
for s in ${SWITCHES:-}; do
    name=${s%%=*}; val=""; [ "$name" != "$s" ] && val=${s#*=}
    [[ $name =~ ^debug\.armbat\.[A-Za-z0-9_.]+$ ]] || die "switch '$name': must be debug.armbat.<name>"
    [[ $val =~ ^[A-Za-z0-9_.,:=-]*$ ]] || die "switch '$name': value '$val' has odd characters"
    # chmod: adb shell owns the file, and the app can't read it without it (soak.sh does the same).
    A shell "mkdir -p $LOGS/switches && echo $val > $LOGS/switches/$name && chmod 666 $LOGS/switches/$name" || die "cannot write switch $name"
    echo "== switch $name=${val:-on}"
done
sleep 3
if [ "$MODE" = module ]; then
    COMP=$(A shell cmd package resolve-activity --brief -c android.intent.category.LAUNCHER "$PKG" | tr -d '\r' | tail -1)
    [[ $COMP == "$PKG"/* ]] || die "no launcher activity for $PKG ($COMP)"
    LAUNCH="am start -W -n $COMP -a android.intent.action.MAIN -c android.intent.category.LAUNCHER"
    # The game is a 32-bit app: logcat, filtered to the runtime's tag, for the bench: and gfx: lines.
    LCFROM=$(A shell "date '+%m-%d %H:%M:%S.000'" | tr -d '\r')
    adb -s "$SERIAL" logcat -v threadtime -T "$LCFROM" Armbat:I '*:S' < /dev/null > "$RD/logcat.txt" 2> "$RD/logcat.err" &
    LCPID=$!
else
    LAUNCH="am start -W -n $PKG/dev.armbat.MainActivity -e launch $GPKG"
fi
rm -f "$RD/state.txt" "$RD"/resume-*.raw
phone_state start
poll_frames &
POLLPID=$!
# One shell call: the phone's clock, then the launch, so t0 is the phone's own time of the start.
# shellcheck disable=SC2086
OUTSTART=$(A shell "date '+%Y-%m-%d %H:%M:%S.%3N %z'; $LAUNCH ${LAUNCH_EXTRAS:-}" | tr -d '\r')
T0=$(head -1 <<< "$OUTSTART")
UTC_OFFSET=${T0##* }; T0=${T0% *}
echo "$OUTSTART" | sed -n '2,$p' | grep -E 'Status|TotalTime|WaitTime|Error' | head -5
TOTAL=$(awk '/^TotalTime:/ { print $2 }' <<< "$OUTSTART")
START=$(date +%s)
STATED=0
T_DUE=()
for i in "${!T_KIND[@]}"; do
    if [ "${T_KIND[i]}" = at ]; then T_DUE[i]=$((START + T_OFF[i])); else T_DUE[i]=$((START + TAPWAIT + T_OFF[i])); fi
done
END=$((START + SECONDS_TOTAL))
echo "== run $RUN: $GPKG ($MODE) from $T0 for $SECONDS_TOTAL s"
while :; do
    now=$(date +%s)
    [ "$now" -ge "$END" ] && break
    [ "$STATED" = 0 ] && [ "$now" -ge $((START + 10)) ] && { phone_state launched; STATED=1; }
    for i in "${!T_DUE[@]}"; do
        [ "${T_DUE[i]}" -gt 0 ] && [ "$now" -ge "${T_DUE[i]}" ] || continue
        run_tap "$i"
        if [ "${T_PERIOD[i]}" -gt 0 ]; then
            T_DUE[i]=$((T_DUE[i] + T_PERIOD[i])); now=$(date +%s)
            while [ "${T_DUE[i]}" -le "$now" ]; do T_DUE[i]=$((T_DUE[i] + T_PERIOD[i])); done
        else
            T_DUE[i]=0
        fi
    done
    nxt=$END
    for i in "${!T_DUE[@]}"; do [ "${T_DUE[i]}" -gt 0 ] && [ "${T_DUE[i]}" -lt "$nxt" ] && nxt=${T_DUE[i]}; done
    now=$(date +%s)
    [ "$nxt" -gt "$now" ] && sleep $((nxt - now > 1 ? 1 : nxt - now)) || sleep 0.2
done

# --------------------------------------------------------------------- end --

phone_state end
FRONT=no; in_front && FRONT=yes
A exec-out screencap -p > "$RD/shots/end.png" 2>/dev/null
if [ "$RESUME" = 1 ]; then
    [ -n "$POLLPID" ] && kill "$POLLPID" 2>/dev/null
    POLLPID=""
    for i in $(seq 1 "${RESUMES:-5}"); do resume_once "$i"; done
fi
cleanup
if [ "$MODE" = container ]; then
    mkdir -p "$RD/app-logs"
    for f in $(A shell "ls $LOGS" 2>/dev/null | tr -d '\r'); do
        case "$f" in current.log|current.[0-9].log) A pull "$LOGS/$f" "$RD/app-logs/$f" >/dev/null 2>&1 ;; esac
    done
fi
A shell am force-stop "$PKG"
for s in ${SWITCHES:-}; do A shell "rm -f $LOGS/switches/${s%%=*}"; done
python3 - "$RD" "$MODE" "$GPKG" "$SECONDS_TOTAL" "$T0" "${TOTAL:-}" "$FRONT" "$FRONT_BEFORE" "$NOTES" "$SERIAL" "$(A shell getprop ro.build.display.id | tr -d '\r')" "$UTC_OFFSET" <<'EOF'
import json, sys
rd, mode, pkg, secs, t0, total, front, before, notes, serial, build, utc_offset = sys.argv[1:]
json.dump({"mode": mode, "package": pkg, "seconds": int(secs), "t0": t0, "utc_offset": utc_offset,
           "am_start_total_ms": int(total) if total.isdigit() else None,
           "front_at_end": front, "front_before": before, "notes": notes, "serial": serial,
           "build": build, "taps_ok": None}, open(rd + "/run.json", "w"), indent=1)
EOF
echo "== run $RUN done: front at end $FRONT, notes: ${NOTES:-none}"

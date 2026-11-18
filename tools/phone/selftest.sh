#!/usr/bin/env bash
# Throwback32: run the Tango32 self-test APK (club.tango32.selftest) inside the
# Throwback32 debug app and print one PASS/FAIL table. Runs on the computer the
# phone is plugged into; talks to the phone only through adb.
#
#   selftest.sh <app-debug.apk> <t32selftest.apk> [outdir]   install, import, launch, report
#                                     (outdir default: ./selftest-<date>-<time>)
#   selftest.sh --undo                                       remove everything this script made
#
# Env: SERIAL (default: the one attached phone), TIMEOUT seconds to wait for "T32TEST DONE"
# (default 240).
#
# What it changes on the phone (all undone by --undo):
#   - uninstalls, then installs the debug app dev.armbat.debug, so every run
#     starts from an empty app (no root, no -g, no appops: this ROM refuses
#     `appops set` from adb shell)
#   - pushes the self-test APK to /data/local/tmp/open-tango32/selftest/ and
#     copies it into the app's own files dir with `run-as` (the debug app is
#     debuggable), where the app can always read it
# It never touches /sdcard/armbat, never clears logcat, never uses su, never
# sets a prop.
#
# The launch is the debug app's dev hook: `-e import <path>` makes the app
# create its private library folder (/sdcard/Android/data/<app>/files/armbat)
# and import the archive with its own "add an APK" code, then `-e launch
# <package>` starts it; the other extras reach the guest (`--ez autorun_exit
# true` makes the self-test finish itself). The app logs both steps, and in a
# debug build it writes its log and its own logcat to
# /sdcard/Android/data/<app>/files/logs, which this script pulls.
#
# Expected under Throwback32: `abi` FAILs with "running as 64-bit" because the
# host process is 64-bit; it is shown as EXPECTED when the native side still
# reports nativePtr=4. `jni` must show arch=arm32 ptr=4.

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
TIMEOUT=${TIMEOUT:-240}
PKG=dev.armbat.debug
GUEST=club.tango32.selftest
EXT=/sdcard/Android/data/$PKG/files
LOGS=$EXT/logs
STAGE=/data/local/tmp/open-tango32/selftest
CHECKS="abi jni threads gles audio_java audio_opensl audio_aaudio net_caps net_http webview storage input sensors input_tap"

A() { adb -s "$SERIAL" "$@"; }
die() { echo "selftest: $*" >&2; exit 1; }

if [ "${1:-}" = "--undo" ]; then
    A shell am force-stop "$PKG"
    A uninstall "$PKG"
    A shell rm -rf /data/local/tmp/open-tango32
    echo "undo done"
    exit 0
fi

[ $# -ge 2 ] || die "usage: $0 <app-debug.apk> <t32selftest.apk> [outdir] | --undo"
APP_APK=$1
GUEST_APK=$2
OUT=${3:-./selftest-$(date +%Y%m%d-%H%M%S)}
[ -f "$APP_APK" ] || die "no $APP_APK"
[ -f "$GUEST_APK" ] || die "no $GUEST_APK"
mkdir -p "$OUT" || die "cannot create $OUT"

echo "== reinstall $PKG"
A uninstall "$PKG" >/dev/null 2>&1 || true
A install -t "$APP_APK" || die "install failed"

echo "== stage $GUEST"
A shell mkdir -p "$STAGE" || die "mkdir $STAGE failed"
A push "$GUEST_APK" "$STAGE/$GUEST.apk" || die "push failed"
A shell chmod 644 "$STAGE/$GUEST.apk"
# run-as works in the app's data dir (/data/user/0/<app>) as the app's user.
IMPORT=/data/user/0/$PKG/files/dev-import/$GUEST.apk
if ! A shell "run-as $PKG sh -c 'mkdir -p files/dev-import && cp $STAGE/$GUEST.apk files/dev-import/$GUEST.apk'"; then
    echo "selftest: run-as copy failed; the app reads $STAGE directly" >&2
    IMPORT=$STAGE/$GUEST.apk
fi

echo "== launch (import $IMPORT)"
T0=$(A shell "date '+%m-%d %H:%M:%S.000'" | tr -d '\r')
A shell am force-stop "$PKG"
A shell am start -W -n "$PKG/dev.armbat.MainActivity" \
    -e import "$IMPORT" -e launch "$GUEST" --ez autorun_exit true || die "am start failed"

# T32TEST lines from logcat, or from the app's own copy of it.
t32_lines() {
    { A shell "logcat -d -T '$T0' -s T32TEST:I"; A shell "cat $LOGS/logcat-*.txt 2>/dev/null"; } \
        | tr -d '\r' | grep "T32TEST"
}

echo "== wait for T32TEST DONE (up to ${TIMEOUT}s)"
started=$(date +%s)
pid_seen=0
while :; do
    if t32_lines | grep -q "T32TEST DONE"; then
        break
    fi
    pid=$(A shell pidof "$PKG" | tr -d '\r')
    if [ -n "$pid" ]; then
        pid_seen=1
    elif [ $pid_seen = 1 ]; then
        echo "selftest: $PKG died before DONE" >&2
        break
    fi
    [ $(( $(date +%s) - started )) -ge "$TIMEOUT" ] && { echo "selftest: timeout" >&2; break; }
    sleep 3
done
echo "elapsed $(( $(date +%s) - started ))s"

echo "== collect into $OUT"
A shell "logcat -d -v threadtime -T '$T0'" > "$OUT/logcat.txt"
A shell "logcat -d -b crash -v threadtime -T '$T0'" > "$OUT/logcat-crash.txt"
A pull "$LOGS" "$OUT/app-logs" >/dev/null 2>&1 || echo "selftest: no $LOGS" >&2
A shell "ls -lRa $EXT" > "$OUT/ls-external.txt" 2>&1
A shell "run-as $PKG ls -lRa files" > "$OUT/ls-internal.txt" 2>&1
A exec-out screencap -p > "$OUT/screen.png" 2>/dev/null || true
cat "$OUT/logcat.txt" "$OUT"/app-logs/logcat-*.txt 2>/dev/null | tr -d '\r' | grep "T32TEST" \
    | sed 's/.*T32TEST /T32TEST /' | awk '!seen[$0]++' > "$OUT/t32test.txt"
echo "app log lines about the launch steps (last 30):"
STEPS="$OUT/logcat.txt"
[ -s "$OUT/app-logs/current.log" ] && STEPS="$OUT/app-logs/current.log"
tr -d '\r' < "$STEPS" 2>/dev/null \
    | grep -E "dev import|dev launch|library: |launch|lifecycle|JNI_OnLoad|startup: |permissions|dex " | tail -n 30

echo
awk -v checks="$CHECKS" '
    /^T32TEST RESULT / {
        name = $3; status[name] = $4
        d = $0; sub(/^T32TEST RESULT [^ ]+ [^ ]+ ?/, "", d); detail[name] = d
    }
    /^T32TEST DONE / { done = $0 }
    END {
        n = split(checks, order, " ")
        printf "%-13s %-9s %s\n", "check", "result", "detail"
        for (i = 1; i <= n; i++) {
            c = order[i]; s = (c in status) ? status[c] : "MISSING"; d = detail[c]
            if (c == "abi" && s == "FAIL" && d ~ /running as 64-bit/ && d ~ /nativePtr=4/) s = "EXPECTED"
            if (c == "jni" && s == "PASS" && !(d ~ /arch=arm32/ && d ~ /ptr=4/)) s = "CHECK"
            if (s == "PASS" || s == "EXPECTED") ok++; else bad++
            if (length(d) > 110) d = substr(d, 1, 107) "..."
            printf "%-13s %-9s %s\n", c, s, d
        }
        printf "\n%s\n", (done == "" ? "no T32TEST DONE line" : done)
        printf "VERDICT %s: %d ok (PASS or EXPECTED), %d not ok of %d\n", (bad == 0 ? "PASS" : "FAIL"), ok, bad, n
        exit bad == 0 ? 0 : 1
    }
' "$OUT/t32test.txt" | tee "$OUT/table.txt"
rc=${PIPESTATUS[0]}
echo "raw: $OUT (logcat.txt, logcat-crash.txt, t32test.txt, app-logs/, ls-external.txt, ls-internal.txt, screen.png)"
echo "undo: $0 --undo"
exit "$rc"

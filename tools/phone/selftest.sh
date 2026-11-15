#!/usr/bin/env bash
# Throwback32: run the Tango32 self-test APK (club.tango32.selftest) inside the
# Throwback32 debug app and print one PASS/FAIL table. Runs on the computer the
# phone is plugged into; talks to the phone only through adb.
#
#   selftest.sh <app-debug.apk> <t32selftest.apk> [outdir]   install, import, launch, report
#   selftest.sh --undo                                       remove everything this script made
#
# Env: SERIAL (default <serial>), TIMEOUT seconds to wait for "T32TEST DONE"
# (default 240).
#
# What it changes on the phone (all undone by --undo):
#   - installs the debug app dev.armbat.debug (no root, no -g: only all-files
#     access is granted, with `appops`)
#   - creates /sdcard/armbat (the app's library folder) with a marker file and
#     the self-test APK in it; refuses to touch a /sdcard/armbat it did not make
# It never clears logcat, never uses su, never sets a prop.
#
# The import is armbat's own "copy an APK into the library folder" path; the
# launch is the debug app's dev hook `-e launch <package>`, whose other extras
# reach the guest (`--ez autorun_exit true` makes the self-test finish itself).
#
# Expected under Throwback32: `abi` FAILs with "running as 64-bit" because the
# host process is 64-bit; it is shown as EXPECTED when the native side still
# reports nativePtr=4. `jni` must show arch=arm32 ptr=4.

set -u
SERIAL=${SERIAL:-<serial>}
TIMEOUT=${TIMEOUT:-240}
PKG=dev.armbat.debug
GUEST=club.tango32.selftest
LIB=/sdcard/armbat
MARK=$LIB/.open-tango32
CHECKS="abi jni threads gles audio_java audio_opensl audio_aaudio net_caps net_http webview storage input sensors input_tap"

A() { adb -s "$SERIAL" "$@"; }
die() { echo "selftest: $*" >&2; exit 1; }

if [ "${1:-}" = "--undo" ]; then
    A shell am force-stop "$PKG"
    A uninstall "$PKG"
    if [ "$(A shell "[ -e $MARK ] && echo yes" | tr -d '\r')" = yes ]; then
        A shell rm -rf "$LIB"
    else
        echo "selftest: $LIB has no marker, left alone" >&2
    fi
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

# Refuse a library folder someone else made.
state=$(A shell "if [ -e $MARK ]; then echo ours; elif [ -e $LIB ]; then echo foreign; else echo none; fi" | tr -d '\r')
[ "$state" = foreign ] && die "$LIB exists and was not made by this script; stopping"

echo "== install $PKG"
A install -r -t "$APP_APK" || die "install failed"
A shell appops set --uid "$PKG" MANAGE_EXTERNAL_STORAGE allow || die "appops failed"

echo "== import $GUEST"
A shell mkdir -p "$LIB" || die "mkdir $LIB failed"
A shell touch "$MARK"
A push "$GUEST_APK" "$LIB/$GUEST-1.0.apk" || die "push failed"

echo "== launch"
T0=$(A shell "date '+%m-%d %H:%M:%S.000'" | tr -d '\r')
A shell am force-stop "$PKG"
A shell am start -W -n "$PKG/dev.armbat.MainActivity" \
    -e launch "$GUEST" --ez autorun_exit true || die "am start failed"

echo "== wait for T32TEST DONE (up to ${TIMEOUT}s)"
started=$(date +%s)
pid_seen=0
while :; do
    if A shell "logcat -d -T '$T0' -s T32TEST:I" | grep -q "T32TEST DONE"; then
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
grep "T32TEST" "$OUT/logcat.txt" | sed 's/.*T32TEST /T32TEST /' > "$OUT/t32test.txt"
A pull "$LIB/logs" "$OUT/armbat-logs" >/dev/null 2>&1 || true
A exec-out screencap -p > "$OUT/screen.png" 2>/dev/null || true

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
echo "raw: $OUT (logcat.txt, logcat-crash.txt, t32test.txt, armbat-logs/, screen.png)"
echo "undo: $0 --undo"
exit "$rc"

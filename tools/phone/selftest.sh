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
#   - installs the debug app dev.armbat.debug (no root, no -g, no appops: this
#     ROM refuses `appops set` from adb shell)
#   - creates the debug app's private library folder
#     /sdcard/Android/data/dev.armbat.debug/files/armbat with the self-test APK
#     in it. A debug build uses that folder when it exists and all-files access
#     is not granted (GuestStorage), so no permission is needed. Uninstalling
#     the app deletes it.
# --undo also removes /data/local/tmp/open-tango32 (bench.sh's folder).
# It never touches /sdcard/armbat, never clears logcat, never uses su, never
# sets a prop.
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
LIB=/sdcard/Android/data/$PKG/files/armbat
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

echo "== install $PKG"
A install -r -t "$APP_APK" || die "install failed"
# With all-files access the app uses /sdcard/armbat instead (GuestStorage).
if A shell appops get "$PKG" MANAGE_EXTERNAL_STORAGE | grep -q ': allow'; then
    die "$PKG has all-files access, so it reads /sdcard/armbat, not $LIB; run --undo first"
fi

echo "== import $GUEST into $LIB"
if ! A shell mkdir -p "$LIB"; then
    # adb shell may not create a missing Android/data/<package>; the app makes
    # its own files dir on its first start (GuestStorage.init).
    echo "selftest: mkdir failed; starting $PKG once so it creates its folder" >&2
    A shell am start -W -n "$PKG/dev.armbat.MainActivity" >/dev/null
    sleep 3
    A shell am force-stop "$PKG"
    A shell mkdir -p "$LIB" || die "mkdir $LIB failed"
fi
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

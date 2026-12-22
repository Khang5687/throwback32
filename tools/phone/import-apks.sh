#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: add a split install (a base APK plus its splits: the ABI config
# split, density or language splits, asset packs) to the debug app's library
# through its own `-e import` dev hook. A plain APK, an archive (.apks, .xapk,
# .apkm, .zip) and expansion files (.obb) go the same way, as the Add game
# button takes them. Runs on the computer the phone is plugged into; talks to
# the phone only through adb.
#
#   import-apks.sh <package> <folder with the APKs>     every *.apk in it
#   import-apks.sh <package> <file>...                  these files
#   import-apks.sh <package> --undo                     remove the staged copies
#
# Env: SERIAL (default: the one attached phone), TIMEOUT seconds to wait for the app's
# "dev import" log line (default 900; a 500 MB set takes a while), APP_PKG the
# container build to import into (default dev.armbat.debug; a tagged build is
# dev.armbat.debug.<tag>, the release build dev.throwback32).
#
# The app finds the base itself (the one APK whose manifest names no split) and
# keeps the splits next to it in its library as <stem>.splits/.
#
# What it changes on the phone:
#   - pushes the files to /data/local/tmp/open-tango32/apps/<package>/ and
#     copies them into the app's files/dev-import/<package>/ with `run-as`
#     (the app's SELinux domain may not read /data/local/tmp); both staged
#     copies are removed afterwards (or by --undo)
#   - force-stops the container build and starts it once with the extra
# It never installs a package, never uses su, never clears logcat, never sets
# a prop.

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
TIMEOUT=${TIMEOUT:-900}
[ -z "${APP_ID:-}" ] || { echo "import-apks: APP_ID is now APP_PKG" >&2; exit 2; }
PKG=${APP_PKG:-dev.armbat.debug}
case "$PKG" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*) ;; *) echo "import-apks: APP_PKG $PKG is not a container build" >&2; exit 2 ;; esac
case "$PKG" in *[!A-Za-z0-9._]*) echo "import-apks: APP_PKG $PKG is not a package name" >&2; exit 2 ;; esac
LOG=/sdcard/Android/data/$PKG/files/logs/current.log

A() { adb -s "$SERIAL" "$@"; }
die() { echo "import-apks: $*" >&2; exit 1; }

[ $# -ge 2 ] || die "usage: $0 <package> <folder> | <package> <file>... | <package> --undo"
GPKG=$1
shift
case "$GPKG" in
    *[!A-Za-z0-9._]*|'') die "$GPKG: not a package name" ;;
esac
STAGE=/data/local/tmp/open-tango32/apps/$GPKG
INTERNAL=files/dev-import/$GPKG

if [ "$1" = "--undo" ]; then
    A shell rm -rf "$STAGE"
    A shell "run-as $PKG rm -rf $INTERNAL" || true
    echo "undo done"
    exit 0
fi

files=()
if [ $# -eq 1 ] && [ -d "$1" ]; then
    for f in "$1"/*.apk; do
        [ -f "$f" ] && files+=("$f")
    done
else
    files=("$@")
fi
[ ${#files[@]} -ge 1 ] || die "no files given"
for f in "${files[@]}"; do
    [ -f "$f" ] || die "no $f"
    case "$f" in
        *.apk|*.apks|*.xapk|*.apkm|*.zip|*.obb) ;;
        *) die "$f: not an .apk, .apks, .xapk, .apkm, .zip or .obb" ;;
    esac
done

echo "== stage ${#files[@]} file(s) in $STAGE"
A shell rm -rf "$STAGE"
A shell mkdir -p "$STAGE" || die "mkdir $STAGE failed"
for f in "${files[@]}"; do
    A push "$f" "$STAGE/$(basename "$f")" >/dev/null || die "push $f failed"
done
A shell chmod 644 "$STAGE/*"
A shell "run-as $PKG sh -c 'rm -rf $INTERNAL && mkdir -p $INTERNAL && cp $STAGE/* $INTERNAL/'" \
    || die "run-as copy failed"
A shell rm -rf "$STAGE"

IMPORT=/data/user/0/$PKG/$INTERNAL
echo "== import $IMPORT"
before=$(A shell "grep -c -F 'dev import $IMPORT:' $LOG 2>/dev/null" | tr -d '\r')
before=${before:-0}
A shell am force-stop "$PKG"
A shell am start -W -n "$PKG/dev.armbat.MainActivity" -e import "$IMPORT" >/dev/null \
    || die "am start failed"
started=$(date +%s)
result=""
while :; do
    count=$(A shell "grep -c -F 'dev import $IMPORT:' $LOG 2>/dev/null" | tr -d '\r')
    if [ "${count:-0}" -gt "$before" ]; then
        result=$(A shell "grep -F -e 'dev import $IMPORT:' -e 'import set' $LOG" | tr -d '\r' | tail -n 3)
        break
    fi
    [ $(( $(date +%s) - started )) -ge "$TIMEOUT" ] && break
    sleep 3
done
A shell "run-as $PKG rm -rf $INTERNAL"
A shell am force-stop "$PKG"
[ -n "$result" ] || die "timeout: no 'dev import' line in $LOG"
printf '%s\n' "$result" | sed 's/^.*\(dev import \|import set\)/\1/'
case "$result" in
    *": added "*|*": replaced same-version file "*|*": already there: "*|*": expansion files in place for "*) echo "import-apks: done" ;;
    *) die "import did not add $GPKG (see above)" ;;
esac

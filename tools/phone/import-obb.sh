#!/usr/bin/env bash
# Throwback32 file, GPL-3; see COPYING.
#
# Throwback32: copy expansion files (OBB) into a guest's obb folder inside the
# Throwback32 debug app, through the app's own `-e import-obb` dev hook. Runs on
# the computer the phone is plugged into; talks to the phone only through adb.
#
#   import-obb.sh <main.N.pkg.obb> [patch.N.pkg.obb ...]   stage, import, report
#   import-obb.sh --undo                                    remove the staged copies
#
# Env: SERIAL (default <serial>), TIMEOUT seconds to wait for the app's
# "dev import-obb" log lines (default 600; a 1.2 GB file takes a while).
#
# The file names must keep the platform's form (main|patch).<version>.<package>.obb:
# the app reads the package from the name. Each file lands in
# <app tree>/android/obb/<package>/ (the debug app's private tree,
# /sdcard/Android/data/dev.armbat.debug/files/armbat/...).
#
# What it changes on the phone:
#   - pushes the files to /data/local/tmp/open-tango32/obb/ and, if the app
#     cannot read them there, copies them into the app's files/dev-import with
#     `run-as`; both staged copies are removed once the app has its own copy
#     (or by --undo)
#   - force-stops dev.armbat.debug and starts it once with the extra
# It never writes the phone's real /sdcard/Android/obb or /sdcard/Android/data
# folders of any game, never uses su, never clears logcat, never sets a prop.

set -u
SERIAL=${SERIAL:-<serial>}
TIMEOUT=${TIMEOUT:-600}
PKG=dev.armbat.debug
LOG=/sdcard/Android/data/$PKG/files/logs/current.log
STAGE=/data/local/tmp/open-tango32/obb
INTERNAL=/data/user/0/$PKG/files/dev-import

A() { adb -s "$SERIAL" "$@"; }
die() { echo "import-obb: $*" >&2; exit 1; }

if [ "${1:-}" = "--undo" ]; then
    A shell rm -rf "$STAGE"
    A shell "run-as $PKG rm -rf files/dev-import/obb" || true
    echo "undo done"
    exit 0
fi

[ $# -ge 1 ] || die "usage: $0 <main.N.pkg.obb> [patch.N.pkg.obb ...] | --undo"
for f in "$@"; do
    [ -f "$f" ] || die "no $f"
    case "$(basename "$f")" in
        main.*.obb|patch.*.obb) ;;
        *) die "$f: name must be (main|patch).<version>.<package>.obb" ;;
    esac
done

echo "== stage in $STAGE"
A shell mkdir -p "$STAGE" || die "mkdir $STAGE failed"
names=()
for f in "$@"; do
    name=$(basename "$f")
    A push "$f" "$STAGE/$name" || die "push $name failed"
    A shell chmod 644 "$STAGE/$name"
    names+=("$name")
done

# One app start with every path in the extra (':'-separated); waits for one
# "dev import-obb <path>:" line per path and prints them.
run_import() {
    local dir=$1 paths="" name
    for name in "${names[@]}"; do
        paths="${paths:+$paths:}$dir/$name"
    done
    echo "== import from $dir"
    A shell am force-stop "$PKG"
    A shell am start -W -n "$PKG/dev.armbat.MainActivity" -e import-obb "$paths" >/dev/null \
        || die "am start failed"
    local started
    started=$(date +%s)
    while :; do
        local lines
        lines=$(A shell "grep -F 'dev import-obb $dir/' $LOG 2>/dev/null" | tr -d '\r')
        if [ "$(printf '%s\n' "$lines" | grep -c 'dev import-obb')" -ge "${#names[@]}" ]; then
            printf '%s\n' "$lines" | sed 's/.*dev import-obb /dev import-obb /'
            return 0
        fi
        [ $(( $(date +%s) - started )) -ge "$TIMEOUT" ] && { echo "import-obb: timeout" >&2; return 1; }
        sleep 3
    done
}

result=$(run_import "$STAGE") || die "no result in $LOG"
echo "$result"
if printf '%s\n' "$result" | grep -q "unreadable"; then
    # The app's SELinux domain may not read /data/local/tmp; run-as can.
    echo "== app cannot read $STAGE; copying into its files dir with run-as"
    A shell "run-as $PKG mkdir -p files/dev-import/obb" || die "run-as mkdir failed"
    for name in "${names[@]}"; do
        A shell "run-as $PKG cp $STAGE/$name files/dev-import/obb/$name" || die "run-as cp $name failed"
    done
    A shell rm -rf "$STAGE"
    result=$(run_import "$INTERNAL/obb") || die "no result in $LOG"
    echo "$result"
    A shell "run-as $PKG rm -rf files/dev-import/obb"
else
    A shell rm -rf "$STAGE"
fi
A shell am force-stop "$PKG"
if [ "$(printf '%s\n' "$result" | grep -c ': copied ')" -ge "${#names[@]}" ]; then
    echo "import-obb: done"
else
    die "not every file was copied (see above)"
fi

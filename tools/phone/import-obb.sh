#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Throwback32: copy expansion files (OBB) into a guest's obb folder inside the
# Throwback32 debug app, through the app's own `-e import-obb` dev hook. Runs on
# the computer the phone is plugged into; talks to the phone only through adb.
#
#   import-obb.sh <main.N.pkg.obb> [patch.N.pkg.obb ...]   stage, import, report
#   import-obb.sh --undo                                    remove the staged copies
#
# Env: SERIAL (default: the one attached phone), TIMEOUT seconds to wait for the app's
# "dev import-obb" log lines (default 600; a 1.2 GB file takes a while), APP_PKG
# the container build to import into (default dev.armbat.debug; a tagged build
# is dev.armbat.debug.<tag>, the release build dev.throwback32).
#
# The file names must keep the platform's form (main|patch).<version>.<package>.obb:
# the app reads the package from the name. Each file lands in
# <app tree>/Android/obb/<package>/ (the debug app's private tree,
# /sdcard/Android/data/<APP_PKG>/files/armbat/...), which is where the
# guest looks: its Environment root is <app tree>, and its getObbDir(s) answer
# that folder.
#
# A file already there with the same size is left alone, and nothing is pushed
# when every file is: app-sweep.sh calls this for every row that has an obb/
# folder, and PvZ 2's is 650 MB. The app tree comes from the last
# "(library <tree>)" the app logged on an `import`; without one the app itself
# makes the same check after the push.
#
# What it changes on the phone:
#   - pushes the files to /data/local/tmp/open-tango32/obb/ and, if the app
#     cannot read them there, copies them into the app's files/dev-import with
#     `run-as`; both staged copies are removed once the app has its own copy
#     (or by --undo)
#   - force-stops the container build and starts it once with the extra
# It never writes the phone's real /sdcard/Android/obb or /sdcard/Android/data
# folders of any game, never uses su, never clears logcat, never sets a prop.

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
TIMEOUT=${TIMEOUT:-600}
[ -z "${APP_ID:-}" ] || { echo "import-obb: APP_ID is now APP_PKG" >&2; exit 2; }
PKG=${APP_PKG:-dev.armbat.debug}
case "$PKG" in dev.armbat|dev.armbat.*|dev.throwback32|dev.throwback32.*) ;; *) echo "import-obb: APP_PKG $PKG is not a container build" >&2; exit 2 ;; esac
case "$PKG" in *[!A-Za-z0-9._]*) echo "import-obb: APP_PKG $PKG is not a package name" >&2; exit 2 ;; esac
LOG=/sdcard/Android/data/$PKG/files/logs/current.log
STAGE=/data/local/tmp/open-tango32/obb
INTERNAL=/data/user/0/$PKG/files/dev-import

A() { adb -s "$SERIAL" "$@"; }
die() { echo "import-obb: $*" >&2; exit 1; }

if [ "${1:-}" = "--undo" ]; then
    A shell rm -rf "$STAGE"
    A shell "run-as $PKG sh -c 'rm -rf files/dev-import/obb*'" || true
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

# Every run stages under its own folder name, so the app's log lines of this
# run are told apart from older runs' by path alone, across a log rotation too.
RUN=$(date +%Y%m%d-%H%M%S)-$$
names=()
for f in "$@"; do
    names+=("$(basename "$f")")
done

tree=$(A shell "grep -o '(library [^)]*)' $LOG 2>/dev/null" | tr -d '\r' | tail -1 \
    | sed 's/^(library //; s/)$//')
if [ -n "$tree" ]; then
    have=0
    for f in "$@"; do
        name=$(basename "$f")
        package=${name#*.}
        package=${package#*.}
        package=${package%.obb}
        size=$(A shell "stat -c %s '$tree/Android/obb/$package/$name' 2>/dev/null" | tr -d '\r')
        [ "$size" = "$(stat -c %s "$f")" ] && have=$((have + 1))
    done
    if [ "$have" -eq "${#names[@]}" ]; then
        echo "import-obb: already there: ${names[*]} in $tree"
        exit 0
    fi
fi

STAGE=$STAGE/$RUN
echo "== stage in $STAGE"
A shell mkdir -p "$STAGE" || die "mkdir $STAGE failed"
for f in "$@"; do
    name=$(basename "$f")
    A push "$f" "$STAGE/$name" || die "push $name failed"
    A shell chmod 644 "$STAGE/$name"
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
        # current.1.log is where a line went if the log rotated meanwhile.
        lines=$(A shell "grep -hF 'dev import-obb $dir/' $LOG ${LOG%.log}.1.log 2>/dev/null" | tr -d '\r')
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
    A shell "run-as $PKG mkdir -p files/dev-import/obb-$RUN" || die "run-as mkdir failed"
    for name in "${names[@]}"; do
        A shell "run-as $PKG cp $STAGE/$name files/dev-import/obb-$RUN/$name" || die "run-as cp $name failed"
    done
    A shell rm -rf "$STAGE"
    result=$(run_import "$INTERNAL/obb-$RUN") || die "no result in $LOG"
    echo "$result"
    A shell "run-as $PKG rm -rf files/dev-import/obb-$RUN"
else
    A shell rm -rf "$STAGE"
fi
A shell am force-stop "$PKG"
if [ "$(printf '%s\n' "$result" | grep -cE ': (copied|already there:) ')" -ge "${#names[@]}" ]; then
    echo "import-obb: done"
else
    die "not every file was copied (see above)"
fi

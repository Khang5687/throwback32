#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Keeps the saved translations of all games together under 1 GB. Under the module each game's runtime
# writes its own file, <code cache>/translations/<package>-f?l?n?c?.tb32code (up to 256 MB), and cannot see
# the other games' files, so this trims across them. crashwatch.sh runs it in the background once at its
# start and after each exit of one of our processes.
#
# Deletes the least recently played files first (the runtime sets a file's time when its game opens it).
# Touches only /data/user/*/*/code_cache/translations/*.tb32code. Skips a file whose game runs now (pidof
# <package>) or that a process holds (the runtime keeps a flock on its file while it runs). One run at a
# time (the guard directory savedtrim.run in the state directory; crashwatch.sh clears a stale one).
#
# Usage: savedtrim.sh [state dir] [user data root]   (defaults /data/adb/throwback32, /data/user; tests pass others)
MODDIR=${0%/*}
. "$MODDIR/common.sh"
[ -n "$1" ] && TB32_STATE=$1 && TB32_LOG=$1/tb32.log
ROOT=${2:-/data/user}
# In KB: a 32-bit shell still counts 2 TB.
LIMIT_KB=1048576
GUARD=$TB32_STATE/savedtrim.run

mkdir -p "$TB32_STATE"
mkdir "$GUARD" 2>/dev/null || exit 0
trap 'rmdir "$GUARD" 2>/dev/null' EXIT

# "<time> <KB> <path>" per file, oldest first. Package names and user ids hold no spaces.
list=$(
  for f in "$ROOT"/*/*/code_cache/translations/*.tb32code; do
    # The game owns these folders: no links, and no name that breaks the list's lines (a newline).
    [ -f "$f" ] && [ ! -L "$f" ] && [ ! -L "${f%/*}" ] && [ ! -L "${f%/*/*}" ] || continue
    case ${f##*/} in *[!A-Za-z0-9._-]*) continue ;; esac
    set -- $(stat -c '%Y %s' "$f" 2>/dev/null)
    [ -n "$2" ] || continue
    echo "$1 $((($2 + 1023) / 1024)) $f"
  done | sort -n
)
[ -n "$list" ] || exit 0
total=0
for kb in $(echo "$list" | cut -d' ' -f2); do total=$((total + kb)); done
[ "$total" -gt "$LIMIT_KB" ] || exit 0

has_flock=0
command -v flock >/dev/null 2>&1 && has_flock=1
echo "$list" | while read -r _ kb f; do
  [ "$total" -gt "$LIMIT_KB" ] || break
  # <root>/<user>/<package>/code_cache/translations/<file>
  pkg=${f#"$ROOT"/*/}
  pkg=${pkg%%/*}
  if pidof "$pkg" >/dev/null 2>&1; then
    tb32_log "savedtrim: kept $f, $pkg runs"
    continue
  fi
  if [ "$has_flock" = 1 ]; then
    # Taken while it is deleted: a game starting meanwhile finds the file held and runs without it.
    # The game owns the folder and can put a pipe there after the checks above; opening one waits for good, so the
    # try gets 5 s. (Opening with <> does not wait, but as root it would also make a file behind a link.)
    ( exec 8<"$f" && flock -n -x 8 && rm -f "$f" ) 2>/dev/null &
    try=$!
    for _ in 1 2 3 4 5; do
      kill -0 $try 2>/dev/null || break
      sleep 1
    done
    kill -9 $try 2>/dev/null
  else
    rm -f "$f"
  fi
  if [ -e "$f" ]; then
    tb32_log "savedtrim: kept $f, in use"
    continue
  fi
  total=$((total - kb))
  tb32_log "savedtrim: dropped $f ($((kb / 1024)) MB, least recently played; all saved translations were over 1 GB)"
done
exit 0

#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Crash watcher. service.sh starts it once the boot completed; it runs as root for the whole boot.
#
# It notes every app process our zygote (tb32_zygote_pid) forks (am_proc_start, parent pid = the zygote) and,
# when one of them dies (am_proc_died), keeps a record if its log or the platform's exit record says it
# crashed: crashes/<time ms>-<pid>/ with meta (key=value), exit.txt (its `dumpsys activity exit-info`
# block), log.txt (its logcat) and, for a native crash, tombstone.txt (the head of the platform's tombstone:
# module 0.2.1 ends a guest crash with abort(), the runtime's "guest killed by signal ..." line as the abort
# message). Then it tells the Throwback32 app (broadcast ROOT_CRASH), which turns the
# record into a crash report under the user's choice (review screen, Send). Nothing leaves the phone here.
# A swipe from recents, a low-memory kill or a normal exit leaves no record.
#
# It also keeps all games' saved translations together under 1 GB (savedtrim.sh): once at its start, and in
# the background after each exit of one of our processes, once that exit's record has been started. And it takes
# the games' requests for old-style storage (storage.sh).
#
# Usage: crashwatch.sh [state dir]   (default /data/adb/throwback32; tests pass another)
MODDIR=${0%/*}
. "$MODDIR/common.sh"
[ -n "$1" ] && TB32_STATE=$1 && TB32_LOG=$1/tb32.log
CRASHES=$TB32_STATE/crashes
TOMBSTONES=/data/tombstones
KEEP=20
LOG_LINES=1500
ACTION=dev.throwback32.action.ROOT_CRASH
# FLAG_RECEIVER_INCLUDE_BACKGROUND | FLAG_INCLUDE_STOPPED_PACKAGES: a manifest receiver in an app that is
# not running gets it too.
FLAGS=0x01000020

# The fields of an event line "... I am_proc_died: [0,12345,com.game,900,19]", one per line.
fields() {
  b=${1#*[}
  b=${b%]*}
  echo "$b" | tr ',' '\n'
}

# Milliseconds of an epoch-format line's first word "1763540000.123".
event_ms() {
  set -- $1
  s=${1%.*}
  ms=${1#*.}
  echo "$s${ms}"
}

# 0 when the log or the exit record of a dead process says it crashed (CrashReportBuilder decides the
# rest). Exit reasons: 4 crash, 5 crash-native, 6 anr; 2 signaled with a core-dump signal.
crashed() {
  dir=$1
  grep -q -E 'guest killed by signal|FatalError called by the guest|AndroidRuntime *: FATAL EXCEPTION|Fatal signal [0-9]' \
    "$dir/log.txt" 2>/dev/null && return 0
  reason=$(sed -n 's/.* reason=\([0-9]*\).*/\1/p' "$dir/exit.txt" 2>/dev/null | head -n 1)
  status=$(sed -n 's/.* status=\(-\{0,1\}[0-9]*\).*/\1/p' "$dir/exit.txt" 2>/dev/null | head -n 1)
  case "$reason" in
    4 | 5 | 6) return 0 ;;
    2) case "$status" in 4 | 5 | 6 | 7 | 8 | 11 | 31) return 0 ;; esac ;;
  esac
  return 1
}

# The exit-info block of pid $2 for package $1 (dumpsys prints one "ApplicationExitInfo #n:" block each).
exit_block() {
  dumpsys activity exit-info "$1" 2>/dev/null | awk -v pid="$2" '
    /ApplicationExitInfo #/ { if (keep) exit; block = $0; inblock = 1; next }
    inblock && /^ *package: / { if (keep) exit; inblock = 0; next }
    inblock { block = block "\n" $0; if ($0 ~ ("[ \t]pid=" pid "([ \t]|$)")) keep = 1 }
    END { if (keep) print block }'
}

# The head of pid $1's tombstone, written since $2 (epoch ms): crash_dump writes one for a native crash or an
# abort. Up to its memory dumps (registers, the crashing thread's backtrace), at most 200 lines; the app keeps
# less still (RootCrashes.tombstoneLines).
tombstone_of() {
  since=$(($2 / 1000))
  for t in $(ls -t "$TOMBSTONES"/tombstone_[0-9]* 2>/dev/null | grep -v '\.pb$' | head -n 5); do
    [ "$(stat -c %Y "$t" 2>/dev/null)" -ge "$since" ] 2>/dev/null || continue
    grep -q -m 1 "^pid: $1, " "$t" || continue
    awk '/^memory near |^memory map |^--- --- ---/ || NR > 200 { exit } { print }' "$t"
    return 0
  done
  return 1
}

# Background: the record of one dead process of ours.
record() {
  set +f
  pid=$1 proc=$2 start=$3 died=$4
  pkg=${proc%%:*}
  tmp=$CRASHES/.new-$pid
  rm -rf "$tmp"
  mkdir -p "$tmp" || return
  # The exit record can take a moment to appear; the log is read once the process's last lines are in.
  sleep 1
  n=0
  while [ $n -lt 5 ]; do
    exit_block "$pkg" "$pid" > "$tmp/exit.txt"
    [ -s "$tmp/exit.txt" ] && break
    n=$((n + 1))
    sleep 1
  done
  logcat -d -b main,system,crash -v threadtime --pid="$pid" -t "$LOG_LINES" > "$tmp/log.txt" 2>/dev/null
  if ! crashed "$tmp"; then
    rm -rf "$tmp"
    return
  fi
  # A native crash (exit reason 5, or bionic's "Fatal signal" line): its tombstone, once crash_dump wrote it.
  if grep -q -E ' reason=5 ' "$tmp/exit.txt" 2>/dev/null || grep -q 'Fatal signal [0-9]' "$tmp/log.txt" 2>/dev/null; then
    n=0
    while [ $n -lt 3 ]; do
      tombstone_of "$pid" "$start" > "$tmp/tombstone.txt" && break
      n=$((n + 1))
      sleep 1
    done
    [ -s "$tmp/tombstone.txt" ] || rm -f "$tmp/tombstone.txt"
  fi
  {
    echo "package=$pkg"
    echo "process=$proc"
    echo "pid=$pid"
    echo "start=$start"
    echo "time=$died"
  } > "$tmp/meta"
  mv "$tmp" "$CRASHES/$died-$pid" || { rm -rf "$tmp"; return; }
  tb32_log "crashwatch: kept $proc pid $pid"
  # Newest KEEP records stay.
  ls -1 "$CRASHES" | grep -E '^[0-9]+-[0-9]+$' | sort -r | tail -n +$((KEEP + 1)) | while read -r old; do
    rm -rf "${CRASHES:?}/$old"
  done
  am broadcast -a "$ACTION" -f "$FLAGS" >/dev/null 2>&1
}

number() { case "$1" in '' | *[!0-9]*) return 1 ;; esac; }

# An event line is "<time> <uid> <pid> <tid> I <tag>: [<fields>]". Only the system server's own count (uid 1000; logd
# has it from the kernel), and only a number is taken for a pid.
watch_events() {
  ours=' '
  set -f # a line is split into words, never matched against files
  logcat -b events -v epoch -v uid -T 1 -s am_proc_start am_proc_died 2>/dev/null | while IFS= read -r line; do
    set -- $line
    case "$2 $5" in '1000 I' | 'system I') ;; *) continue ;; esac
    case "$6" in
      am_proc_start:)
        # [user, pid, uid, process, type, component]
        set -- $(fields "$line")
        pid=$2
        number "$pid" || continue
        z=$(tb32_zygote_pid)
        [ -n "$z" ] || continue
        ppid=$(sed -n 's/^PPid:[[:space:]]*//p' "/proc/$pid/status" 2>/dev/null)
        [ "$ppid" = "$z" ] || continue
        ours="$ours$pid:$(event_ms "$line") "
        ;;
      am_proc_died:)
        # [user, pid, process, oom adj, proc state]
        set -- $(fields "$line")
        pid=$2
        proc=$3
        number "$pid" || continue
        case "$ours" in *" $pid:"*) ;; *) continue ;; esac
        start=${ours#*" $pid:"}
        start=${start%% *}
        ours=$(echo "$ours" | sed "s/ $pid:[0-9]* / /")
        record "$pid" "$proc" "$start" "$(event_ms "$line")" </dev/null &
        trim_saved
        ;;
    esac
  done
}

# A game asks for old-style storage with one line, tag tb32storage, in the crash buffer: "<time> <uid> <pid> <tid> I
# tb32storage: ask". Only its uid and pid are used; logd takes them from the sender's socket. A game says it up to
# three times: an app is looked at once in 5 s. Each look has a process of its own, so no game waits for another's.
watch_storage() {
  set -f # the line is split into words, never matched against files
  since=0 seen=' '
  logcat -b crash -v epoch -v uid -T 1 -s tb32storage 2>/dev/null | while IFS= read -r line; do
    set -- $line
    [ "$# $5 $6 $7" = '7 I tb32storage: ask' ] && number "$2" && number "$3" || continue
    read -r up _ < /proc/uptime
    [ $((${up%.*} - since)) -lt 5 ] || since=${up%.*} seen=' '
    case "$seen" in *" $2 "*) continue ;; esac
    seen="$seen$2 "
    sh "$MODDIR/storage.sh" grant "$3" "$2" </dev/null >/dev/null 2>&1 &
  done
}

# Background: all games' saved translations under 1 GB. savedtrim.sh runs one at a time and returns at once
# while another runs.
trim_saved() {
  sh "$MODDIR/savedtrim.sh" "$TB32_STATE" </dev/null >/dev/null 2>&1 &
}

mkdir -p "$CRASHES"
rm -rf "$CRASHES"/.new-*
# A trim cut off with the last watcher (a module update, a kill) leaves its guard behind.
rmdir "$TB32_STATE/savedtrim.run" 2>/dev/null
tb32_log "crashwatch: started"
logcat -b events -v epoch -v uid -d -t 1 >/dev/null 2>&1 ||
  tb32_log "crashwatch: this phone's logcat does not name the sender of a line; no crash is kept"
trim_saved
# logcat ends when logd restarts; start again.
{
  # First the games of earlier boots: from here on the list only grows.
  sh "$MODDIR/storage.sh" apply </dev/null >/dev/null 2>&1
  while :; do
    watch_storage
    sleep 5
  done
} &
while :; do
  watch_events
  sleep 5
done

#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Old-style storage (the LEGACY_STORAGE app op) for one 32-bit game that Android refused a file in its own folder
# (src/runtime/storage_access.cpp). The game writes one line to the crash buffer; crashwatch.sh hands this script
# the pid and uid logd saw on it. Nothing else of the request is used: package and user come from /proc and the
# package manager, so a game gets the mode for itself or nobody does.
#
# Usage: storage.sh grant <pid> <uid>   the package of that process, if it passes every check
#        storage.sh apply               at boot (crashwatch.sh, before any grant): the listed packages again, those
#                                       that still pass
#
# Each one is listed in TB32_STORAGE ("user package mode-before"), outside the module's state folder:
# storage-restore.sh, copied to /data/adb/service.d, puts the old modes back once the module is turned off or
# removed.
MODDIR=${0%/*}
. "$MODDIR/common.sh"
TB32_STORAGE=/data/adb/tb32-storage
TB32_RESTORE=/data/adb/service.d/tb32-storage.sh
TB32_PROC=${TB32_PROC:-/proc} # tests pass another

# 0 when package $2 of user $1 may have old-style storage: a 32-bit app with a uid of its own, targetSdk 29 or older
# (Android does not give the mode to a newer app, but honours it up to 34), with the storage permission granted.
# Every ABI and targetSdk in the package's dump has to fit, not only the first.
eligible() {
  dumpsys package "$2" 2> /dev/null | awk '
    /^ *sharedUser=/ { no = 1 }
    /^ *primaryCpuAbi=/ { abi = 1; if ($0 !~ /=armeabi(-v7a)?$/) no = 1 }
    { while (match($0, /targetSdk=[0-9]+/)) {
        sdk = 1
        if (substr($0, RSTART + 10, RLENGTH - 10) + 0 > 29) no = 1
        $0 = substr($0, RSTART + RLENGTH)
      } }
    END { exit !(abi && sdk && !no) }' || return 1
  [ "$(dumpsys package check-permission android.permission.WRITE_EXTERNAL_STORAGE "$2" "$1" 2> /dev/null)" = 0 ]
}

# A line for the log that is there already is not written again.
say_once() { grep -qF "$1" "$TB32_LOG" 2> /dev/null || tb32_log "$1"; }

# The uid's mode of package $2 of user $1; empty when none is set.
mode_of() {
  cmd appops get --user "$1" "$2" LEGACY_STORAGE 2> /dev/null |
    sed -n 's/^Uid mode: LEGACY_STORAGE: \([a-z]*\).*/\1/p' | head -n 1
}

set_mode() { cmd appops set --user "$1" --uid "$2" LEGACY_STORAGE "$3" < /dev/null > /dev/null 2>&1; }

listed() { awk -v u="$1" -v p="$2" '$1 == u && $2 == p { f = 1 } END { exit !f }' "$TB32_STORAGE" 2> /dev/null; }

unlist() {
  awk -v u="$1" -v p="$2" '$1 != u || $2 != p' "$TB32_STORAGE" > "$TB32_STORAGE.new" &&
    mv -f "$TB32_STORAGE.new" "$TB32_STORAGE"
}

install_restore() {
  mkdir -p "${TB32_RESTORE%/*}" && cp "$MODDIR/storage-restore.sh" "$TB32_STATE/restore.$$" &&
    chmod 755 "$TB32_STATE/restore.$$" && mv -f "$TB32_STATE/restore.$$" "$TB32_RESTORE"
}

# Old-style storage for package $2 of user $1. The way back is in place before the mode changes.
allow() {
  _was=$(mode_of "$1" "$2")
  [ "$_was" = allow ] && return 0
  install_restore || { tb32_log "storage: cannot write $TB32_RESTORE; $2 left alone"; return 1; }
  listed "$1" "$2" || echo "$1 $2 ${_was:-default}" >> "$TB32_STORAGE" || return 1
  _n=0
  while [ $_n -lt 3 ]; do
    set_mode "$1" "$2" allow
    # Android's own sync of permissions to app ops may write over the first set (PermissionPolicyService).
    sleep 1
    if [ "$(mode_of "$1" "$2")" = allow ]; then
      tb32_log "storage: $2 (user $1) has old-style storage"
      return 0
    fi
    _n=$((_n + 1))
  done
  say_once "storage: Android did not keep old-style storage for $2 (user $1)"
  return 1
}

# The request of process $1, sent as uid $2: only a child of our zygote, only an app's own uid, only one package of
# that uid.
grant() {
  case "$1" in '' | *[!0-9]*) return 1 ;; esac
  _zygote=$(tb32_zygote_pid)
  _status=$TB32_PROC/$1/status
  [ -n "$_zygote" ] && [ "$(sed -n 's/^PPid:[[:space:]]*//p' "$_status" 2> /dev/null)" = "$_zygote" ] || return 1
  _uid=$(sed -n 's/^Uid:[[:space:]]*\([0-9]*\).*/\1/p' "$_status" 2> /dev/null)
  [ -n "$_uid" ] && [ "$_uid" = "$2" ] || return 1
  _app=$((_uid % 100000))
  _user=$((_uid / 100000))
  [ $_app -ge 10000 ] && [ $_app -le 19999 ] || return 1
  _pkg=$(cmd package list packages --uid "$_uid" --user "$_user" 2> /dev/null | sed -n 's/^package:\([^ ]*\).*/\1/p')
  # More than one line (a shared uid) holds a newline, which is refused too.
  case "$_pkg" in '' | *[!a-zA-Z0-9._]*) return 1 ;; esac
  if ! eligible "$_user" "$_pkg"; then
    say_once "storage: $_pkg (user $_user) asked, not given: needs a 32-bit app, targetSdk 29 or older, the storage permission"
    return 1
  fi
  allow "$_user" "$_pkg"
}

# Android may set the mode back at boot, before it knows the app had it. An app that changed since (updated to 64-bit
# or a newer targetSdk, permission taken back, uninstalled) gets its old mode and leaves the list once that held.
apply() {
  [ -s "$TB32_STORAGE" ] || return 0
  install_restore # the one of this module version
  cat "$TB32_STORAGE" | while read -r _u _p _old; do
    if eligible "$_u" "$_p" < /dev/null; then
      allow "$_u" "$_p" < /dev/null
    else
      set_mode "$_u" "$_p" "$_old"
      sleep 1
      [ "$(mode_of "$_u" "$_p" < /dev/null)" = allow ] || unlist "$_u" "$_p"
    fi
  done
}

case "$1" in
  grant) grant "$2" "$3" ;;
  apply) apply ;;
  *) exit 2 ;;
esac

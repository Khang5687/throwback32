# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Shared by the Throwback32 module scripts. POSIX sh (BusyBox ash of KernelSU, Magisk or APatch).
# The root tools start scripts with umask 0, and what they write is for root to change only.
umask 022
TB32_STATE=/data/adb/throwback32
TB32_LOG=$TB32_STATE/tb32.log
TB32_STAGE=/mnt/tb32
# TB32_SRC, the mount source name, is set per root tool by tb32_root_tool (below).
TB32_RC=/system_ext/etc/init/init.otranslator.zygote.rc

# name=value, set with resetprop -n in post-fs-data (before init reaches zygote-start). Not persisted.
TB32_PROPS='ro.vendor.oplus.tango_binfmt_misc_support=1
ro.vendor.oplus.app32_boost_support=1
ro.product.cpu.abilist32=armeabi-v7a,armeabi
ro.product.cpu.abilist=arm64-v8a,armeabi-v7a,armeabi
ro.system.product.cpu.abilist=arm64-v8a,armeabi-v7a,armeabi
ro.system.product.cpu.abilist32=armeabi-v7a,armeabi
ro.vendor.product.cpu.abilist=arm64-v8a,armeabi-v7a,armeabi
ro.vendor.product.cpu.abilist32=armeabi-v7a,armeabi
debug.wm.disable_deprecated_abi_dialog=true'
# debug.wm.disable_deprecated_abi_dialog: no "This is a 32-bit app" box (AppWarnings) while the module is on;
# like the other props it is gone after a reboot with the module off.
# Not ro.dalvik.vm.isa.arm=arm64: LoadedApk.adjustNativeLibraryPaths compares that value with the 64-bit
# runtime's ISA, so every 64-bit process would pick the 32-bit libs of a 64/32 package (WebView, Play
# services) and fail to load them.

# Pid of the second zygote: init's service on OnePlus, else the one tb32_slot keeps running (own.sh).
tb32_zygote_pid() {
  if [ -f "$TB32_RC" ]; then
    getprop init.svc_debug_pid.zygote_tango
  else
    cat "$TB32_STATE/slot.pid" 2>/dev/null
  fi
}

tb32_log() {
  mkdir -p "$TB32_STATE" 2>/dev/null
  echo "$(date '+%F %T') $*" >> "$TB32_LOG" 2>/dev/null
  return 0
}

# tb32_put <file> <text>: the whole new content or the old one, never a file cut short by a power loss.
tb32_put() { echo "$2" > "$1.new" && mv -f "$1.new" "$1"; }

# tb32_choice <name> <package> <value>: what the user picked for one game, as the property
# debug.armbat.<name>.<package>, which the game reads at its start (src/runtime/choice.h). Android lets every app
# read debug.* and none set it. It ends with the boot: choice.sh sets it again. '' is no choice. setprop, which every
# shell has; so never in post-fs-data, where init does not answer it.
tb32_choice() { setprop "debug.armbat.$1.$2" "$3"; }

# tb32_sync <file>...: what was done to these files (written, renamed or removed) outlasts a power loss from here
# on. Only them and their folders: plain sync also waits for all that other programs wrote, seconds after a big
# install. The folder keeps the name, and on f2fs its fsync is a checkpoint, which flushes the drive too. fsync is
# in the BusyBox of KernelSU, Magisk and APatch, and in Android's toybox. Paths without spaces.
tb32_sync() {
  _files= _folders=
  for _f in "$@"; do
    [ ! -e "$_f" ] || _files="$_files $_f"
    case "$_folders " in *" ${_f%/*} "*) ;; *) _folders="$_folders ${_f%/*}" ;; esac
  done
  # shellcheck disable=SC2086
  fsync $_files $_folders 2> /dev/null && return
  sync
}

# 0 when the tango32 module is installed and not turned off: it owns the same service and file.
tb32_tango32_on() {
  [ -d /data/adb/modules/tango32 ] || return 1
  [ -e /data/adb/modules/tango32/disable ] && return 1
  [ -e /data/adb/modules/tango32/remove ] && return 1
  return 0
}

# Root tool that runs this script: ksu, apatch or magisk; empty when none is found. Each module manager sets
# its own variable for module scripts (APATCH, KSU, MAGISK_VER_CODE). APatch is checked first so that a
# manager which sets more than one variable is never taken for Magisk. Without a variable, the tool's own
# files decide. Sets TB32_TOOL, TB32_TOOL_NAME (for messages) and TB32_SRC.
# TB32_SRC is the source name of our mounts. NeoZygisk hides mounts by the root tool's name from 64-bit apps:
# "KSU", "APatch" or "magisk" (unmount.cpp, mount_source_name); any other name would stay visible to them.
tb32_root_tool() {
  TB32_TOOL=
  if [ "$APATCH" = true ]; then TB32_TOOL=apatch
  elif [ "$KSU" = true ]; then TB32_TOOL=ksu
  elif [ -n "$MAGISK_VER_CODE" ]; then TB32_TOOL=magisk
  elif [ -e /data/adb/apd ]; then TB32_TOOL=apatch
  elif [ -e /data/adb/ksud ] || [ -e /data/adb/ksu/bin/ksud ]; then TB32_TOOL=ksu
  elif [ -e /data/adb/magisk/magisk ] || [ -e /data/adb/magisk/magiskpolicy ]; then TB32_TOOL=magisk
  fi
  case "$TB32_TOOL" in
    ksu) TB32_SRC=KSU TB32_TOOL_NAME=KernelSU ;;
    apatch) TB32_SRC=APatch TB32_TOOL_NAME=APatch ;;
    magisk) TB32_SRC=magisk TB32_TOOL_NAME=Magisk ;;
    *) TB32_SRC= TB32_TOOL_NAME= ;;
  esac
  [ -n "$TB32_TOOL" ]
}

# Centiseconds since boot, from /proc/uptime ("123.45 ..."); shell only. The fraction is read with a leading 1
# so that "07" is not taken for octal.
tb32_uptime_cs() {
  read -r up _ < /proc/uptime
  echo $((${up%.*} * 100 + 1${up#*.} - 100))
}

# Logs how long the calling script has run since it set TB32_T0 (tb32_uptime_cs). APatch kills post-fs-data
# after 10 s (apatch.dev/apm-guide.html), so a run over 5 s is logged as slow.
tb32_log_elapsed() {
  _ms=$((($(tb32_uptime_cs) - TB32_T0) * 10))
  _slow=
  [ "$_ms" -gt 5000 ] && _slow=" SLOW: over 5 s, APatch stops the stage at 10 s"
  tb32_log "$1: took $_ms ms (root tool ${TB32_TOOL:-none})$_slow"
}

# KernelSU: makes the kernel take our mounts away from every app whose "Umount modules" is on (the default), at the
# app's uid switch, in the app's own mount namespace (post-fs-data.sh, once the mounts are there). Our zygote's
# children lose them too; the one file they load after that reaches them as a descriptor (src/nb/tb32_nb.cpp).
# Without this, or with a ksud that has no such commands, apps see the mounts, as before. A metamodule turns the
# unmounting on by itself; without one notify-module-mounted does. NeoZygisk turns the kernel's unmounting off and
# unmounts by itself: the list then does nothing, and it is left off. Magisk and APatch: nothing here.
tb32_hide_mounts() {
  [ "$TB32_TOOL" = ksu ] || return 0
  _ksud=$(command -v ksud) || _ksud=/data/adb/ksud
  _hidden=
  for _m in "$TB32_STAGE" /system/bin /system/lib64; do
    grep -q "^$TB32_SRC $_m " /proc/mounts || continue
    # 2: MNT_DETACH, the mount goes even while something holds it open.
    if "$_ksud" kernel umount add "$_m" -f 2 < /dev/null > /dev/null 2>&1; then _hidden="$_hidden $_m"; fi
  done
  if [ -n "$_hidden" ] && "$_ksud" kernel notify-module-mounted < /dev/null > /dev/null 2>&1; then
    tb32_log "hide:$_hidden on KernelSU's umount list, for apps with \"Umount modules\" on (NeoZygisk, if installed, unmounts by itself instead)"
  else
    tb32_log "hide: this KernelSU took no umount list; apps see our mounts"
  fi
  return 0
}

# Applies sepolicy.rule to the running policy, for Magisk and APatch (post-fs-data.sh). Both load the file
# themselves; saying it again before init starts zygote_tango costs little, and the log shows whether this
# tool could. KernelSU is left alone: its own loading is what the phone tests proved.
tb32_sepolicy_live() {
  if ! command -v magiskpolicy > /dev/null 2>&1; then
    tb32_log "sepolicy: no magiskpolicy; relying on the tool loading sepolicy.rule"
    return 0
  fi
  if magiskpolicy --live --apply "$MODDIR/sepolicy.rule" > /dev/null 2>&1; then
    tb32_log "sepolicy: sepolicy.rule applied live"
  else
    tb32_log "sepolicy: live apply failed; relying on the tool loading sepolicy.rule"
  fi
  return 0
}

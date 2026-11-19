# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Shared by the Throwback32 module scripts. POSIX sh (KernelSU BusyBox ash).
TB32_STATE=/data/adb/throwback32
TB32_LOG=$TB32_STATE/tb32.log
TB32_STAGE=/mnt/tb32
TB32_SRC=KSU  # mount source name: NeoZygisk hides "KSU" mounts from 64-bit apps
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

tb32_log() {
  mkdir -p "$TB32_STATE" 2>/dev/null
  echo "$(date '+%F %T') $*" >> "$TB32_LOG" 2>/dev/null
  return 0
}

# 0 when the tango32 module is installed and not turned off: it owns the same service and file.
tb32_tango32_on() {
  [ -d /data/adb/modules/tango32 ] || return 1
  [ -e /data/adb/modules/tango32/disable ] && return 1
  [ -e /data/adb/modules/tango32/remove ] && return 1
  return 0
}

# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Install-time gates. Sourced by the KernelSU, Magisk or APatch installer after the files are in $MODPATH.
[ "$ARCH" = arm64 ] || abort "! Needs an arm64 device (ARCH=$ARCH)"
# The installer sets APATCH, KSU or MAGISK_VER_CODE; common.sh (in the zip) says which one this is.
. "$MODPATH/common.sh"
tb32_root_tool || abort "! Needs KernelSU, Magisk or APatch"
if [ ! -f "$TB32_RC" ]; then
  # No OnePlus zygote_tango service: our own way, after a warning and the owner's yes.
  . "$MODPATH/own.sh"
  tb32_own_install
fi
# Files stay under bin/: post-fs-data copies them to a tmpfs and overlays them itself.
touch "$MODPATH/skip_mount"
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/bin/tb32_launcher" 0 0 0755
[ -f "$TB32_RC" ] || set_perm "$MODPATH/bin/tb32_slot" 0 0 0755
if [ -d /data/adb/modules/tango32 ] && [ ! -e /data/adb/modules/tango32/disable ]; then
  ui_print "! tango32 is on: Throwback32 stays idle until tango32 is turned off"
fi
if [ "$TB32_TOOL" != ksu ]; then
  ui_print "! $TB32_TOOL_NAME support is beta: the module is tested on KernelSU only so far"
fi
if [ "$TB32_TOOL" = magisk ]; then
  # Magisk's own Zygisk sets ro.dalvik.vm.native.bridge to libzygisk.so, which may take the bridge slot that
  # Throwback32's second zygote needs. Whether it does is not settled yet, so this only warns.
  if magisk --sqlite "SELECT value FROM settings WHERE key='zygisk'" 2> /dev/null | grep -q '^value=1'; then
    ui_print "! Magisk's built-in Zygisk is on and may block 32-bit apps: use NeoZygisk instead, or turn Zygisk off"
  fi
fi
ui_print "- Throwback32 spike installed; reboot to start"

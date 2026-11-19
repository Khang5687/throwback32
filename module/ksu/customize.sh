# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Install-time gates. Sourced by the KernelSU installer after the files are in $MODPATH.
[ "$ARCH" = arm64 ] || abort "! Needs an arm64 device (ARCH=$ARCH)"
[ "$KSU" = true ] || abort "! Spike build: KernelSU only"
[ -f /system_ext/etc/init/init.otranslator.zygote.rc ] || abort "! No OnePlus zygote_tango service on this build"
# Files stay under bin/: post-fs-data copies them to a tmpfs and overlays them itself.
touch "$MODPATH/skip_mount"
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/bin/tb32_launcher" 0 0 0755
if [ -d /data/adb/modules/tango32 ] && [ ! -e /data/adb/modules/tango32/disable ]; then
  ui_print "! tango32 is on: Throwback32 stays idle until tango32 is turned off"
fi
ui_print "- Throwback32 spike installed; reboot to start"

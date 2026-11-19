# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: install the module zip (over an older one), turn Throwback32 on and tango32 off.
# Usage: su -c 'sh install.sh <zip on the phone>'   (then reboot)
[ -f "$1" ] || { echo "usage: install.sh <zip>"; exit 2; }
[ -d /data/adb/modules/tango32 ] && touch /data/adb/modules/tango32/disable
/data/adb/ksu/bin/ksud module install "$1"
echo "install exit $?"
rm -f /data/adb/modules/throwback32/disable /data/adb/modules_update/throwback32/disable
ls /data/adb/modules_update/throwback32 /data/adb/modules/throwback32 2>&1 | tr '\n' ' '; echo

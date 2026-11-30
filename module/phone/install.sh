# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: install the module zip (over an older one), turn Throwback32 on and tango32 off.
# Works with KernelSU, Magisk and APatch. Usage: su -c 'sh install.sh <zip on the phone>'   (then reboot)
# The root tool is found from its files; TB32_ROOT_TOOL=ksu|magisk|apatch overrides it, for a phone that
# still has files of an older tool: su -c 'TB32_ROOT_TOOL=magisk sh install.sh <zip>'
[ -f "$1" ] || { echo "usage: install.sh <zip>"; exit 2; }
tool=$TB32_ROOT_TOOL
if [ -z "$tool" ]; then
  if [ -e /data/adb/apd ]; then tool=apatch
  elif [ -e /data/adb/ksu/bin/ksud ] || [ -e /data/adb/ksud ]; then tool=ksu
  elif [ -e /data/adb/magisk/magisk ] || command -v magisk > /dev/null 2>&1; then tool=magisk
  fi
fi
case "$tool" in ksu | magisk | apatch) ;; *) echo "no KernelSU, Magisk or APatch found"; exit 1 ;; esac
[ -d /data/adb/modules/tango32 ] && touch /data/adb/modules/tango32/disable
case "$tool" in
  ksu)
    ksud=/data/adb/ksu/bin/ksud
    [ -e "$ksud" ] || ksud=/data/adb/ksud
    "$ksud" module install "$1" ;;
  magisk) magisk --install-module "$1" ;;
  apatch) /data/adb/apd module install "$1" ;;
esac
echo "install exit $?"
rm -f /data/adb/modules/throwback32/disable /data/adb/modules_update/throwback32/disable
ls /data/adb/modules_update/throwback32 /data/adb/modules/throwback32 2>&1 | tr '\n' ' '; echo

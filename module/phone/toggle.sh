# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: turn Throwback32 on or off for the next boot, the same as its switch in the KernelSU,
# Magisk or APatch manager. Usage: su -c 'sh toggle.sh on|off'   (then reboot)
# "on" needs tango32 off: both use the same OnePlus service; post-fs-data does nothing while tango32 is on.
# The root tool is found from its files; TB32_ROOT_TOOL=ksu|magisk|apatch overrides it (see install.sh).
tool=$TB32_ROOT_TOOL
if [ -z "$tool" ]; then
  if [ -e /data/adb/apd ]; then tool=apatch
  elif [ -e /data/adb/ksu/bin/ksud ] || [ -e /data/adb/ksud ]; then tool=ksu
  elif [ -e /data/adb/magisk/magisk ] || command -v magisk > /dev/null 2>&1; then tool=magisk
  fi
fi
case "$1" in
  on)
    # Without OnePlus' service (ksu/own.sh): the marks of a bad boot or trial. The pass goes with them: trial first.
    if [ -f /data/adb/modules/throwback32/own_slot ] && [ -e /data/adb/modules/throwback32/disable ]; then
      (cd /data/adb/throwback32 && rm -f slot_ok && sync && rm -f live_pending live_short trial_pending boot_pending fail_count)
    fi
    if [ -d /data/adb/modules/tango32 ] && [ ! -e /data/adb/modules/tango32/disable ]; then
      echo "tango32 is on: turn it off first (ksud module disable tango32)"
      exit 1
    fi
    case "$tool" in
      ksu) ksud module enable throwback32 ;;
      apatch) /data/adb/apd module enable throwback32 ;;
      # Magisk has no command for it: the manager's switch only adds or removes this file.
      magisk) rm -f /data/adb/modules/throwback32/disable ;;
      *) echo "no KernelSU, Magisk or APatch found"; exit 1 ;;
    esac ;;
  off)
    case "$tool" in
      ksu) ksud module disable throwback32 ;;
      apatch) /data/adb/apd module disable throwback32 ;;
      magisk) touch /data/adb/modules/throwback32/disable ;;
      *) echo "no KernelSU, Magisk or APatch found"; exit 1 ;;
    esac ;;
  *) echo "usage: toggle.sh on|off"; exit 2 ;;
esac
echo "toggle $1 exit $?"
for m in throwback32 tango32; do
  [ -d /data/adb/modules/$m ] || continue
  if [ -e /data/adb/modules/$m/disable ]; then echo "$m: off next boot"; else echo "$m: on next boot"; fi
done

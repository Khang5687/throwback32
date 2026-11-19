# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: turn Throwback32 on or off for the next boot, the same as its switch in the KernelSU
# manager. Usage: su -c 'sh toggle.sh on|off'   (then reboot)
# "on" needs tango32 off: both use the same OnePlus service; post-fs-data does nothing while tango32 is on.
case "$1" in
  on)
    if [ -d /data/adb/modules/tango32 ] && [ ! -e /data/adb/modules/tango32/disable ]; then
      echo "tango32 is on: turn it off first (ksud module disable tango32)"
      exit 1
    fi
    ksud module enable throwback32 ;;
  off) ksud module disable throwback32 ;;
  *) echo "usage: toggle.sh on|off"; exit 2 ;;
esac
echo "toggle $1 exit $?"
for m in throwback32 tango32; do
  [ -d /data/adb/modules/$m ] || continue
  if [ -e /data/adb/modules/$m/disable ]; then echo "$m: off next boot"; else echo "$m: on next boot"; fi
done

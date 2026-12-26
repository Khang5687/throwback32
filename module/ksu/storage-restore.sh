#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# The Throwback32 module (storage.sh) copies this to /data/adb/service.d/tb32-storage.sh when it first gives a game
# old-style storage. It runs at every boot; once the module is turned off or removed it puts the games' storage
# modes back and deletes itself. So it uses nothing of the module.
MODULE=/data/adb/modules/throwback32
LIST=/data/adb/tb32-storage
[ -d "$MODULE" ] && [ ! -e "$MODULE/disable" ] && [ ! -e "$MODULE/remove" ] && exit 0
(
  while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 5; done
  while read -r user pkg was; do
    cmd appops set --user "$user" --uid "$pkg" LEGACY_STORAGE "$was" < /dev/null
  done < "$LIST"
  rm -f "$LIST" "$0"
) > /dev/null 2>&1 &

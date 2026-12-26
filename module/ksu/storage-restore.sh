#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# The Throwback32 module (storage.sh) copies this to /data/adb/service.d/tb32-storage.sh when it first gives a game
# old-style storage. It runs at every boot; once the module is turned off or removed it puts the games' storage
# modes back and deletes itself. So it uses nothing of the module. A mode that Android does not keep stays on the list
# for the next boot.
MODULE=/data/adb/modules/throwback32
LIST=/data/adb/tb32-storage
[ -d "$MODULE" ] && [ ! -e "$MODULE/disable" ] && [ ! -e "$MODULE/remove" ] && exit 0

# back <user> <package> <mode>. Android's own sync may write over the first set, so look a second later.
back() {
  for try in 1 2 3; do
    cmd appops set --user "$1" --uid "$2" LEGACY_STORAGE "$3" < /dev/null
    sleep 1
    cmd appops get --user "$1" "$2" LEGACY_STORAGE < /dev/null | grep -q '^Uid mode: LEGACY_STORAGE: allow' || return 0
  done
  return 1
}
(
  while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 5; done
  rm -f "$LIST.new"
  while read -r user pkg was; do
    back "$user" "$pkg" "$was" || echo "$user $pkg $was" >> "$LIST.new"
  done < "$LIST"
  if [ -e "$LIST.new" ]; then mv -f "$LIST.new" "$LIST"; else rm -f "$LIST" "$0"; fi
) > /dev/null 2>&1 &

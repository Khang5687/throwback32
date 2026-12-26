#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Mounts and props end with the boot; only the state folder is left to remove. Games' storage modes are put back by
# /data/adb/service.d/tb32-storage.sh (storage.sh), which then deletes itself and its list.
rm -rf /data/adb/throwback32

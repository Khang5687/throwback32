# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone, module off: the trial of our own second zygote (ksu/own.sh), by hand and on any phone, a
# OnePlus too. Stages the files, starts the zygote once, asks it, stops it and takes the files away again. No
# prop is set, nothing is written to the module or its state folder.
# Usage: su -c 'sh own-trial.sh <folder with tb32_slot and libtb32nb.so>'
# Exit: tb32_slot's (0 = the second zygote runs on this phone), or 2 when it did not get that far.
here=${1:?folder with tb32_slot and libtb32nb.so}
for f in tb32_slot libtb32nb.so; do
  [ -f "$here/$f" ] || { echo "no $here/$f"; exit 2; }
done
# The mounts have to be where zygote64 lives.
if [ "$(readlink /proc/self/ns/mnt)" != "$(readlink /proc/1/ns/mnt)" ]; then
  exec nsenter -t 1 -m sh "$0" "$@"
fi
S=/mnt/tb32
if grep -q " $S " /proc/mounts || [ -e /dev/socket/zygote_secondary ]; then
  echo "a second zygote's files or socket are there: turn the module (and tango32) off and reboot first"
  exit 2
fi
undo() {
  umount -l /system/lib64 2> /dev/null
  umount -l /system/bin 2> /dev/null
  umount -l $S 2> /dev/null
  rmdir $S 2> /dev/null
}
mkdir -p $S && mount -t tmpfs -o mode=0755,nosuid,nodev tb32trial $S || { echo "tmpfs: mount failed"; exit 2; }
mkdir $S/bin $S/lib64 &&
  cp /system/bin/app_process64 $S/bin/tb32_app_process64 &&
  cp "$here/tb32_slot" $S/bin/ &&
  cp "$here/libtb32nb.so" $S/lib64/ &&
  chmod 0755 $S/bin/* && chmod 0644 $S/lib64/* &&
  chcon u:object_r:system_file:s0 $S/bin &&
  chcon u:object_r:zygote_exec:s0 $S/bin/* &&
  chcon u:object_r:system_lib_file:s0 $S/lib64 $S/lib64/* || { echo "staging failed"; umount -l $S; exit 2; }
# undo unmounts whatever is on top, so only what was mounted here.
if ! mount -t overlay tb32trial -o "lowerdir=/system/bin:$S/bin" /system/bin; then
  echo "overlay: mount failed"
  umount -l $S
  exit 2
fi
if ! mount -t overlay tb32trial -o "lowerdir=/system/lib64:$S/lib64" /system/lib64; then
  echo "overlay: mount failed"
  umount -l /system/bin
  umount -l $S
  exit 2
fi
/system/bin/tb32_slot check
echo "check: exit $?"
/system/bin/tb32_slot trial
rc=$?
undo
grep -E "tb32trial" /proc/mounts && echo "mounts left: reboot to clear them"
echo "trial: exit $rc"
exit $rc

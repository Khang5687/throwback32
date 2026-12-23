#!/busybox ash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# The fake phone's disk: what a power loss leaves of /data/adb. inner.sh copies this under the name of each command:
#   fakesync            sync: all of /data/adb is saved
#   fakefsync <path>... fsync: a file's content is saved, or a folder's list of names; no more than that. A saved
#                       name whose file never was reads as an empty file.
#   fakeloss            the power went: /data/adb is what was saved
#   fsync               as fakefsync, and does nothing while the phone has no such disk
# /data/disk/adb is the saved tree. /data/disk/held has the same paths, as hard links to the live files: a file is
# its inode, so its saved content follows it to a new name. /data/disk/unnamed: files saved before their folder was,
# by inode number: link <n>, content <n>.saved.
name=${0##*/}
T=/data/disk.new
[ $name = fakesync ] || [ -d /data/disk ] || [ -d /data/disk.old ] || exit 0
# One at a time. The lock names its process; one that was killed holds it no more.
until ln -s $$ /data/disk.lock 2> /dev/null; do
  owner=$(readlink /data/disk.lock) && [ ! -d "/proc/$owner" ] && rm -f /data/disk.lock
  sleep 0.01
done
[ -d /data/disk ] || [ ! -d /data/disk.old ] || mv /data/disk.old /data/disk
rm -rf $T /data/disk.old

whole() {
  mkdir -p $T/unnamed
  cp -a /data/adb $T/adb
  cp -al /data/adb $T/held
}
# content_of <live file>: where its saved content is; nothing when it never was saved.
content_of() {
  i=$(stat -c %i "$1")
  p=$(cd $T/held && find . -inum "$i" | head -n 1)
  if [ -n "$p" ]; then echo "$T/adb/$p"; elif [ -f "$T/unnamed/$i.saved" ]; then echo "$T/unnamed/$i.saved"; fi
}
save_file() {
  to=$(content_of "$1")
  if [ -z "$to" ]; then
    to=$T/unnamed/$(stat -c %i "$1")
    ln "$1" "$to"
    to=$to.saved
  fi
  rm -f "$to" # a hard link into the disk before this one
  cp -a "$1" "$to"
}
# names <folder>: a line for each entry, "<inode> <name>"; only "d <name>" for a folder. And one line that is always
# there: BusyBox grep -f takes an empty list for one that matches everything.
names() {
  echo -
  (cd "$1" && ls -A | xargs -r stat -c '%F %i %n' | sed 's/^directory [0-9]*/d/; s/^regular.* file //')
}
# The folder itself is saved with it: so f2fs and ext4 do, whose checkpoint or commit takes every folder.
save_folder() {
  d=${1#/data/adb}
  mkdir -p "$T/adb$d" "$T/held$d"
  names "$1" > $T/live
  names "$T/held$d" > $T/old
  # New names first, while the old ones still lead to the content of a renamed file.
  grep -vxFf $T/old $T/live | while read -r i e; do
    if [ "$i" = d ]; then mkdir "$T/adb$d/$e.saving" "$T/held$d/$e.saving"; continue; fi
    from=$(content_of "$1/$e")
    if [ -n "$from" ]; then ln "$from" "$T/adb$d/$e.saving"; else : > "$T/adb$d/$e.saving"; fi
    ln "$1/$e" "$T/held$d/$e.saving"
  done
  grep -vxFf $T/live $T/old | while read -r i e; do rm -r "$T/adb$d/$e" "$T/held$d/$e"; done
  grep -vxFf $T/old $T/live | while read -r i e; do
    for t in adb held; do mv "$T/$t$d/$e.saving" "$T/$t$d/$e"; done
  done
}

rc=0
case $name in
  fakesync) whole ;;
  fakeloss)
    rm -rf /data/adb
    cp -a /data/disk/adb /data/adb
    whole ;;
  *)
    cp -al /data/disk $T
    for path in "$@"; do
      if [ -d "$path" ]; then save_folder "$path"; elif [ -e "$path" ]; then save_file "$path"; else rc=1; fi
    done ;;
esac
[ ! -d /data/disk ] || mv /data/disk /data/disk.old
mv $T /data/disk
rm -rf /data/disk.old
rm -f /data/disk.lock
# A test's own step after each save (fakeenv-property.sh).
[ $name = fakeloss ] || [ ! -e /data/after_save ] || . /data/after_save
exit $rc

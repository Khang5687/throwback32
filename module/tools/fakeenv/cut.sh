#!/busybox ash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# The power goes: inner.sh (cut_run) has this called before every command of a script, with the script's pid. Kills
# the script's whole process group at the command whose number is in /data/cut.
# One at a time: the parts of a pipe ask together.
while ! mkdir /data/cut.lock 2> /dev/null; do :; done
n=$(($(cat /data/cut) - 1))
echo $n > /data/cut
rmdir /data/cut.lock
[ $n = 0 ] || exit
: > /data/was_cut
kill -9 -"$1"

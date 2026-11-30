#!/busybox ash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# One stub for every phone-only command the module scripts call (chcon, resetprop, getprop, magiskpolicy,
# ksud, magisk, apd, reboot). inner.sh copies it under each command's name. It logs "name args" to
# /data/trace.log and fakes the few answers the scripts read.
n=${0##*/}
mkdir -p /data/props
echo "$n $*" >> /data/trace.log
case "$n" in
  getprop) cat "/data/props/$1" 2> /dev/null ;;
  resetprop)
    [ "$1" = -n ] && shift
    echo "$2" > "/data/props/$1" ;;
  magiskpolicy) [ -e /data/magiskpolicy_fails ] && exit 1 ;;
  magisk)
    # magisk --sqlite "SELECT value FROM settings WHERE key='zygisk'"
    [ "$1" = --sqlite ] && echo "value=$(cat /data/zygisk 2> /dev/null || echo 0)" ;;
esac
exit 0

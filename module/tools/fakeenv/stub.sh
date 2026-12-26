#!/busybox ash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# One stub for every phone-only command the module scripts call (chcon, resetprop, getprop, magiskpolicy,
# ksud, magisk, apd, reboot, setprop, getevent, cmd, dumpsys). inner.sh copies it under each command's name. It logs
# "name args" to /data/trace.log and fakes the few answers the scripts read.
n=${0##*/}
mkdir -p /data/props
echo "$n $*" >> /data/trace.log
case "$n" in
  getprop) cat "/data/props/$1" 2> /dev/null ;;
  resetprop)
    if [ "$1" = --delete ]; then rm -f "/data/props/$2"; exit 0; fi
    [ "$1" = -n ] && shift
    echo "$2" > "/data/props/$1" ;;
  setprop) case "$1" in ctl.*) ;; *) echo "$2" > "/data/props/$1" ;; esac ;;
  getevent)
    # One event per call, from the lines of /data/keys; none left: no key is pressed.
    head -n 1 /data/keys 2> /dev/null | grep . || { sleep 0.2; exit 1; }
    sed -i 1d /data/keys ;;
  dumpsys)
    # dumpsys package <name>: /data/pm/dumpsys-<name>. dumpsys package check-permission <permission> <name> <user>:
    # 0 or -1, from /data/pm/permission-<user>-<name>.
    if [ "$2" = check-permission ]; then cat "/data/pm/permission-$5-$4" 2> /dev/null || echo -1
    elif [ "$1" = package ]; then cat "/data/pm/dumpsys-$2" 2> /dev/null; fi ;;
  cmd)
    # cmd package list packages --uid <uid> --user <user>: /data/pm/uid-<uid>.
    [ "$1" = package ] && { cat "/data/pm/uid-$5" 2> /dev/null; exit 0; }
    # cmd appops get|set --user <user> [--uid] <package> LEGACY_STORAGE [mode]: /data/appops/<user>-<package>.
    # While /data/appops/resync has lines, each set ends as allow and takes one: Android's own sync.
    if [ "$1" = appops ]; then
      mkdir -p /data/appops
      if [ "$2" = set ] && [ -s /data/appops/resync ]; then
        sed -i 1d /data/appops/resync
        echo allow > "/data/appops/$4-$6"
      elif [ "$2" = set ]; then echo "$8" > "/data/appops/$4-$6"
      elif [ -f "/data/appops/$4-$5" ]; then echo "Uid mode: LEGACY_STORAGE: $(cat "/data/appops/$4-$5")"
      else echo "No operations."; fi
      exit 0
    fi
    # cmd connectivity: the per-app firewall. /data/net/<package> is one app's rule, /data/net/chain the chain;
    # without /data/net this Android has no such command.
    [ -d /data/net ] || { echo "Unknown command: $2"; exit 255; }
    case "$2" in
      set-chain3-enabled) [ "$3" = true ] && : > /data/net/chain || rm -f /data/net/chain ;;
      get-chain3-enabled) [ -e /data/net/chain ] && echo chain:enabled || echo chain:disabled ;;
      set-package-networking-enabled) [ "$3" = false ] && : > "/data/net/$4" || rm -f "/data/net/$4" ;;
      get-package-networking-enabled) [ -e "/data/net/$3" ] && echo "$3:deny" || echo "$3:allow" ;;
    esac ;;
  magiskpolicy) [ -e /data/magiskpolicy_fails ] && exit 1 ;;
  ksud)
    # An older KernelSU: its ksud has no "kernel" commands.
    [ "$1" = kernel ] && [ -e /data/ksud_old ] && exit 2 ;;
  magisk)
    # magisk --sqlite "SELECT value FROM settings WHERE key='zygisk'"
    [ "$1" = --sqlite ] && echo "value=$(cat /data/zygisk 2> /dev/null || echo 0)" ;;
esac
exit 0

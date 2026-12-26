#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Late start, non-blocking: clear the bootloop guard once the boot completed, write a status report, then
# start the crash watcher (crashwatch.sh) when our zygote runs with the bridge.
MODDIR=${0%/*}
. "$MODDIR/common.sh"
# Guard test (post-fs-data.sh): end this boot before it completes.
if [ -f "$TB32_STATE/test_reboot" ]; then
  rm -f "$TB32_STATE/test_reboot"
  if [ "$(getprop sys.boot_completed)" != 1 ]; then
    tb32_log "guard test: rebooting before sys.boot_completed"
    reboot
    exit 0
  fi
  tb32_log "guard test: boot already completed, no cut"
fi
# The user's choices for single games, before a game can start.
sh "$MODDIR/choice.sh" apply
# Without OnePlus' service we start the second zygote ourselves (own.sh). Once post-fs-data has set the props it
# has to run or the props have to go, whatever became of the files; else only when they are there.
own=
if [ ! -f "$TB32_RC" ] && [ -f "$MODDIR/own_slot" ]; then
  . "$MODDIR/own.sh"
  if [ -f "$TB32_OWN_SAVED" ]; then
    own=live
    tb32_own_run < /dev/null > /dev/null 2>&1 &
  elif [ -x /system/bin/tb32_slot ]; then
    own=trial
    tb32_own_trial < /dev/null > /dev/null 2>&1 &
  fi
fi
(
  while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 3; done
  rm -f "$TB32_STATE/boot_pending"
  tb32_put "$TB32_STATE/fail_count" 0
  if [ "$own" = live ]; then
    tb32_own_completed
    # tb32_slot notes the pid once the zygote answers, about when the boot completes.
    n=0
    while [ ! -s "$TB32_OWN_PID" ] && [ $n -lt 30 ]; do sleep 1; n=$((n + 1)); done
  fi
  z64=$(pidof zygote64)
  ztango=$(tb32_zygote_pid)
  {
    echo "boot: $(date '+%F %T')"
    [ -n "$own" ] && echo "own second zygote ($own boot) on $(cat "$MODDIR/own_slot"); below, zygote_tango is ours"
    echo "zygote_tango: $(getprop init.svc.zygote_tango) pid=$ztango"
    [ -n "$ztango" ] && echo "zygote_tango cmdline: $(tr '\0' ' ' < /proc/$ztango/cmdline)"
    [ -n "$ztango" ] && echo "zygote_tango exe: $(readlink /proc/$ztango/exe)"
    [ -n "$ztango" ] && echo "zygote_tango tb32 maps: $(grep -c tb32 /proc/$ztango/maps)"
    echo "zygote64 pid=$z64 tb32 maps: $(grep -c tb32 /proc/$z64/maps)"
    echo "props: abilist32=$(getprop ro.product.cpu.abilist32) isa.arm=$(getprop ro.dalvik.vm.isa.arm) native.bridge=$(getprop ro.dalvik.vm.native.bridge)"
    tb32_root_tool
    echo "root tool: ${TB32_TOOL:-none} (mount source ${TB32_SRC:-none})"
  } > "$TB32_STATE/status.txt" 2>&1
  tb32_log "service: boot completed, guard cleared"
  sh "$MODDIR/offline.sh" apply
  [ "$own" = trial ] && exit 0
  # Only our zygote: with tango32 on (gate in post-fs-data) the same service runs tango32's files.
  if [ -n "$ztango" ] && grep -q libtb32nb.so "/proc/$ztango/maps"; then
    sh "$MODDIR/crashwatch.sh" </dev/null >/dev/null 2>&1 &
  else
    tb32_log "service: zygote_tango does not run our bridge; no crash watcher"
  fi
) &
exit 0

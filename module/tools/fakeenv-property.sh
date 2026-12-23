#!/busybox ash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# One phone's life on the fake phone of fakeenv-test.sh: tests/property/module_boots.py makes up the events, starts
# this inside the same sandbox, and judges the line printed for each event.
# Usage (in the sandbox): fakeenv-property.sh <oneplus|other> <event>...
#   good             a boot that completes and stays up
#   short            one that completes and goes down right after
#   hang             one that never completes
#   trial            the phone goes down while the second zygote is on trial (a live boot: as short)
#   sync:N           the power goes right after the N-th sync or fsync of post-fs-data.sh; what came later is lost
#   passed           the phone goes down the moment the trial's pass is on the disk (a live boot: as short)
#   panic            the same, and what was not synced is not on the disk
#   cut:N:kept|lost  the power goes before the N-th command of post-fs-data.sh; writes not synced are kept or lost
#   late:N:kept|lost the boot completes, the power goes before the N-th command of service.sh
#   off, on, toggle  the owner's switch: the manager's, or phone/toggle.sh on
#   sysup, modup     an update of the system, of the module
# Prints "<event> live=0|1 stock=0|1 off=0|1 pass=0|1 tried=0|1 whole=0|1" as the boot was when it ended;
# tried: the power went during a trial.
kind=$1
shift
events=$*
# inner.sh without its last lines, which run a scenario.
sed '/^"scn_/,$d' /stubs/inner.sh > /tmp/phone.sh
set -- property
. /tmp/phone.sh

is() { if "$@"; then echo 1; else echo 0; fi; }
say_state() {
  echo "$1 live=$live stock=$stock off=$(is is_off) pass=$(is [ -f $ST/slot_ok ]) tried=$tried whole=$(is has "$M/module.prop" '^id=throwback32$')"
}
look() { live=$(is announced) stock=$(is stock_props); }
# No 3 s waits: the boot's end is told by a prop, and nothing else happens meanwhile here.
quick() { sed -i 's/sleep 3;/sleep 0.05;/' "$M"/*.sh; own_disk_names; }
# What the root tool does with an install at the next boot.
take_update() {
  [ -d /data/adb/modules_update/throwback32 ] || return 0
  rm -rf "$M"
  mv /data/adb/modules_update/throwback32 "$M"
  quick
}
# The parts of a boot. On OnePlus init starts the zygotes, and none is needed for the guard.
early() {
  take_update
  rm -f /data/was_cut
  is_on=
  [ -e "$M/disable" ] || is_on=1
}
zygotes() { [ $kind = oneplus ] || start_zygote64; }
# With /data/stop_at_pass the script that saves a pass gets no further; /data/stop_sync is N of sync:N.
sync_stops() {
  cat > /data/after_save << EOF
if [ -e /data/stop_sync ]; then
  n=\$((\$(cat /data/stop_sync) - 1))
  echo \$n > /data/stop_sync
  [ \$n = 0 ] && kill -9 0
fi
if [ -e /data/stop_at_pass ] && [ -s /data/disk/adb/throwback32/slot_ok ]; then
  rm /data/stop_at_pass
  sleep 60
fi
EOF
}
install() {
  own_install scripted
  [ "$(cat /data/cust.rc)" = 0 ] || { cat /data/cust.out >&2; exit 1; }
}
completed() { (echo 1 > /data/props/sys.boot_completed); }

if [ $kind = oneplus ]; then
  fake_phone
  mkdir -p $STOCK
  echo arm64-v8a > $STOCK/ro.product.cpu.abilist
  tool_env ksu
  power_off
else
  own_phone pixel ksu
  install
  take_update
fi
tool_files ksu
own_disk || exit
sync_stops
quick
fakesync
version=0
for event in $events; do
  live=0 stock=1 tried=0
  n=${event#*:}
  writes=${n#*:}
  n=${n%%:*}
  case $event in
    off) : > "$M/disable" ;;
    on) rm -f "$M/disable" ;;
    toggle) ash "$MODSRC/phone/toggle.sh" on > /dev/null 2>&1; rm -f "$M/disable" ;; # the rm is ksud's part
    sysup) version=$((version + 1)); echo "google/shiba/shiba:16.$version" > $STOCK/ro.build.fingerprint ;;
    modup) if [ $kind = oneplus ]; then rm -f "$M/disable"; else zygotes; completed; install; fi ;;
    good | short | trial | passed)
      early
      export TB32_SETTLED_S=0
      [ $event = good ] || export TB32_SETTLED_S=600
      [ -z "$is_on" ] || run_boot
      zygotes
      look
      rm -f /data/zygote.starts
      [ $event = trial ] && [ $live = 0 ] && break_zygote hang
      [ $event = passed ] && [ $live = 0 ] && ! is_off && [ -n "$is_on" ] && : > /data/stop_at_pass
      [ -z "$is_on" ] || ash "$M/service.sh" > /data/svc.out 2>&1
      completed
      if [ -z "$is_on" ]; then :
      elif [ $live = 1 ] || [ $kind = oneplus ]; then
        # The guard's marks go once the boot completed.
        if [ $event = good ]; then settled; else within 30 no_guard; fi
      elif [ $event = trial ]; then
        ! is_off && within 30 [ -s /data/zygote.starts ] && tried=1
      elif [ $event = passed ]; then
        is_off || within 30 [ ! -e /data/stop_at_pass ]
      elif ! is_off; then
        # An update's trial takes the pass of the system before it away only when it starts.
        trial_done() { is_off || { cmp -s $ST/slot_ok /mnt/tb32/key && no_guard; }; }
        within 30 trial_done
      fi ;;
    hang | panic)
      early
      [ -z "$is_on" ] || run_boot
      zygotes
      [ -z "$is_on" ] || ash "$M/service.sh" > /data/svc.out 2>&1
      look ;;
    cut:*)
      early
      [ -z "$is_on" ] || cut_run "$n" "$M/post-fs-data.sh" kept
      look ;;
    sync:*)
      early
      echo "$n" > /data/stop_sync
      [ -z "$is_on" ] || setsid ash "$M/post-fs-data.sh" > /data/boot.out 2>&1
      look ;;
    late:*)
      early
      [ -z "$is_on" ] || run_boot
      zygotes
      completed
      look
      if [ -n "$is_on" ] && ! is_off && ! cut_run "$n" "$M/service.sh" kept; then
        # service.sh has ended, its background work goes on until the power goes.
        was_cut() { [ -e /data/was_cut ]; }
        within 3 was_cut
      fi ;;
  esac
  power_off
  rm -f /data/zygote_mode /data/stop_at_pass /data/stop_sync
  case $event in panic | *:lost | sync:*) fakeloss || exit ;; *) fakesync ;; esac
  say_state "$event"
done

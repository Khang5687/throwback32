# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Phones without OnePlus' zygote_tango service: our own second zygote, started by tb32_slot from service.sh
# (design.md, "Other phones"). Sourced after common.sh, and only when $TB32_RC is missing. POSIX sh.
#
# A phone that announces 32-bit support while no second zygote answers cannot finish booting
# (ActivityManagerService.finishBooting throws before sys.boot_completed), so nothing is announced before this
# very system version has shown that the zygote runs:
#   trial boot   files staged, no props; after the boot completed the zygote is started once, asked, stopped.
#                It works: slot_ok gets the key of this system and module version. It does not: module off.
#   live boot    slot_ok fits: props set before zygote64 starts, zygote kept running by tb32_slot. When it gives
#                up, the props go back; before the boot completed zygote64 is restarted too, so this boot still
#                ends, as a stock one.
# A trial says nothing about a boot with the props set, so it never excuses one: a single live boot that did not
# complete turns the module off, and only the owner turns it on again (then with a new trial).
#
# The marks. Each is on the disk (tb32_sync) before the thing it guards is done, and goes only after what replaces it
# is on the disk too, so a power loss at any point leaves the careful answer.
# slot_ok: the key that passed its trial.
TB32_OWN_OK=$TB32_STATE/slot_ok
# A trial runs. Found by the next boot: the phone went down with it.
TB32_OWN_TRIAL=$TB32_STATE/trial_pending
# The props are set and the boot has not completed. Found by the next boot: it hung.
TB32_OWN_LIVE=$TB32_STATE/live_pending
# How many live boots in a row ended soon after they completed.
TB32_OWN_SHORT=$TB32_STATE/live_short
TB32_OWN_PID=$TB32_STATE/slot.pid
# On our tmpfs, gone with the boot like the props themselves.
TB32_OWN_SAVED=$TB32_STAGE/props.saved
# The key as post-fs-data read it: other modules may change the fingerprint later in the boot.
TB32_OWN_KEYFILE=$TB32_STAGE/key

# What a passed trial is good for: an update of the system or of the module needs a new one. The incremental
# version is in it because some builds keep the fingerprint of the one before.
tb32_own_key() {
  echo "$(getprop ro.build.fingerprint)|$(getprop ro.build.version.incremental)|$(sed -n 's/^versionCode=//p' "$1/module.prop")"
}

# The line the module manager shows. $1 = module folder, $2 = text (no "|" or "&").
tb32_own_say() {
  grep -qxF "description=$2" "$1/module.prop" && return
  # On the disk before it takes the old one's place: without its module.prop the module is lost.
  sed "s|^description=.*|description=$2|" "$1/module.prop" > "$1/module.prop.new" || return
  tb32_sync "$1/module.prop.new"
  mv "$1/module.prop.new" "$1/module.prop"
}

# Turns the module off until the owner turns it on, with a clean slate for that day. $1 = why, for the manager.
# The marks go last, and stay when the switch could not be set: then every boot ends here again.
tb32_own_off() {
  rm -f "$TB32_OWN_OK"
  touch "$MODDIR/disable"
  tb32_own_say "$MODDIR" "OFF: $1 Turn it on again for a new try. Log: $TB32_LOG"
  tb32_sync "$MODDIR/disable" "$MODDIR/module.prop" "$TB32_OWN_OK"
  if [ ! -e "$MODDIR/disable" ]; then
    tb32_log "own: cannot turn the module off; it does nothing until that works"
    return
  fi
  rm -f "$TB32_OWN_LIVE" "$TB32_OWN_TRIAL" "$TB32_OWN_SHORT" "$TB32_STATE/boot_pending" \
    "$TB32_STATE/test_fail_boots" "$TB32_STATE/test_reboot"
  tb32_put "$TB32_STATE/fail_count" 0
  tb32_sync "$TB32_STATE/fail_count"
}

# --- installer ($MODPATH, ui_print and abort come from the root tool)

# Prints the first thing this phone lacks; nothing when all is there.
tb32_own_missing() {
  old=/data/adb/modules/throwback32
  ours=
  [ -f "$old/own_slot" ] && [ -n "$(getprop ro.throwback32.module)" ] && ours=1
  sdk=$(getprop ro.build.version.sdk)
  case "$sdk" in '' | *[!0-9]*) sdk=0 ;; esac
  if [ "$sdk" -lt 34 ]; then echo "Needs Android 14 or later (SDK $sdk)"; return; fi
  if [ -z "$ours" ] && [ -n "$(getprop ro.product.cpu.abilist32)" ]; then
    echo "This phone already runs 32-bit apps ($(getprop ro.product.cpu.abilist32)): the module would only get in the way"
    return
  fi
  case ",$(getprop ro.product.cpu.abilist64)," in
    *,arm64-v8a,*) ;;
    *) echo "No arm64-v8a in ro.product.cpu.abilist64"; return ;;
  esac
  if [ "$(getprop ro.zygote)" != zygote64 ]; then echo "ro.zygote is '$(getprop ro.zygote)', not zygote64"; return; fi
  if [ -z "$ours" ] && [ -e /dev/socket/zygote_secondary ]; then
    echo "Something else already provides a second zygote (/dev/socket/zygote_secondary)"
    return
  fi
  for f in /system/bin/app_process64 /system/lib64; do
    if [ ! -e "$f" ]; then echo "$f is missing"; return; fi
  done
  for f in overlay tmpfs; do
    if ! grep -q "[[:space:]]$f\$" /proc/filesystems; then echo "The kernel has no $f file system"; return; fi
  done
  if ! command -v resetprop > /dev/null 2>&1; then echo "The root tool has no resetprop"; return; fi
  for f in tb32_slot libtb32nb.so libtb32_runtime.so; do
    if [ ! -f "$MODPATH/bin/$f" ]; then echo "bin/$f is missing in this zip"; return; fi
  done
  chmod 0755 "$MODPATH/bin/tb32_slot"
  if ! why=$("$MODPATH/bin/tb32_slot" check 2>&1); then
    echo "tb32_slot check: ${why:-does not start}"
    return
  fi
  [ -n "$why" ] && echo "$why" | sed 's/^/- /' >&2
}

# 0 when the volume-up key is pressed; 1 on volume down or after 30 s (TB32_AGREE_S for the tests).
# TB32_UNTESTED_OK=1 answers yes for an install by script.
tb32_own_agree() {
  [ "$TB32_UNTESTED_OK" = 1 ] && return 0
  t=$(($(tb32_uptime_cs) + ${TB32_AGREE_S:-30} * 100))
  while [ "$(tb32_uptime_cs)" -lt "$t" ]; do
    case "$(timeout 5 getevent -lqc 1 2> /dev/null)" in
      *KEY_VOLUMEUP*DOWN*) return 0 ;;
      *KEY_VOLUMEDOWN*DOWN*) return 1 ;;
    esac
  done
  return 1
}

# Everything before the files get their modes: refuse, warn, ask. Leaves $MODPATH/own_slot, the installer's
# word to the boot scripts that the owner of this phone agreed.
tb32_own_install() {
  why=$(tb32_own_missing 2> "$MODPATH/check.txt")
  while read -r line; do ui_print "$line"; done < "$MODPATH/check.txt"
  rm -f "$MODPATH/check.txt"
  [ -z "$why" ] || abort "! $why"
  phone="$(getprop ro.product.manufacturer) $(getprop ro.product.model), Android $(getprop ro.build.version.release)"
  # A module that turned itself off, or would at the next boot, asks again.
  if [ -f /data/adb/modules/throwback32/own_slot ] && [ ! -e /data/adb/modules/throwback32/disable ] &&
    [ ! -e "$TB32_OWN_LIVE" ]; then
    ui_print "- $phone: updating, you agreed to the untested way before"
  else
    ui_print "! UNTESTED ON THIS PHONE: $phone"
    ui_print "! No OnePlus zygote_tango service here, so the module starts its own second zygote."
    ui_print "! That was never run on a phone like this. It can cost you a few reboots. The module turns itself"
    ui_print "! off after a failed trial or a boot that hangs. Back up first and know your root tool's safe mode."
    ui_print "  Volume UP = install anyway    Volume DOWN = stop    (no key in 30 s = stop)"
    tb32_own_agree || abort "! Not installed, nothing changed"
  fi
  echo "$phone" > "$MODPATH/own_slot"
  # New files, new trial. The pass goes first: without the marks it would be a yes to the next live boot.
  rm -f "$TB32_OWN_OK"
  # The whole disk: the module's new files too, and no boot waits for it.
  sync
  rm -f "$TB32_OWN_LIVE" "$TB32_OWN_SHORT"
  tb32_own_say "$MODPATH" "32-bit ARM apps in a second arm64 zygote. UNTESTED on this phone. Reboot once for the trial, then once more to turn 32-bit apps on."
}

# --- post-fs-data.sh

# 0 = go on and stage the files. Every other answer leaves the phone stock.
tb32_own_gate() {
  if [ ! -f "$MODDIR/own_slot" ]; then
    tb32_log "gate: $TB32_RC missing; not an OnePlus Tango build, nothing done"
    return 1
  fi
  rm -f "$TB32_OWN_PID"
  TB32_OWN_KEY=$(tb32_own_key "$MODDIR")
  if [ -e "$TB32_OWN_LIVE" ]; then
    tb32_log "own: the last boot with 32-bit apps on did not complete: module turned off (touch disable), nothing done"
    tb32_own_off "the phone did not finish a boot with 32-bit apps on."
    return 1
  fi
  if [ "$(tb32_own_short)" -ge 3 ]; then
    tb32_log "own: 3 live boots in a row ended soon after they completed: module turned off (touch disable), nothing done"
    tb32_own_off "the phone went down soon after the boot, 3 times in a row."
    return 1
  fi
  # A trial that never came back: the phone went down with it (a kernel that panics on a foreign zygote). The
  # boot had completed by then, so the count of failed boots knows nothing of it. With the pass noted the trial
  # did return, and only the reboot came before the mark was gone.
  if [ -f "$TB32_OWN_TRIAL" ] && ! tb32_own_live; then
    tb32_log "own: the last trial did not come back: module turned off (touch disable), nothing done"
    tb32_own_off "this phone went down during the trial of the second zygote."
    return 1
  fi
  rm -f "$TB32_OWN_TRIAL"
  # The props must be there before zygote64 reads them. Late-loaded root and Samsung's early zygote are too late.
  if [ -n "$(getprop init.svc.zygote)" ]; then
    tb32_log "gate: zygote is $(getprop init.svc.zygote) before post-fs-data ended; nothing done"
    tb32_own_say "$MODDIR" "Idle: zygote starts before the module on this phone (late-loaded root, or an early zygote)."
    return 1
  fi
  # After a trial boot that did not complete, what an earlier trial said is not enough any more.
  [ "$fails" -gt 0 ] && rm -f "$TB32_OWN_OK"
  # Written now, not when the system gets to it: a panic must not bring them back.
  tb32_sync "$TB32_OWN_TRIAL" "$TB32_OWN_OK"
  return 0
}

# Has this system version passed the trial?
tb32_own_live() { [ "$(cat "$TB32_OWN_OK" 2> /dev/null)" = "$TB32_OWN_KEY" ]; }

tb32_own_short() {
  s=$(cat "$TB32_OWN_SHORT" 2> /dev/null)
  case "$s" in [0-9]) echo "$s" ;; *) echo 0 ;; esac
}

tb32_own_props() { echo "$TB32_PROPS" | grep -v '^ro\.vendor\.oplus\.'; }

# Keeps what the props were, marks the boot, then sets them. 1, with nothing set, when the mark cannot be left.
# The kept props come first: service.sh takes a boot that has them for a live one, and clears the mark.
tb32_own_announce() {
  tb32_own_props | while IFS='=' read -r k v; do echo "$k=$(getprop "$k")"; done > "$TB32_OWN_SAVED"
  touch "$TB32_OWN_LIVE"
  tb32_sync "$TB32_OWN_LIVE"
  if [ ! -e "$TB32_OWN_LIVE" ]; then
    rm -f "$TB32_OWN_SAVED"
    tb32_log "own: cannot write to $TB32_STATE: 32-bit apps stay off this boot"
    return 1
  fi
  tb32_own_props | while IFS='=' read -r k v; do
    resetprop -n "$k" "$v" || tb32_log "props: resetprop $k failed"
  done
  return 0
}

# Back to what they were; a prop that was not there goes.
tb32_own_restore_props() {
  [ -f "$TB32_OWN_SAVED" ] || return 0
  while IFS='=' read -r k v; do
    if [ -n "$v" ]; then resetprop -n "$k" "$v"; else resetprop --delete "$k"; fi
  done < "$TB32_OWN_SAVED"
  rm -f "$TB32_OWN_SAVED"
  tb32_log "own: props are back to the phone's own"
}

# --- service.sh, in the background

# A live boot completed. It counts as a short one until it has lasted a while: a phone that goes down right after
# each boot would otherwise do so for ever.
tb32_own_completed() {
  [ -e "$TB32_OWN_LIVE" ] || return # tb32_own_run gave up before: the module is off already
  tb32_put "$TB32_OWN_SHORT" $(($(tb32_own_short) + 1))
  tb32_sync "$TB32_OWN_SHORT"
  rm -f "$TB32_OWN_LIVE"
  tb32_sync "$TB32_OWN_LIVE"
  (sleep "${TB32_SETTLED_S:-120}" && rm -f "$TB32_OWN_SHORT") < /dev/null > /dev/null 2>&1 &
}

tb32_own_trial() {
  while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 3; done
  # A phone is busy right after a boot; let that pass.
  sleep "${TB32_TRIAL_DELAY:-20}"
  # An old pass beside the mark would read as this trial's.
  rm -f "$TB32_OWN_OK"
  tb32_sync "$TB32_OWN_OK"
  touch "$TB32_OWN_TRIAL"
  tb32_sync "$TB32_OWN_TRIAL"
  if [ ! -e "$TB32_OWN_TRIAL" ]; then
    tb32_log "own: cannot write to $TB32_STATE: no trial"
    return
  fi
  "$MODDIR/bin/tb32_slot" check 2>> "$TB32_LOG"
  "$MODDIR/bin/tb32_slot" trial 2>> "$TB32_LOG"
  rc=$?
  if [ "$rc" = 0 ]; then
    tb32_put "$TB32_OWN_OK" "$(cat "$TB32_OWN_KEYFILE")"
    tb32_own_say "$MODDIR" "Trial passed. REBOOT ONCE MORE to turn 32-bit apps on. (Untested on this phone.)"
    tb32_log "own: trial passed; the next boot announces 32-bit apps"
    tb32_sync "$TB32_OWN_OK" "$MODDIR/module.prop"
    rm -f "$TB32_OWN_TRIAL"
    tb32_sync "$TB32_OWN_TRIAL"
  else
    tb32_log "own: trial failed ($rc): module turned off (touch disable)"
    tb32_own_off "the second zygote does not start on this phone (code $rc)."
  fi
}

tb32_own_run() {
  tb32_own_say "$MODDIR" "32-bit ARM apps in a second arm64 zygote: on. (Untested on this phone.)"
  "$MODDIR/bin/tb32_slot" run "$TB32_OWN_PID" 2>> "$TB32_LOG"
  rc=$?
  # Only a failure gets here. Take the promise back before anything asks for it again.
  rm -f "$TB32_OWN_OK"
  tb32_own_restore_props
  if [ "$(getprop sys.boot_completed)" = 1 ]; then
    tb32_own_say "$MODDIR" "The second zygote stopped (code $rc). The next boot tries it again first. Log: $TB32_LOG"
    tb32_log "own: the second zygote is gone ($rc); 32-bit apps stop working until a new trial passed"
    return
  fi
  tb32_log "own: no second zygote ($rc) before the boot completed: module turned off, zygote64 starts again without us"
  tb32_own_off "the second zygote did not come up during a boot (code $rc)."
  setprop ctl.restart zygote
}

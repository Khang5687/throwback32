#!/system/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Blocking stage, before zygote-start. Order: bootloop guard, the module's own prop, safety gates, props, files
# (tmpfs + overlays).
MODDIR=${0%/*}
. "$MODDIR/common.sh"
mkdir -p "$TB32_STATE"
# Up to module 0.2.6 every user could write the files here (common.sh, umask).
chmod -R go-w "$TB32_STATE"
tb32_log "post-fs-data: start"
TB32_T0=$(tb32_uptime_cs)
trap 'tb32_log_elapsed post-fs-data' EXIT

# --- bootloop guard: post-fs-data marks the boot pending, service.sh clears it at sys.boot_completed.
fails=$(cat "$TB32_STATE/fail_count" 2>/dev/null)
case "$fails" in '' | *[!0-9]*) fails=0 ;; esac
if [ -f "$TB32_STATE/boot_pending" ]; then
  fails=$((fails + 1))
  tb32_put "$TB32_STATE/fail_count" "$fails"
  tb32_log "guard: previous boot did not complete ($fails in a row)"
fi
if [ "$fails" -ge 2 ]; then
  tb32_log "guard: 2 boots in a row did not complete: module turned off (touch disable), nothing done"
  if [ ! -f "$TB32_RC" ] && [ -f "$MODDIR/own_slot" ]; then
    . "$MODDIR/own.sh"
    tb32_own_off "two boots in a row did not complete."
    exit 0
  fi
  touch "$MODDIR/disable"
  rm -f "$TB32_STATE/boot_pending"
  tb32_put "$TB32_STATE/fail_count" 0
  exit 0
fi
: > "$TB32_STATE/boot_pending"
# A panic seconds from now must not take the mark with it.
tb32_sync "$TB32_STATE/fail_count" "$TB32_STATE/boot_pending"

# --- guard test (README.md): a number N in test_fail_boots cuts the next N boots short (service.sh reboots
# before sys.boot_completed), the way a real boot loop looks to the guard. Counted down before each cut.
n=$(cat "$TB32_STATE/test_fail_boots" 2>/dev/null)
case "$n" in '' | *[!0-9]*) n=0 ;; esac
if [ "$n" -gt 0 ]; then
  echo $((n - 1)) > "$TB32_STATE/test_fail_boots"
  : > "$TB32_STATE/test_reboot"
  tb32_log "guard test: this boot will be cut short ($((n - 1)) more after it)"
fi

# --- the module is on this boot: its version, for the Throwback32 app, which reads it without root
# (RootModule.PROP) and only then asks for root. Set before the gates: an idle module (tango32 on) still has
# a switch the app shows.
resetprop -n ro.throwback32.module "$(sed -n 's/^version=//p' "$MODDIR/module.prop")" ||
  tb32_log "props: resetprop ro.throwback32.module failed"

# --- gates: each one leaves the phone stock.
if tb32_tango32_on; then
  tb32_log "gate: tango32 is on; Throwback32 does nothing this boot (turn tango32 off first)"
  exit 0
fi
if ! tb32_root_tool; then
  tb32_log "gate: no KernelSU, Magisk or APatch found; nothing done"
  exit 0
fi
# program: the module's file that starts the zygote; slot: its name in /system/bin. On OnePlus that is the name
# init's service has; elsewhere our own (own.sh), so that nothing takes the phone for one with a 32-bit system.
program=tb32_launcher slot=app_process32 own=
if [ ! -f "$TB32_RC" ]; then
  . "$MODDIR/own.sh"
  tb32_own_gate || exit 0
  program=tb32_slot slot=tb32_slot own=1
fi
for f in $program libtb32nb.so; do
  if [ ! -f "$MODDIR/bin/$f" ]; then
    tb32_log "gate: $MODDIR/bin/$f missing, nothing done"
    exit 0
  fi
done

# --- stage on tmpfs (overlayfs refuses layers on /data: casefold f2fs).
if ! grep -q "^$TB32_SRC $TB32_STAGE tmpfs " /proc/mounts; then
  mkdir -p "$TB32_STAGE"
  if ! mount -t tmpfs -o mode=0755,nosuid,nodev "$TB32_SRC" "$TB32_STAGE"; then
    tb32_log "stage: tmpfs mount failed, nothing done"
    exit 0
  fi
fi
ok=1
mkdir -p "$TB32_STAGE/bin" "$TB32_STAGE/lib64" || ok=0
chcon u:object_r:system_file:s0 "$TB32_STAGE/bin" || ok=0
chcon u:object_r:system_lib_file:s0 "$TB32_STAGE/lib64" || ok=0
# The zygote program: the stock app_process64 of this boot, under a path NeoZygisk does not watch.
cp /system/bin/app_process64 "$TB32_STAGE/bin/tb32_app_process64" || ok=0
cp "$MODDIR/bin/$program" "$TB32_STAGE/bin/$slot" || ok=0
chmod 0755 "$TB32_STAGE/bin/tb32_app_process64" "$TB32_STAGE/bin/$slot" || ok=0
chcon u:object_r:zygote_exec:s0 "$TB32_STAGE/bin/tb32_app_process64" "$TB32_STAGE/bin/$slot" || ok=0
cp "$MODDIR/bin/libtb32nb.so" "$TB32_STAGE/lib64/libtb32nb.so" || ok=0
if [ -f "$MODDIR/bin/libtb32_runtime.so" ] && [ ! -e "$MODDIR/stub_only" ]; then
  cp "$MODDIR/bin/libtb32_runtime.so" "$TB32_STAGE/lib64/libtb32_runtime.so" || ok=0
fi
chmod 0644 "$TB32_STAGE"/lib64/*.so || ok=0
chcon u:object_r:system_lib_file:s0 "$TB32_STAGE"/lib64/*.so || ok=0
if [ "$ok" != 1 ]; then
  tb32_log "stage: copy/label failed, nothing mounted"
  umount -l "$TB32_STAGE"
  exit 0
fi

# --- overlays, stock layer first (a stock file of the same name wins). No mounts exist below these dirs on
# this phone (checked); refuse rather than hide one.
for row in /system/bin:bin /system/lib64:lib64; do
  tgt=${row%%:*}
  sub=${row#*:}
  if awk -v d="$tgt/" 'index($5, d) == 1 { found = 1 } END { exit !found }' /proc/self/mountinfo; then
    tb32_log "overlay: mounts below $tgt; skipped"
    continue
  fi
  if grep -q "^$TB32_SRC $tgt overlay .*lowerdir=$tgt:$TB32_STAGE/$sub" /proc/mounts; then
    continue
  fi
  if mount -t overlay "$TB32_SRC" -o "lowerdir=$tgt:$TB32_STAGE/$sub" "$tgt"; then
    tb32_log "overlay: $tgt mounted"
  else
    tb32_log "overlay: $tgt failed"
  fi
done

if [ ! -x "/system/bin/$slot" ] || [ ! -f /system/lib64/libtb32nb.so ]; then
  tb32_log "overlay: files not visible; undoing, no props set"
  umount -l /system/lib64 2>/dev/null
  umount -l /system/bin 2>/dev/null
  umount -l "$TB32_STAGE" 2>/dev/null
  exit 0
fi

# --- SELinux: the rule file is loaded by the root tool; Magisk and APatch also get it applied here, live.
[ "$TB32_TOOL" != ksu ] && tb32_sepolicy_live

# --- KernelSU: apps do not see the mounts.
tb32_hide_mounts

# --- props last: only when the files are in place does init start zygote_tango.
if [ -z "$own" ]; then
  echo "$TB32_PROPS" | while IFS='=' read -r k v; do
    resetprop -n "$k" "$v" || tb32_log "props: resetprop $k failed"
  done
elif tb32_own_live && tb32_own_announce; then
  tb32_log "own: live boot, 32-bit apps announced"
else
  echo "$TB32_OWN_KEY" > "$TB32_OWN_KEYFILE"
  tb32_log "own: trial boot, no props set; the second zygote is tried once the boot completed"
fi
tb32_log "post-fs-data: done ($(ls -Z "/system/bin/$slot" 2>&1))"
exit 0

#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Runs the root module's install and boot scripts on a fake phone, once per root tool (KernelSU, Magisk,
# APatch), with no phone and no root: bubblewrap gives a user namespace where we are root, /data, /system,
# /system_ext and /mnt are empty tmpfs, mounts and overlays are real, the shell is BusyBox ash (the shell of
# the three root tools), and chcon, resetprop, getprop, magiskpolicy, ksud, magisk, apd are logging stubs
# (fakeenv/stub.sh). Checks the mount source name, props, files, live sepolicy, timing log, status file, and
# the phone/ helper scripts.
# Phones without OnePlus' zygote_tango service (Pixel, Samsung, Xiaomi) run the real tb32_slot, built for this
# machine, with fakeenv/fake_zygote.c as the zygote: install, refusals, trial, use, failures, uninstall.
# Usage: sh module/tools/fakeenv-test.sh [--ref <git ref>]
#   --ref: also run the OnePlus path of the scripts at that ref and of this tree, once per root tool, and compare
#          every effect byte for byte (customize output, mounts, files, props, log without timings, trace of
#          commands).
# Needs: bwrap (bubblewrap) with user namespaces, busybox (a static one, like busybox-static), and cc and c++ with a
# static libc.
# TB32_FAKE_ONLY='own-*' runs only the scenarios whose name and arguments match (a shell pattern).
# TB32_FAKE_FULL=1 cuts the power at every command of the boot scripts, not at every 11th (some minutes more).
# Exit 0 when every check passes.
set -u
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
ref=
if [ "${1:-}" = --ref ]; then ref=${2:?--ref needs a git ref}; fi
bb=$(command -v busybox) || { echo "need busybox (apt: busybox-static)" >&2; exit 2; }
command -v bwrap > /dev/null || { echo "need bwrap (apt: bubblewrap)" >&2; exit 2; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/applets" "$work/slot"
# Static: the sandbox has no libraries.
${CC:-cc} -static -O1 -DTB32_HOST_TEST "$repo/module/src/launcher/tb32_slot.c" -o "$work/slot/tb32_slot" &&
  ${CC:-cc} -static -O1 "$here/fakeenv/fake_zygote.c" -o "$work/slot/fake_zygote" ||
  { echo "need cc with a static libc (apt: gcc libc6-dev)" >&2; exit 2; }
# The runtime's own reading of the user's choices, over the fake phone's props.
${CXX:-c++} -static -O1 -I"$repo/runtime/host/include" "$here/fakeenv/choice.cpp" -o "$work/slot/choice" ||
  { echo "need c++ with a static libstdc++ (apt: g++)" >&2; exit 2; }
for a in $("$bb" --list); do ln -s /busybox "$work/applets/$a"; done

extra=
# sandbox <env VAR=value ...> -- <inner.sh args>; module sources are /repo/module (this tree) and /ref/module.
sandbox() {
  envs=
  while [ "$1" != -- ]; do envs="$envs --setenv ${1%%=*} ${1#*=}"; shift; done
  shift
  # shellcheck disable=SC2086
  timeout 120 bwrap --unshare-user --unshare-pid --uid 0 --gid 0 --cap-add ALL --die-with-parent \
    --ro-bind "$bb" /busybox --ro-bind "$work/applets" /applets --ro-bind "$here/fakeenv" /stubs \
    --ro-bind "$repo/module" /repo/module --ro-bind "$work/slot" /slot ${refbind:-} \
    --tmpfs /data --tmpfs /system --tmpfs /system_ext --tmpfs /mnt --tmpfs /fake --tmpfs /tmp \
    --proc /proc --dev /dev $extra $envs \
    /busybox ash /stubs/inner.sh "$@"
}

refbind=
if [ -n "$ref" ]; then
  mkdir -p "$work/ref/module"
  git -C "$repo" archive "$ref" module/ksu module/phone | tar -x -C "$work/ref" || { echo "cannot read $ref" >&2; exit 2; }
  refbind="--ro-bind $work/ref/module /ref/module"
fi

# Can this sandbox mount a tmpfs and an overlay as uid 0? If not, say why instead of failing every boot check.
if ! probe=$(sandbox -- canmount 2>&1); then
  echo "the fake phone cannot mount here: $probe" >&2
  echo "Needs user namespaces. Ubuntu 24.04: sudo sysctl kernel.apparmor_restrict_unprivileged_userns=0" >&2
  echo "Ubuntu 25.10 and later also confine bwrap's child: sudo apparmor_parser -R /etc/apparmor.d/bwrap-userns-restrict" >&2
  exit 2
fi

out=$work/results
: > "$out"
run() {
  # shellcheck disable=SC2254
  case "$*" in ${TB32_FAKE_ONLY:-*}) ;; *) return ;; esac
  {
    sandbox -- "$@"
    rc=$?
    [ $rc -le 1 ] || echo "FAIL $*: ended with $rc (124: over 2 minutes)"
  } | tee -a "$out"
}

for tool in ksu magisk apatch; do
  run boot "$tool" env
  run boot "$tool" fs
  run customize "$tool" ok
  run install "$tool"
  run toggle "$tool"
  run service "$tool"
done
run customize magisk zygisk
run customize ksu arm
run customize none none
run boot-precedence
run boot-magisk-over-leftover
run boot-none
run boot-tango32
run boot-old-ksud
run boot-sepolicy-fails
run boot-no-magiskpolicy
run install none
run install-override
run slow
run savedtrim
run offline
run storage
for what in on changing off boot; do run offline-folder $what; done
run choice
run crashwatch-trim
for what in crash exit sender number folder no-uid; do run crashwatch-record $what; done
# /proc/uptime read with a fraction that is not valid octal, and a long uptime.
n=0
for row in "12.08 55.31:1208" "100.07 1.00:10007" "0.09 0.00:9" "86400.00 5.00:8640000"; do
  n=$((n + 1))
  echo "${row%:*}" > "$work/uptime.$n"
  extra="--ro-bind $work/uptime.$n /proc/uptime"
  sandbox UPTIME_EXPECT="${row#*:}" -- uptime | tee -a "$out"
done
extra=

# Phones without OnePlus' service.
for phone in pixel samsung xiaomi; do
  run own-install "$phone" up
  run own-install "$phone" down
  run own-install "$phone" none
done
run own-install pixel scripted
run own-cycle pixel ksu
run own-cycle samsung magisk
run own-cycle xiaomi apatch
for why in tango old-android zygote64-32 no-arm64 other-slot no-resetprop no-binary no-zygote64; do
  run own-refuse "$why"
done
printf 'nodev\ttmpfs\n\text4\n' > "$work/filesystems"
extra="--ro-bind $work/filesystems /proc/filesystems"
run own-refuse no-overlay
extra=
for mode in exit hang nobridge dies wrong-domain; do
  [ "$mode" = dies ] || run own-trial-fails "$mode"
  run own-live-fails "$mode"
done
run own-fails-later
run own-files-gone
run own-trial-panic
run own-trial-script
run own-early-zygote
run own-failed-boots
run own-alternate
run own-cut-trials
run own-short-boots
run own-torn-state
run own-no-space
run own-safe-mode
# Every order of 4 boots of 3 kinds (a de Bruijn sequence, in parts that overlap by 3).
for order in GGGGHGGGEGGHHGG HGGHEGGEHGGEEGH EGHGHGEGHHHGHHE HHEGHEHGHEEGEGE EGEHHGEHEGEEHGE HGEEEHHHHEHHEEH \
  EEHEHEEEEGGG; do
  run own-orders $order
done
run sync fsync
run sync sync
# Power loss: at every command in 5 parts, or at some.
if [ "${TB32_FAKE_FULL:-}" = 1 ]; then from="1 2 3 4 5" step=5; else from=5 step=11; fi
for writes in kept lost; do
  for first in $from; do
    for state in hung trial live; do run own-power-loss $state $writes $first $step; done
    for state in trial completed off; do run own-power-loss-service $state $writes $first $step; done
  done
done
run own-system-update
run own-update
run own-no-marker

if [ -n "$ref" ]; then
  for tool in ksu magisk apatch; do
    sandbox MODSRC=/ref/module -- dump "$tool" > "$work/dump.ref" 2>&1
    sandbox MODSRC=/repo/module -- dump "$tool" > "$work/dump.new" 2>&1
    if cmp -s "$work/dump.ref" "$work/dump.new" && [ -s "$work/dump.new" ]; then
      echo "PASS byte-same: OnePlus path with $tool equals $ref ($(wc -l < "$work/dump.new") lines of effects)" | tee -a "$out"
    else
      echo "FAIL byte-same: OnePlus path with $tool differs from $ref:" | tee -a "$out"
      diff "$work/dump.ref" "$work/dump.new" | head -40
    fi
  done
else
  echo "SKIP byte-same: no --ref given"
fi

pass=$(grep -c '^PASS' "$out")
fail=$(grep -c '^FAIL' "$out")
echo
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]

#!/bin/sh
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Runs the root module's install and boot scripts on a fake phone, once per root tool (KernelSU, Magisk,
# APatch), with no phone and no root: bubblewrap gives a user namespace where we are root, /data, /system,
# /system_ext and /mnt are empty tmpfs, mounts and overlays are real, the shell is BusyBox ash (the shell of
# the three root tools), and chcon, resetprop, getprop, magiskpolicy, ksud, magisk, apd are logging stubs
# (fakeenv/stub.sh). Checks the mount source name, props, files, live sepolicy, timing log, status file, and
# the phone/ helper scripts.
# Usage: sh module/tools/fakeenv-test.sh [--ref <git ref>]
#   --ref: also run the KernelSU path of the scripts at that ref and of this tree, and compare every effect
#          byte for byte (customize output, mounts, files, props, log without timings, trace of commands).
# Needs: bwrap (bubblewrap) with user namespaces, and busybox (a static one, like busybox-static).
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
mkdir "$work/applets"
for a in $("$bb" --list); do ln -s /busybox "$work/applets/$a"; done

extra=
# sandbox <env VAR=value ...> -- <inner.sh args>; module sources are /repo/module (this tree) and /ref/module.
sandbox() {
  envs=
  while [ "$1" != -- ]; do envs="$envs --setenv ${1%%=*} ${1#*=}"; shift; done
  shift
  # shellcheck disable=SC2086
  bwrap --unshare-user --uid 0 --gid 0 --cap-add ALL --die-with-parent \
    --ro-bind "$bb" /busybox --ro-bind "$work/applets" /applets --ro-bind "$here/fakeenv" /stubs \
    --ro-bind "$repo/module" /repo/module ${refbind:-} \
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
run() { sandbox -- "$@" | tee -a "$out"; }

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
run customize ksu norc
run customize none none
run boot-precedence
run boot-magisk-over-leftover
run boot-none
run boot-tango32
run boot-sepolicy-fails
run boot-no-magiskpolicy
run install none
run install-override
run slow
run savedtrim
run crashwatch-trim
# /proc/uptime read with a fraction that is not valid octal, and a long uptime.
n=0
for row in "12.08 55.31:1208" "100.07 1.00:10007" "0.09 0.00:9" "86400.00 5.00:8640000"; do
  n=$((n + 1))
  echo "${row%:*}" > "$work/uptime.$n"
  extra="--ro-bind $work/uptime.$n /proc/uptime"
  sandbox UPTIME_EXPECT="${row#*:}" -- uptime | tee -a "$out"
done
extra=

if [ -n "$ref" ]; then
  sandbox MODSRC=/ref/module -- dump-ksu > "$work/dump.ref" 2>&1
  sandbox MODSRC=/repo/module -- dump-ksu > "$work/dump.new" 2>&1
  if cmp -s "$work/dump.ref" "$work/dump.new" && [ -s "$work/dump.new" ]; then
    echo "PASS byte-same: KernelSU path of this tree equals $ref ($(wc -l < "$work/dump.new") lines of effects)" | tee -a "$out"
  else
    echo "FAIL byte-same: KernelSU path differs from $ref:" | tee -a "$out"
    diff "$work/dump.ref" "$work/dump.new" | head -40
  fi
else
  echo "SKIP byte-same: no --ref given"
fi

pass=$(grep -c '^PASS' "$out")
fail=$(grep -c '^FAIL' "$out")
echo
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]

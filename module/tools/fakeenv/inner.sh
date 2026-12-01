#!/busybox ash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Runs inside the sandbox that ../fakeenv-test.sh builds: a fake phone (/data, /system, /system_ext, /mnt are
# empty tmpfs, mounts are real, we are root in a user namespace) and BusyBox ash, the shell of the root tools.
# Usage: inner.sh <scenario> [args]; prints "PASS name: what" / "FAIL name: why" lines, or a state dump.
S=$1
shift
LABEL="$S${1:+ $*}"
MODSRC=${MODSRC:-/repo/module}
PATH=/fake/bin:/applets
export PATH
M=/data/adb/modules/throwback32
FAILED=0

pass() { echo "PASS $LABEL: $*"; }
fail() { echo "FAIL $LABEL: $*"; FAILED=1; }
# check "what" <test command...>
check() {
  what=$1
  shift
  if "$@"; then pass "$what"; else fail "$what"; fi
}
has() { grep -q -- "$2" "$1"; }          # has <file> <fixed text or regex>
hasnt() { ! grep -q -- "$2" "$1" 2> /dev/null; }
count_is() { n=$(grep -c -- "$2" "$1" 2> /dev/null); [ "${n:-0}" = "$3" ]; } # count_is <file> <pattern> <n>
nprops() { n=0; for f in /data/props/*; do [ -e "$f" ] && n=$((n + 1)); done; echo $n; }

fake_phone() {
  mkdir -p /system/bin /system/lib64 /system_ext/etc/init /data/adb/modules /data/props /fake/bin "$M/bin"
  echo stock64 > /system/bin/app_process64
  echo stocklib > /system/lib64/libstock.so
  : > /system_ext/etc/init/init.otranslator.zygote.rc
  cp "$MODSRC"/ksu/* "$M/"
  for f in tb32_launcher libtb32nb.so libtb32_runtime.so; do echo "$f" > "$M/bin/$f"; done
  for c in chcon resetprop getprop reboot; do cp /stubs/stub.sh /fake/bin/$c; done
}
# Commands a root tool puts on the PATH of its module scripts.
tool_commands() {
  case $1 in
    magisk) cp /stubs/stub.sh /fake/bin/magisk; cp /stubs/stub.sh /fake/bin/magiskpolicy ;;
    apatch) cp /stubs/stub.sh /fake/bin/magiskpolicy ;;
    ksu) cp /stubs/stub.sh /fake/bin/ksud ;;
  esac
}
# What the module manager puts in the environment of module scripts.
tool_env() {
  unset KSU APATCH MAGISK_VER_CODE
  case $1 in
    ksu) export KSU=true KSU_VER=3.4.2 ;;
    apatch) export APATCH=true APATCH_VER_CODE=11000 MAGISK_VER_CODE=27000 ;; # APatch also looks like Magisk
    magisk) export MAGISK_VER_CODE=28100 ;;
  esac
}
# The tool's own files, for scripts run without its environment (su -c).
tool_files() {
  case $1 in
    ksu) mkdir -p /data/adb/ksu/bin; cp /stubs/stub.sh /data/adb/ksu/bin/ksud ;;
    apatch) cp /stubs/stub.sh /data/adb/apd ;;
    magisk) mkdir -p /data/adb/magisk; cp /stubs/stub.sh /data/adb/magisk/magisk; cp /stubs/stub.sh /fake/bin/magisk ;;
  esac
}
src_of() { case $1 in ksu) echo KSU ;; apatch) echo APatch ;; magisk) echo magisk ;; esac; }
state_log() { sed 's/^[0-9-]* [0-9:]* //' /data/adb/throwback32/tb32.log 2> /dev/null; }
run_boot() { ( ash "$M/post-fs-data.sh" ) > /data/boot.out 2>&1; echo $? > /data/boot.rc; }

# --- post-fs-data.sh with the root tool's environment (env) or only its files (fs).
scn_boot() {
  tool=$1 mode=$2
  src=$(src_of "$tool")
  fake_phone
  tool_commands "$tool"
  # A tool that is not KernelSU can have magiskpolicy; KernelSU may have it too and must not use it.
  cp /stubs/stub.sh /fake/bin/magiskpolicy
  if [ "$mode" = env ]; then tool_env "$tool"; else unset KSU APATCH MAGISK_VER_CODE; tool_files "$tool"; fi
  run_boot
  check "exit 0" [ "$(cat /data/boot.rc)" = 0 ]
  check "stage tmpfs has source $src" count_is /proc/mounts "^$src /mnt/tb32 tmpfs " 1
  check "overlay /system/bin has source $src" count_is /proc/mounts "^$src /system/bin overlay " 1
  check "overlay /system/lib64 has source $src" count_is /proc/mounts "^$src /system/lib64 overlay " 1
  others=0
  for s in KSU APatch magisk; do [ "$s" != "$src" ] && others=$((others + $(grep -c "^$s " /proc/mounts))); done
  check "no mount carries another tool's name" [ "$others" = 0 ]
  check "launcher visible as /system/bin/app_process32" [ "$(cat /system/bin/app_process32)" = tb32_launcher ]
  check "bridge visible in /system/lib64" [ "$(cat /system/lib64/libtb32nb.so)" = libtb32nb.so ]
  check "stock files still visible" [ "$(cat /system/bin/app_process64)" = stock64 ]
  check "stock app_process64 copied for the zygote" [ "$(cat /mnt/tb32/bin/tb32_app_process64)" = stock64 ]
  check "10 props set (9 + ro.throwback32.module)" [ "$(nprops)" = 10 ]
  check "ro.throwback32.module is the module version" [ "$(cat /data/props/ro.throwback32.module)" = "$(sed -n 's/^version=//p' "$M/module.prop")" ]
  check "abilist32 prop" [ "$(cat /data/props/ro.product.cpu.abilist32)" = armeabi-v7a,armeabi ]
  if [ "$tool" = ksu ]; then
    check "sepolicy not applied live (KernelSU loads the file)" count_is /data/trace.log '^magiskpolicy' 0
  else
    check "sepolicy.rule applied live once" count_is /data/trace.log "^magiskpolicy --live --apply $M/sepolicy.rule\$" 1
    check "log says it was applied" has /data/adb/throwback32/tb32.log "sepolicy: sepolicy.rule applied live"
  fi
  check "timing line names the tool" count_is /data/adb/throwback32/tb32.log "took [0-9]* ms (root tool $tool)\$" 1
  ms=$(sed -n "s/.*took \([0-9]*\) ms.*/\1/p" /data/adb/throwback32/tb32.log)
  check "post-fs-data under 5000 ms (took $ms)" [ "$ms" -lt 5000 ]
  check "boot marked pending for the guard" [ -f /data/adb/throwback32/boot_pending ]
  if [ "$FAILED" = 1 ]; then
    echo "--- $LABEL: what the script said (output, log, mounts)"
    cat /data/boot.out
    state_log
    grep -E ' /(mnt|system)' /proc/mounts
    echo "---"
  fi
}

scn_boot_precedence() { # APatch's env also has MAGISK_VER_CODE; leftover ksud must not win over a variable
  fake_phone
  tool_commands apatch
  tool_files ksu
  tool_env apatch
  run_boot
  check "APatch beats MAGISK_VER_CODE and a leftover ksud" count_is /proc/mounts '^APatch /system/bin overlay ' 1
}
scn_boot_magisk_over_leftover() {
  fake_phone
  tool_commands magisk
  tool_files ksu
  tool_env magisk
  run_boot
  check "Magisk variable beats a leftover ksud" count_is /proc/mounts '^magisk /system/bin overlay ' 1
}

scn_boot_none() {
  fake_phone
  unset KSU APATCH MAGISK_VER_CODE
  run_boot
  check "exit 0" [ "$(cat /data/boot.rc)" = 0 ]
  check "no mounts of ours" [ "$(grep -cE '^(KSU|APatch|magisk) ' /proc/mounts)" = 0 ]
  check "only ro.throwback32.module is set" [ "$(nprops)" = 1 ]
  check "log says why" has /data/adb/throwback32/tb32.log "no KernelSU, Magisk or APatch found"
}
scn_boot_tango32() {
  fake_phone
  mkdir -p /data/adb/modules/tango32
  tool_env magisk
  run_boot
  check "tango32 on: nothing mounted" [ "$(grep -cE '^(KSU|APatch|magisk) ' /proc/mounts)" = 0 ]
  check "tango32 on: only ro.throwback32.module is set" [ "$(nprops)" = 1 ]
}
scn_boot_sepolicy_fails() {
  fake_phone
  tool_commands magisk
  : > /data/magiskpolicy_fails
  tool_env magisk
  run_boot
  check "failed live sepolicy does not stop the boot work" [ "$(nprops)" = 10 ]
  check "failure is logged" has /data/adb/throwback32/tb32.log "live apply failed"
}
scn_boot_no_magiskpolicy() {
  fake_phone
  tool_env apatch
  run_boot
  check "no magiskpolicy: props still set" [ "$(nprops)" = 10 ]
  check "log says no magiskpolicy" has /data/adb/throwback32/tb32.log "no magiskpolicy"
}

# --- customize.sh, sourced by the installer. $1 = tool, $2 = extra: arch=arm | norc | zygisk
run_customize() {
  ( ARCH=${ARCH:-arm64}
    MODPATH=$M
    abort() { echo "ABORT $*"; exit 1; }
    ui_print() { echo "UI $*"; }
    set_perm() { :; }
    set_perm_recursive() { :; }
    . "$M/customize.sh" ) > /data/cust.out 2>&1
  echo $? > /data/cust.rc
}
scn_customize() {
  tool=$1 extra=$2
  fake_phone
  tool_commands "$tool"
  tool_env "$tool"
  [ "$extra" = zygisk ] && echo 1 > /data/zygisk
  [ "$extra" = norc ] && rm /system_ext/etc/init/init.otranslator.zygote.rc
  [ "$extra" = arm ] && ARCH=arm
  [ "$extra" = none ] && unset KSU APATCH MAGISK_VER_CODE
  run_customize
  case "$extra" in
    arm) check "abort on a 32-bit device" has /data/cust.out "ABORT ! Needs an arm64 device" ;;
    norc) check "abort without zygote_tango" has /data/cust.out "ABORT ! No OnePlus zygote_tango" ;;
    none) check "abort without a root tool" has /data/cust.out "ABORT ! Needs KernelSU, Magisk or APatch" ;;
    *)
      check "installs (exit 0)" [ "$(cat /data/cust.rc)" = 0 ]
      check "final line" has /data/cust.out "UI - Throwback32 spike installed; reboot to start"
      check "skip_mount set" [ -f "$M/skip_mount" ]
      if [ "$tool" = ksu ]; then
        check "no beta line on KernelSU" hasnt /data/cust.out beta
      else
        name=$(case $tool in magisk) echo Magisk ;; apatch) echo APatch ;; esac)
        check "beta line names $name" has /data/cust.out "UI ! $name support is beta"
      fi
      if [ "$extra" = zygisk ]; then
        check "Zygisk warning" has /data/cust.out "built-in Zygisk is on"
      else
        check "no Zygisk warning" hasnt /data/cust.out Zygisk
      fi
      if [ "$tool" != magisk ]; then
        check "Zygisk setting only read on Magisk" count_is /data/trace.log '^magisk ' 0
      fi ;;
  esac
}

# --- phone/install.sh and phone/toggle.sh, run as su would: no tool environment, only its files.
scn_install() {
  tool=$1
  fake_phone
  unset KSU APATCH MAGISK_VER_CODE
  mkdir -p /data/adb/modules/tango32 "$M"
  : > /data/x.zip
  : > "$M/disable"
  [ "$tool" != none ] && tool_files "$tool"
  ( ash "$MODSRC/phone/install.sh" /data/x.zip ) > /data/inst.out 2>&1
  rc=$?
  if [ "$tool" = none ]; then
    check "exit 1 without a root tool" [ "$rc" = 1 ]
    check "tango32 left alone" [ ! -e /data/adb/modules/tango32/disable ]
    return
  fi
  want=$(case $tool in ksu) echo "ksud module install /data/x.zip" ;; magisk) echo "magisk --install-module /data/x.zip" ;; apatch) echo "apd module install /data/x.zip" ;; esac)
  check "runs '$want'" count_is /data/trace.log "^$want\$" 1
  check "prints install exit 0" has /data/inst.out "^install exit 0"
  check "tango32 turned off" [ -e /data/adb/modules/tango32/disable ]
  check "our disable file removed" [ ! -e "$M/disable" ]
}
scn_install_override() {
  fake_phone
  unset KSU APATCH MAGISK_VER_CODE
  mkdir -p /data/adb/modules
  : > /data/x.zip
  tool_files ksu
  tool_files apatch
  ( ash "$MODSRC/phone/install.sh" /data/x.zip ) > /data/inst.out 2>&1
  check "both tools' files: APatch is taken" count_is /data/trace.log '^apd module install' 1
  ( TB32_ROOT_TOOL=ksu ash "$MODSRC/phone/install.sh" /data/x.zip ) > /data/inst.out 2>&1
  check "TB32_ROOT_TOOL=ksu overrides" count_is /data/trace.log '^ksud module install' 1
}
scn_toggle() {
  tool=$1
  fake_phone
  unset KSU APATCH MAGISK_VER_CODE
  tool_files "$tool"
  [ "$tool" = ksu ] && cp /stubs/stub.sh /fake/bin/ksud
  ( ash "$MODSRC/phone/toggle.sh" off ) > /data/tog.out 2>&1
  has /data/tog.out "^toggle off exit 0" && pass "off exits 0" || fail "off exits 0"
  case $tool in
    magisk) check "off: disable file created" [ -e "$M/disable" ]
            check "off: reported" has /data/tog.out "throwback32: off next boot" ;;
    *) check "off runs the tool" count_is /data/trace.log "^$(case $tool in ksu) echo ksud ;; apatch) echo apd ;; esac) module disable throwback32\$" 1 ;;
  esac
  ( ash "$MODSRC/phone/toggle.sh" on ) > /data/tog.out 2>&1
  has /data/tog.out "^toggle on exit 0" && pass "on exits 0" || fail "on exits 0"
  case $tool in
    magisk) check "on: disable file removed" [ ! -e "$M/disable" ]
            check "on: reported" has /data/tog.out "throwback32: on next boot" ;;
    *) check "on runs the tool" count_is /data/trace.log "^$(case $tool in ksu) echo ksud ;; apatch) echo apd ;; esac) module enable throwback32\$" 1 ;;
  esac
  mkdir -p /data/adb/modules/tango32
  ( ash "$MODSRC/phone/toggle.sh" on ) > /data/tog.out 2>&1
  rc=$?
  check "on refused while tango32 is on" [ "$rc" = 1 ]
  check "refusal asks to turn tango32 off" has /data/tog.out "tango32 is on"
}

# --- service.sh: the status file names the tool.
scn_service() {
  tool=$1
  fake_phone
  mkdir -p /data/adb/throwback32
  tool_env "$tool"
  echo 1 > /data/props/sys.boot_completed
  ( ash "$M/service.sh" ) > /data/svc.out 2>&1
  i=0
  while [ ! -s /data/adb/throwback32/status.txt ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
  check "status.txt names the tool and source" has /data/adb/throwback32/status.txt "^root tool: $tool (mount source $(src_of "$tool"))\$"
}

# --- savedtrim.sh: all games' saved translations under 1 GB, oldest first, never a running game's file.
# saved_file <user> <package> <MB> <touch -t time>: a sparse saved-translations file of that size and time.
saved_path() { echo "/data/user/$1/$2/code_cache/translations/$2-f1l1n1c0.tb32code"; }
saved_file() {
  mkdir -p "/data/user/$1/$2/code_cache/translations"
  truncate -s "$3"M "$(saved_path "$1" "$2")"
  touch -t "$4" "$(saved_path "$1" "$2")"
}
kept() { for p in "$@"; do [ -f "$(saved_path ${p%%/*} ${p#*/})" ] || return 1; done; } # kept <user>/<package>...
gone() { for p in "$@"; do [ ! -e "$(saved_path ${p%%/*} ${p#*/})" ] || return 1; done; }
scn_savedtrim() {
  fake_phone
  st=/data/adb/throwback32
  mkdir -p $st
  # flock: refuses the files in /data/held (a running runtime's lock). This BusyBox has no flock applet; on
  # the phone the root tool's BusyBox or toybox has one.
  printf '#!/busybox ash\nf=$(readlink /proc/$$/fd/8)\n! grep -qxF "$f" /data/held 2> /dev/null\n' > /fake/bin/flock
  chmod 755 /fake/bin/flock
  trim() { ( ash "$M/savedtrim.sh" $st /data/user ) > /data/trim.out 2>&1; }
  # 900 MB in all: nothing goes.
  saved_file 0 com.a 250 202601010100
  saved_file 0 com.b 250 202601020100
  saved_file 0 com.c 200 202601030100
  saved_file 10 com.d 200 202601040100
  trim
  check "under 1 GB: every file stays" kept 0/com.a 0/com.b 0/com.c 10/com.d
  # 1300 MB: the two oldest go (com.a, then com.b), the newer ones stay.
  saved_file 0 com.e 200 202601050100
  saved_file 0 com.f 200 202601060100
  trim
  check "over 1 GB: the two oldest files go" gone 0/com.a 0/com.b
  check "over 1 GB: newer files stay, other user too" kept 0/com.c 10/com.d 0/com.e 0/com.f
  check "the drop is logged" has $st/tb32.log "savedtrim: dropped $(saved_path 0 com.a) (250 MB"
  # 1300 MB again; the oldest game runs (a process named com.a, found by the real pidof), the next oldest is
  # held (flock): the two after them go.
  saved_file 0 com.a 250 202512010100
  saved_file 0 com.b 250 202512020100
  : > /data/running
  (printf com.a > /proc/self/comm && while [ -e /data/running ]; do sleep 0.1; done) &
  r=$!
  i=0
  until pidof com.a > /dev/null || [ $i -ge 50 ]; do sleep 0.1; i=$((i + 1)); done
  saved_path 0 com.b > /data/held
  trim
  check "a running game's file stays" kept 0/com.a
  check "a file held by a runtime stays" kept 0/com.b
  check "the oldest files not in use go instead" gone 0/com.c 10/com.d
  check "the running game is logged" has $st/tb32.log "savedtrim: kept $(saved_path 0 com.a), com.a runs"
  rm /data/running
  wait $r
  : > /data/held
  # Files that are not <user>/<package>/code_cache/translations/*.tb32code stay, however old and big.
  g=/data/user/0/com.g
  mkdir -p $g/code_cache/translations/sub $g/cache $g/code_cache/other
  others="$g/code_cache/translations/x.tb32code.bak $g/code_cache/translations/sub/y.tb32code $g/cache/z.tb32code
    $g/code_cache/other/w.tb32code $g/code_cache/translations/notes"
  for f in $others; do
    truncate -s 600M "$f"
    touch -t 202001010000 "$f"
  done
  ln -s $g/cache/z.tb32code $g/code_cache/translations/link.tb32code
  saved_file 0 com.h 600 202602010100
  trim
  ok=1
  for f in $others $g/code_cache/translations/link.tb32code; do [ -e "$f" ] || ok=0; done
  check "non-matching files and a symlink stay" [ $ok = 1 ]
  check "matching files still trim around them" gone 0/com.a 0/com.b
  # One run at a time: a guard left in place makes a second run do nothing.
  saved_file 0 com.i 900 202601070100
  mkdir $st/savedtrim.run
  trim
  check "a run while another runs does nothing" kept 0/com.e
  check "the other run's guard stays" [ -d $st/savedtrim.run ]
  rmdir $st/savedtrim.run
  trim
  check "the next run trims" gone 0/com.e
  check "the guard is gone after a run" [ ! -e $st/savedtrim.run ]
}

# --- crashwatch.sh: a trim in the background at its start, past a guard a killed run left.
scn_crashwatch_trim() {
  fake_phone
  st=/fake/state
  mkdir -p $st/savedtrim.run
  printf '#!/busybox ash\nexit 0\n' > /fake/bin/logcat
  chmod 755 /fake/bin/logcat
  saved_file 0 com.a 700 202601010100
  saved_file 0 com.b 700 202601020100
  ash "$M/crashwatch.sh" $st > /dev/null 2>&1 &
  w=$!
  i=0
  while [ -e "$(saved_path 0 com.a)" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
  kill $w 2> /dev/null
  check "the start trim ran past a stale guard" gone 0/com.a
  check "the start trim kept the newer file" kept 0/com.b
}

# The driver's probe: can this sandbox mount a tmpfs and an overlay, as uid 0? Prints why not.
scn_canmount() {
  [ "$(id -u)" = 0 ] || { echo "not uid 0 (uid $(id -u))"; exit 1; }
  mkdir -p /fake/t /fake/l /fake/u /fake/w /fake/m
  mount -t tmpfs probe /fake/t || { echo "tmpfs: mount refused"; exit 1; }
  mount -t overlay -o lowerdir=/fake/l,upperdir=/fake/u,workdir=/fake/w probe /fake/m ||
    { echo "overlayfs: mount refused"; exit 1; }
}

# --- common.sh helpers.

scn_uptime() { # UPTIME_EXPECT = centiseconds for the /proc/uptime the driver bound
  fake_phone
  . "$M/common.sh"
  got=$(tb32_uptime_cs)
  check "uptime '$(cut -d' ' -f1 /proc/uptime)' -> $UPTIME_EXPECT cs (got $got)" [ "$got" = "$UPTIME_EXPECT" ]
}
scn_slow() {
  fake_phone
  . "$M/common.sh"
  TB32_TOOL=apatch
  TB32_T0=$(($(tb32_uptime_cs) - 700))
  tb32_log_elapsed post-fs-data
  check "7 s run is logged SLOW with the APatch limit" has /data/adb/throwback32/tb32.log "took 7[0-9][0-9][0-9] ms (root tool apatch) SLOW"
  TB32_T0=$(tb32_uptime_cs)
  tb32_log_elapsed post-fs-data
  check "a quick run is not SLOW" count_is /data/adb/throwback32/tb32.log SLOW 1
}

# --- every effect of the KernelSU path, for the old-against-new comparison in fakeenv-test.sh.
scn_dump_ksu() {
  fake_phone
  tool_commands ksu
  cp /stubs/stub.sh /fake/bin/magiskpolicy
  : > /data/x.zip
  mkdir -p /data/adb/modules/tango32
  echo "== customize"
  tool_env ksu
  run_customize
  cat /data/cust.out /data/cust.rc
  echo "== post-fs-data"
  run_boot
  cat /data/boot.out /data/boot.rc
  echo "== mounts"
  grep -E '^KSU ' /proc/mounts
  echo "== files"
  (cd / && find mnt/tb32 system/bin system/lib64 -type f | sort | xargs cksum)
  echo "== props"
  (cd /data/props && for p in *; do echo "$p=$(cat "$p")"; done)
  echo "== state"
  ls /data/adb/throwback32
  state_log | grep -v 'took [0-9]* ms'
  echo "== service"
  echo 1 > /data/props/sys.boot_completed
  ( ash "$M/service.sh" ) > /data/svc.out 2>&1
  sleep 1
  cat /data/svc.out
  grep -v '^root tool: \|^boot: ' /data/adb/throwback32/status.txt
  echo "== install and toggle (su, KernelSU files)"
  unset KSU
  tool_files ksu
  cp /stubs/stub.sh /fake/bin/ksud
  ( ash "$MODSRC/phone/install.sh" /data/x.zip ) 2>&1
  ( ash "$MODSRC/phone/toggle.sh" off ) 2>&1
  ( ash "$MODSRC/phone/toggle.sh" on ) 2>&1
  rm -rf /data/adb/modules/tango32
  ( ash "$MODSRC/phone/toggle.sh" on ) 2>&1
  echo "== trace"
  cat /data/trace.log
}

"scn_$(echo "$S" | tr - _)" "$@"
exit $FAILED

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
root_only() { [ -e "$1/tb32.log" ] && [ -z "$(find "$1" -perm /022)" ]; } # root_only <folder>
nprops() { n=0; for f in /data/props/*; do [ -e "$f" ] && n=$((n + 1)); done; echo $n; }

fake_phone() {
  mkdir -p /system/bin /system/lib64 /system_ext/etc/init /data/adb/modules /data/props /fake/bin "$M/bin"
  echo stock64 > /system/bin/app_process64
  echo stocklib > /system/lib64/libstock.so
  : > /system_ext/etc/init/init.otranslator.zygote.rc
  cp "$MODSRC"/ksu/* "$M/"
  for f in tb32_launcher libtb32nb.so libtb32_runtime.so; do echo "$f" > "$M/bin/$f"; done
  for c in chcon resetprop getprop setprop reboot cmd; do cp /stubs/stub.sh /fake/bin/$c; done
  cp /stubs/disk.sh /fake/bin/fsync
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
  # The root tools' own umask, and what an earlier version of the module left with it.
  umask 0
  mkdir -p /data/adb/throwback32/crashes/1-2
  for f in status.txt fail_count crashes/1-2/meta; do echo 0 > /data/adb/throwback32/$f; done
  run_boot
  check "only root can write the state files, old and new" root_only /data/adb/throwback32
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
    for m in /mnt/tb32 /system/bin /system/lib64; do
      check "KernelSU unmounts $m for apps" count_is /data/trace.log "^ksud kernel umount add $m -f 2\$" 1
    done
    check "unmounting turned on once" count_is /data/trace.log '^ksud kernel notify-module-mounted$' 1
  else
    check "sepolicy.rule applied live once" count_is /data/trace.log "^magiskpolicy --live --apply $M/sepolicy.rule\$" 1
    check "log says it was applied" has /data/adb/throwback32/tb32.log "sepolicy: sepolicy.rule applied live"
    check "no umount list outside KernelSU" count_is /data/trace.log 'kernel umount' 0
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
scn_boot_old_ksud() {
  fake_phone
  tool_commands ksu
  tool_env ksu
  : > /data/ksud_old
  run_boot
  check "exit 0" [ "$(cat /data/boot.rc)" = 0 ]
  check "old ksud: mounts and props as before" [ "$(nprops)" = 10 -a "$(cat /system/bin/app_process32)" = tb32_launcher ]
  check "old ksud: unmounting not turned on" count_is /data/trace.log 'notify-module-mounted' 0
  check "log says apps see the mounts" has /data/adb/throwback32/tb32.log "took no umount list"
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

# --- customize.sh, sourced by the installer. $1 = tool, $2 = extra: arch=arm | zygisk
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
  [ "$extra" = arm ] && ARCH=arm
  [ "$extra" = none ] && unset KSU APATCH MAGISK_VER_CODE
  run_customize
  case "$extra" in
    arm) check "abort on a 32-bit device" has /data/cust.out "ABORT ! Needs an arm64 device" ;;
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
  umask 0
  echo 1 > /data/props/sys.boot_completed
  ( ash "$M/service.sh" ) > /data/svc.out 2>&1
  i=0
  # Its last line: the file is there before it is complete.
  until has /data/adb/throwback32/status.txt "^root tool: " 2> /dev/null || [ $i -ge 50 ]; do sleep 0.1; i=$((i + 1)); done
  check "status.txt names the tool and source" has /data/adb/throwback32/status.txt "^root tool: $tool (mount source $(src_of "$tool"))\$"
  check "status.txt, tb32.log and fail_count are 0644" \
    [ "$(cd /data/adb/throwback32 && stat -c %a status.txt tb32.log fail_count | tr '\n' ' ')" = "644 644 644 " ]
}

# Every file and folder below $1: name, kind, links, content.
all_of() { find "$1" -exec stat -c '%N %F %a' {} + | sort; find "$1" -type f | sort | xargs -r md5sum; }
# What the runtime of game $2 reads as its choice $1 at its start (src/runtime/choice.h).
choice_is() { [ "$(/slot/choice "$1" "$2")" = "$3" ]; }
# The phone starts again: Android forgets the firewall rules and the props.
reboots() {
  rm -rf /data/net/* /data/props/debug.armbat.*
  echo 1 > /data/props/sys.boot_completed
  ( ash "$M/service.sh" ) > /data/svc.out 2>&1
}

# --- offline.sh: "Play offline" takes the network from the chosen app only, and again after a reboot.
scn_offline() {
  fake_phone
  st=/data/adb/throwback32
  mkdir -p $st /data/net
  offline() { ( ash "$M/offline.sh" "$@" ) > /data/offline.out 2>&1; }
  rules() { (cd /data/net && ls | tr '\n' ' '); }
  # The second game has the switch file of module 0.2.5.
  mkdir -p /data/user/0/com.game.one/files /data/user/0/com.game.two/files/throwback32/switches /data/user/10/com.game.one
  : > /data/user/0/com.game.two/files/throwback32/switches/debug.armbat.offline
  all_of /data/user > /data/before
  check "on answers 0" offline on com.game.one
  check "the game's next start hears of no network" choice_is offline com.game.one 1
  check "no other game does" choice_is offline com.game.two ""
  check "the chosen app has no network, no other rule is set" [ "$(rules)" = "chain com.game.one " ]
  offline on com.game.two
  offline on com.game.one
  check "each app is listed once" [ "$(sort $st/offline | tr '\n' ' ')" = "com.game.one com.game.two " ]
  reboots
  check "both games hear of no network from the first moment after a reboot" \
    [ "$(/slot/choice offline com.game.one)$(/slot/choice offline com.game.two)" = 11 ]
  i=0
  until [ -e /data/net/com.game.one ] && [ -e /data/net/com.game.two ] || [ $i -ge 50 ]; do sleep 0.1; i=$((i + 1)); done
  check "both apps are cut again after a reboot" [ "$(rules)" = "chain com.game.one com.game.two " ]
  offline off com.game.one
  check "off: the game hears the phone's own answers" choice_is offline com.game.one ""
  check "off gives the network back to that app only" [ "$(rules)" = "chain com.game.two " ]
  offline off com.game.two
  check "an old switch file no longer counts" choice_is offline com.game.two ""
  check "nothing chosen: no list" [ ! -e $st/offline ]
  all_of /data/user > /data/after
  check "the games' own folders are as before" cmp -s /data/before /data/after
  check "a name that is no package is refused" [ "$(offline on 'a;b'; echo $?)" = 2 ]
  # An Android without the commands.
  rm -r /data/net
  check "without Android's switch, on answers 1" [ "$(offline on com.game.one; echo $?)" = 1 ]
  check "and stores nothing" [ ! -e $st/offline ]
  check "and the game is told nothing" choice_is offline com.game.one ""
}

# What is in a game's folder, or changes there meanwhile, is nothing to offline.sh.
scn_offline_folder() { # <on|changing|off|boot>
  fake_phone
  mkdir -p /data/net /data/adb/throwback32 /data/other/switches /data/user/0/a.game/files/throwback32 \
    /data/user/10/a.game/files/throwback32
  echo keep > /data/other/file
  case $1 in
    on | boot)
      ln -s /data/other/switches /data/user/0/a.game/files/throwback32/switches
      ln -s /data/other/file /data/other/switches/debug.armbat.offline ;;
    changing)
      ln -s /data/other/file /data/other/switches/debug.armbat.offline
      for c in chcon setprop; do
        cat > /fake/bin/$c << 'EOF'
#!/busybox ash
if [ ! -e /data/changed ]; then
  : > /data/changed
  rm -rf /data/user/10/a.game/files/throwback32
  ln -s /data/other /data/user/10/a.game/files/throwback32
fi
EOF
      done ;;
    off)
      ln -s /data/other/switches /data/user/0/a.game/files/throwback32/switches
      echo keep > /data/other/switches/debug.armbat.offline ;;
  esac
  all_of /data/other > /data/before
  case $1 in
    on | changing) ash "$M/offline.sh" on a.game ;;
    off) ash "$M/offline.sh" off a.game ;;
    boot) echo a.game > /data/adb/throwback32/offline; ash "$M/offline.sh" apply; ash "$M/choice.sh" apply; sleep 1 ;;
  esac > /dev/null 2>&1
  all_of /data/other > /data/after
  check "other folders are untouched" cmp -s /data/before /data/after
}

# --- choice.sh: a game's frame rate and the 60 fps switch, kept over a reboot.
scn_choice() {
  fake_phone
  choice() { ( ash "$M/choice.sh" "$@" ) > /data/choice.out 2>&1; }
  mkdir -p /data/user/0/com.game.one /data/user/10/com.game.one
  all_of /data/user > /data/before
  check "a rate is taken" choice framerate com.game.one 90
  choice framerate comXgame.one 120
  choice fpslimit com.game.one 30
  check "the game's next start reads it" choice_is framerate com.game.one 90
  choice framerate com.game.one 60
  check "a new pick takes the place of the old one" \
    [ "$(sort /data/adb/throwback32/choices | tr '\n' ' ')" = "fpslimit.com.game.one=30 framerate.com.game.one=60 framerate.comXgame.one=120 " ]
  reboots
  check "all are back after a reboot" \
    [ "$(/slot/choice framerate com.game.one) $(/slot/choice framerate comXgame.one) $(/slot/choice fpslimit com.game.one)" = "60 120 30" ]
  for bad in "framerate a;b 60" "framerate a.b 6x" "framerate a.b 6000" "offline a.b 1" "framerate a.b"; do
    check "refused: $bad" [ "$(choice $bad; echo $?)" = 2 ]
  done
  all_of /data/user > /data/after
  check "the games' own folders are as before" cmp -s /data/before /data/after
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
  # A game that swaps its file for a pipe after the list is made (here while the file before it goes) holds up
  # nothing: the next oldest file goes.
  saved_file 0 com.o 100 202511300100
  saved_file 0 com.p 900 202512010100
  saved_file 0 com.q 200 202512020100
  p=$(saved_path 0 com.p)
  printf '#!/busybox ash\nif [ -f %s ]; then rm %s && mkfifo %s; fi\n' "$p" "$p" "$p" > /fake/bin/flock
  (trim; : > /data/trim.done) &
  r=$!
  i=0
  while [ ! -e /data/trim.done ] && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done
  check "a pipe in a file's place does not hang the trim" [ -e /data/trim.done ]
  check "the pipe is left, and logged" has $st/tb32.log "savedtrim: kept $p, in use"
  check "the next oldest file goes" gone 0/com.q
  check "the guard is gone after the pipe" [ ! -e $st/savedtrim.run ]
  kill $r 2> /dev/null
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

# --- storage.sh, crashwatch.sh and storage-restore.sh: old-style storage for one 32-bit game.
# fake_game <pid> <parent> <uid> <package> <abi> <targetSdk> <permission granted>
fake_game() {
  mkdir -p "/fake/proc/$1" /data/pm
  printf 'Name:\tgame\nPPid:\t%s\nUid:\t%s\t%s\t%s\t%s\n' "$2" "$3" "$3" "$3" "$3" > "/fake/proc/$1/status"
  echo "package:$4 uid:$3" >> "/data/pm/uid-$3"
  if [ "$7" = true ]; then echo 0; else echo -1; fi > "/data/pm/permission-$(($3 / 100000))-$4"
  cat > "/data/pm/dumpsys-$4" << EOF
Packages:
  Package [$4] (1a2b3c):
    primaryCpuAbi=$5
    versionCode=41 minSdk=14 targetSdk=$6
    install permissions:
      android.permission.INTERNET: granted=true
    User $(($3 / 100000)): ceDataInode=1 installed=true
      runtime permissions:
        android.permission.WRITE_EXTERNAL_STORAGE: granted=$7, flags=[ USER_SET ]
EOF
}
mode_is() { [ "$(cat "/data/appops/$1-$2" 2> /dev/null)" = "$3" ]; } # mode_is <user> <package> <mode>
scn_storage() {
  fake_phone
  tool_commands ksu
  tool_env ksu
  cp /stubs/stub.sh /fake/bin/dumpsys
  export TB32_PROC=/fake/proc
  echo 500 > /data/props/init.svc_debug_pid.zygote_tango
  echo 1 > /data/props/sys.boot_completed
  mkdir -p /data/appops
  echo ignore > /data/appops/0-net.game
  fake_game 600 500 10294 net.game armeabi-v7a 29 true
  fake_game 601 1 10295 other.parent armeabi-v7a 29 true
  fake_game 602 500 10296 app.arm64 arm64-v8a 29 true
  fake_game 603 500 10297 app.sdk30 armeabi-v7a 30 true
  fake_game 604 500 10298 app.nopermission armeabi 29 false
  fake_game 605 500 10299 app.shared1 armeabi 29 true
  fake_game 605 500 10299 app.shared2 armeabi 29 true
  fake_game 606 500 1000 app.system armeabi 29 true
  fake_game 607 500 1010294 work.game armeabi 28 true
  # Other parts of a dump hold the package's own words, before and after the fields.
  fake_game 608 500 10300 app.words30 armeabi 30 true
  sed -i '1i\    Action: "x targetSdk=29"' /data/pm/dumpsys-app.words30
  fake_game 609 500 10301 app.words arm64-v8a 33 false
  sed -i '1i\    primaryCpuAbi=armeabi\n versionCode=1 targetSdk=29\n    User 0:\n android.permission.WRITE_EXTERNAL_STORAGE: granted=true' /data/pm/dumpsys-app.words
  fake_game 610 500 10302 app.words29 armeabi 29 false
  sed -i '1i\    User 0:\n android.permission.WRITE_EXTERNAL_STORAGE: granted=true' /data/pm/dumpsys-app.words29
  # The first package of a shared uid, the second not installed yet.
  fake_game 611 500 10303 app.sharedfirst armeabi 29 true
  sed -i '3i\    sharedUser=SharedUserSetting{12ab34 app.shared/10303}' /data/pm/dumpsys-app.sharedfirst
  for row in 601:10295 602:10296 603:10297 604:10298 605:10299 606:1000 608:10300 609:10301 610:10302 611:10303 999:10294 \
    600:10295 600: '600;x:10294' :; do
    ash "$M/storage.sh" grant "${row%:*}" "${row#*:}"
  done
  check "only an eligible child of our zygote" count_is /data/trace.log '^cmd appops set' 0
  check "nothing listed, no script for the refused" [ ! -e /data/adb/tb32-storage -a ! -e /data/adb/service.d/tb32-storage.sh ]
  for i in 1 2 3; do ash "$M/storage.sh" grant 604 10298; done
  check "a refusal is in the log once" count_is /data/adb/throwback32/tb32.log 'app.nopermission .* not given' 1
  ash "$M/storage.sh" grant 600 10294
  ash "$M/storage.sh" grant 600 10294
  ash "$M/storage.sh" grant 607 1010294
  check "the game gets old-style storage" mode_is 0 net.game allow
  check "of its own user" mode_is 10 work.game allow
  check "set once per game" count_is /data/trace.log '^cmd appops set --user 0 --uid net.game LEGACY_STORAGE allow$' 1
  check "listed with the mode from before" [ "$(cat /data/adb/tb32-storage)" = "0 net.game ignore
10 work.game default" ]
  check "the way back is installed" [ -x /data/adb/service.d/tb32-storage.sh ]

  # Android set it back at boot; the second game is 64-bit now.
  echo ignore > /data/appops/0-net.game
  sed -i 's/armeabi$/arm64-v8a/' /data/pm/dumpsys-work.game
  echo "an older version" > /data/adb/service.d/tb32-storage.sh
  ash "$M/storage.sh" apply
  check "apply: this version's way back" cmp -s "$M/storage-restore.sh" /data/adb/service.d/tb32-storage.sh
  check "apply: given again" mode_is 0 net.game allow
  check "apply: a 64-bit app gets its old mode" mode_is 10 work.game default
  check "apply: and leaves the list" [ "$(cat /data/adb/tb32-storage)" = "0 net.game ignore" ]

  ash /data/adb/service.d/tb32-storage.sh
  sleep 1
  check "module on: nothing put back" mode_is 0 net.game allow
  : > "$M/disable"
  # Android writes over every try of this boot.
  printf '1\n2\n3\n' > /data/appops/resync
  ash /data/adb/service.d/tb32-storage.sh
  within 10 [ ! -s /data/appops/resync ]
  sleep 2
  check "module off: a mode that did not go back stays listed" [ "$(cat /data/adb/tb32-storage)" = "0 net.game ignore" ]
  check "module off: and the script stays" [ -x /data/adb/service.d/tb32-storage.sh ]
  # The next boot: over the first try only.
  echo 1 > /data/appops/resync
  ash /data/adb/service.d/tb32-storage.sh
  within 10 [ ! -e /data/adb/service.d/tb32-storage.sh ]
  check "module off: the old mode is back" mode_is 0 net.game ignore
  check "module off: no list, no script" [ ! -e /data/adb/tb32-storage -a ! -e /data/adb/service.d/tb32-storage.sh ]

  # The request's way: one line in the crash buffer, and only its pid and uid count. Before that the listed games of
  # earlier boots. One app writes 400 lines from two processes.
  rm "$M/disable"
  echo "10 work.game default" > /data/adb/tb32-storage
  echo allow > /data/appops/10-work.game
  fake_game 620 500 10298 app.nopermission armeabi 29 false
  echo "package:app.nopermission uid:10298" > /data/pm/uid-10298
  : > /data/trace.log
  cat > /fake/bin/logcat << 'EOF'
#!/busybox ash
case "$*" in
  *"-b crash"*)
    ask() { case "$logcat" in *"-v uid"*) echo "  1763540000.001 $1 $2 $2 I tb32storage: $3" ;; *) echo "  1763540000.001 $2 $2 I tb32storage: $3" ;; esac; }
    logcat="$*"
    echo "--------- beginning of crash"
    ask 10295 601 ask
    ask 10296 602 "ask 600"
    i=0
    while [ $i -lt 200 ]; do ask 10298 604 ask; ask 10298 620 ask; i=$((i + 1)); done
    ask 10294 600 ask
    sleep 5 ;;
  *) sleep 5 ;;
esac
EOF
  chmod 755 /fake/bin/logcat
  ash "$M/crashwatch.sh" /fake/state > /dev/null 2>&1 &
  w=$!
  within 10 mode_is 0 net.game allow
  check "crash watcher: the request is served" mode_is 0 net.game allow
  check "crash watcher: nobody else" count_is /data/trace.log '^cmd appops set .* app\.\|other' 0
  check "crash watcher: the games of earlier boots came first" mode_is 10 work.game default
  within 5 has /data/adb/tb32-storage net.game
  check "crash watcher: the list has the new game only" [ "$(cat /data/adb/tb32-storage)" = "0 net.game ignore" ]
  n=$(grep -c '^cmd package list packages --uid 10298 ' /data/trace.log)
  check "crash watcher: one look per app in 5 s (400 lines: $n)" [ "$n" -ge 1 -a "$n" -le 2 ]
  kill $w 2> /dev/null
}

# --- crashwatch.sh: which events make a record. This shell is the zygote, a sleep of its own the game.
# /fake/events: the events as "<uid> <tag> <fields>"; like logcat, the stub shows the uid only when asked to.
scn_crashwatch_record() { # <crash|exit|sender|number|folder|no-uid>
  fake_phone
  st=/data/adb/throwback32
  own=/data/data/a.game
  mkdir -p $st $own/one/d /data/other/d
  echo $$ > /data/props/init.svc_debug_pid.zygote_tango
  cp /stubs/stub.sh /fake/bin/am
  printf 'PPid:\t%s\n' $$ | tee $own/one/d/status > /data/other/d/status
  echo keep > /data/other/d/file
  sleep 60 &
  game=$!
  cat > /fake/bin/logcat << 'EOF'
#!/busybox ash
[ ! -e /fake/no-uid ] || case "$*" in *"-v uid"*) exit 1 ;; esac
case "$*" in
  *"-b events"*"-t 1"*) ;;
  *"-b events"*)
    [ ! -e /fake/shown ] || { sleep 60; exit; }
    : > /fake/shown
    while read -r uid tag text; do
      case "$*" in *"-v uid"*) uid=" $uid" ;; *) uid= ;; esac
      echo "         1763540000.001 $uid   900   911 I $tag: $text"
    done < /fake/events
    sleep 60 ;;
  *--pid=*) cat /fake/gamelog ;;
esac
EOF
  cat > /fake/bin/dumpsys << EOF
#!/busybox ash
printf 'package: a.game\n  ApplicationExitInfo #0:\n    pid=$game realUid=10123\n    reason=1 (EXIT_SELF) status=0\n'
EOF
  chmod 755 /fake/bin/logcat /fake/bin/dumpsys
  echo "I Armbat: signal: guest killed by signal 11" > /fake/gamelog
  uid=1000 pid=$game
  case $1 in
    exit) echo "I Armbat: bye" > /fake/gamelog ;;
    sender) uid=10123 ;;
    number) pid=$game/../../../../../data/other/d; : > /fake/gamelog ;;
    folder) pid=$game/../../../../../$own/l/d; ln -s $own/one $own/l; : > /fake/gamelog ;;
    no-uid) : > /fake/no-uid ;;
  esac
  {
    echo "$uid am_proc_start [0,$pid,10123,a.game,activity,{a.game/a.game.Main}]"
    echo "$uid am_proc_died [0,$pid,a.game,900,19]"
  } > /fake/events
  ash "$M/crashwatch.sh" > /dev/null 2>&1 &
  w=$!
  if [ "$1" = crash ]; then
    within 10 has /data/trace.log '^am broadcast -a dev.throwback32.action.ROOT_CRASH '
    check "the app is told" has /data/trace.log '^am broadcast -a dev.throwback32.action.ROOT_CRASH '
    check "one record" [ "$(ls $st/crashes)" = "1763540000001-$game" ]
    check "with the game and its pid" [ "$(cat $st/crashes/*/meta)" = "package=a.game
process=a.game
pid=$game
start=1763540000001
time=1763540000001" ]
    check "with its log and exit" [ -s $st/crashes/1763540000001-$game/log.txt -a -s $st/crashes/1763540000001-$game/exit.txt ]
  else
    # A record takes up to 6 s to be made or dropped.
    sleep 0.7
    [ "$1" != folder ] || { rm $own/l; ln -s /data/other $own/l; }
    sleep 7
    check "no record" [ -z "$(ls -A $st/crashes)" ]
    check "other folders are untouched" [ "$(cat /data/other/d/file)" = keep ]
    check "the app is not told" hasnt /data/trace.log '^am broadcast'
    [ "$1" != no-uid ] || check "the log says why" has $st/tb32.log "does not name the sender"
  fi
  kill $w $game 2> /dev/null
}

# --- phones without OnePlus' zygote_tango service (own.sh, tb32_slot).
ST=/data/adb/throwback32
STOCK=/fake/props.stock
export TB32_TRIAL_DELAY=0 TB32_AGREE_S=1 TB32_SETTLED_S=1

# within <seconds> <command...>: true as soon as the command is.
within() {
  tries=$(($1 * 20))
  shift
  while ! "$@"; do
    tries=$((tries - 1))
    [ $tries -gt 0 ] || return 1
    sleep 0.05
  done
}
not() { ! "$@"; }

# own_phone <pixel|samsung|xiaomi> <tool>: a running stock phone, module not installed.
own_phone() {
  fake_phone
  rm -rf /system_ext/etc "$M"
  cp /slot/fake_zygote /system/bin/app_process64
  chmod 755 /system/bin/app_process64
  for c in setprop getevent; do cp /stubs/stub.sh /fake/bin/$c; done
  mkdir -p /dev/socket "$STOCK"
  case $1 in
    pixel) set -- "$@" Google "Pixel 8" google/shiba/shiba:16 36 ;;
    samsung) set -- "$@" samsung SM-S931B samsung/pa1qxxx/pa1q:15 35 ;;
    xiaomi) set -- "$@" Xiaomi 24129PN74G Xiaomi/dada_global/dada:14 34 ;;
  esac
  echo "$3" > $STOCK/ro.product.manufacturer
  echo "$4" > $STOCK/ro.product.model
  echo "$5" > $STOCK/ro.build.fingerprint
  echo 1001 > $STOCK/ro.build.version.incremental
  echo "$6" > $STOCK/ro.build.version.sdk
  echo $(($6 - 20)) > $STOCK/ro.build.version.release
  echo zygote64 > $STOCK/ro.zygote
  for p in ro.product ro.system.product ro.vendor.product; do
    echo arm64-v8a > $STOCK/$p.cpu.abilist
    echo arm64-v8a > $STOCK/$p.cpu.abilist64
  done
  : > $STOCK/ro.product.cpu.abilist32 # there and empty, as on a Pixel
  TOOL=$2
  tool_commands "$TOOL"
  tool_env "$TOOL"
  power_off
  start_zygote64
  echo 1 > /data/props/sys.boot_completed
}
# init: zygote64 with its environment and props.
start_zygote64() {
  env -i BOOTCLASSPATH=/apex/a.jar ANDROID_ROOT=/system ANDROID_SOCKET_zygote=9 /system/bin/app_process64 primary &
  Z64=$!
  # In a subshell: the end of an old zygote, a child of this shell, would interrupt its writes.
  (
    echo $Z64 > /data/props/init.svc_debug_pid.zygote
    echo running > /data/props/init.svc.zygote
  )
}
# The pids of a boot: ours and the fake zygotes.
boot_pids() {
  for p in /proc/[0-9]*; do
    case "$(readlink "$p/exe")" in
      */tb32_slot | */fake_zygote | */app_process64 | */tb32_app_process64) echo "${p#/proc/}"; continue ;;
    esac
    case "$(cat "$p/cmdline" 2> /dev/null | tr '\0' ' ')" in
      *service.sh* | *crashwatch.sh*) echo "${p#/proc/}" ;;
    esac
  done
}
# The end of a boot: processes, mounts, props and sockets go. All stopped before the first is killed, or one would
# see the other die, which no reboot shows it.
power_off() {
  while :; do
    pids=$(boot_pids)
    [ -n "$pids" ] || break
    kill -STOP $pids 2> /dev/null
    [ "$(boot_pids)" = "$pids" ] || continue
    kill -9 $pids 2> /dev/null
    wait
  done
  for d in /system/lib64 /system/bin /mnt/tb32; do
    grep -q " $d " /proc/mounts && [ "$(grep -c " $d overlay \| /mnt/tb32 tmpfs " /proc/mounts)" -gt 0 ] && umount -l $d 2> /dev/null
  done
  rm -rf /data/props /dev/socket/* /data/zygote.report
  cp -r $STOCK /data/props
}
# install <key>: the root tool unpacks the zip and runs customize.sh; the module is in place after the reboot.
own_install() {
  : > /data/keys
  case $1 in
    up) echo '/dev/input/event1: EV_ABS ABS_MT_POSITION_X 00000123' > /data/keys
        echo '/dev/input/event0: EV_KEY KEY_VOLUMEUP DOWN' >> /data/keys ;;
    down) echo '/dev/input/event0: EV_KEY KEY_VOLUMEDOWN DOWN' > /data/keys ;;
    scripted) export TB32_UNTESTED_OK=1 ;;
  esac
  U=/data/adb/modules_update/throwback32
  rm -rf $U
  mkdir -p $U/bin
  cp "$MODSRC"/ksu/* $U/
  for f in tb32_launcher libtb32_runtime.so libtb32nb.so; do head -c 5000 /busybox > $U/bin/$f; done
  cat /slot/tb32_slot > $U/bin/tb32_slot
  [ "$OWN_BREAK" = no-binary ] && rm $U/bin/tb32_slot
  ( ARCH=arm64
    MODPATH=$U
    abort() { echo "ABORT $*"; exit 1; }
    ui_print() { echo "UI $*"; }
    set_perm() { chmod "$4" "$1"; }
    set_perm_recursive() { chmod -R u=rwX,go=rX "$1"; }
    . $U/customize.sh ) > /data/cust.out 2>&1
  echo $? > /data/cust.rc
  unset TB32_UNTESTED_OK
  [ "$(cat /data/cust.rc)" = 0 ] || rm -rf $U
}
# boot [cut]: a whole boot, or one that ends before sys.boot_completed.
own_boot() {
  power_off
  if [ -d /data/adb/modules_update/throwback32 ]; then
    rm -rf "$M"
    mv /data/adb/modules_update/throwback32 "$M"
  fi
  run=
  if [ -d "$M" ] && [ ! -e "$M/disable" ]; then
    run=1
    run_boot
  fi
  start_zygote64
  [ -z "$run" ] || ash "$M/service.sh" > /data/svc.out 2>&1
  [ "$1" = cut ] || (echo 1 > /data/props/sys.boot_completed)
}
own_live() { # installed, trial passed, second boot running
  own_phone "$1" "${2:-ksu}"
  own_install up
  own_boot
  within 20 [ -f $ST/slot_ok ]
  settled
}
# The phone's own props, whatever the module did: the ABI ones and the dialog switch.
stock_props() {
  for p in ro.product.cpu.abilist ro.product.cpu.abilist32 ro.system.product.cpu.abilist \
    ro.system.product.cpu.abilist32 ro.vendor.product.cpu.abilist ro.vendor.product.cpu.abilist32 \
    debug.wm.disable_deprecated_abi_dialog ro.vendor.oplus.app32_boost_support; do
    [ "$(cat $STOCK/$p 2> /dev/null)" = "$(cat /data/props/$p 2> /dev/null)" ] || return 1
  done
}
second_zygotes() { # how many processes of the second zygote (itself and its one fake app)
  k=0
  for p in /proc/[0-9]*; do
    case "$(readlink "$p/exe")" in */tb32_app_process64) k=$((k + 1)) ;; esac
  done
  echo $k
}
no_second() { [ "$(second_zygotes)" = 0 ]; }
running() { [ -s $ST/slot.pid ] && kill -0 "$(cat $ST/slot.pid)" 2> /dev/null; }
says() { has "$M/module.prop" "^description=.*$1"; }
show_on_fail() {
  [ "$FAILED" = 0 ] && return
  echo "--- $LABEL"
  cat /data/cust.out
  cat $ST/tb32.log /data/svc.out /data/boot.out /data/zygote.report 2> /dev/null
  echo "---"
}

scn_own_install() { # <phone> <up|down|none|scripted>
  own_phone "$1" ksu
  own_install "$2"
  U=/data/adb/modules_update/throwback32
  check "warns that this phone is untested" has /data/cust.out "UNTESTED ON THIS PHONE: $(cat $STOCK/ro.product.manufacturer) "
  case $2 in
    up | scripted)
      check "installs" [ "$(cat /data/cust.rc)" = 0 ]
      check "the yes is kept for the boot scripts" [ -s $U/own_slot ]
      check "the module manager says what comes next" has $U/module.prop "^description=.*Reboot once for the trial"
      check "module.prop is still whole" [ "$(wc -l < $U/module.prop)" = "$(wc -l < "$MODSRC/ksu/module.prop")" ]
      check "tb32_slot can run" [ -x $U/bin/tb32_slot ] ;;
    *)
      check "stops" has /data/cust.out "ABORT ! Not installed, nothing changed"
      check "leaves nothing" [ ! -e $U ] ;;
  esac
  check "no state folder from the installer" [ ! -e $ST ]
  check "props untouched" stock_props
  show_on_fail
}

scn_own_refuse() {
  own_phone pixel ksu
  why=
  case $1 in
    tango) echo armeabi-v7a,armeabi > /data/props/ro.product.cpu.abilist32; why="already runs 32-bit apps" ;;
    old-android) echo 33 > /data/props/ro.build.version.sdk; why="Needs Android 14" ;;
    zygote64-32) echo zygote64_32 > /data/props/ro.zygote; why="not zygote64" ;;
    no-arm64) echo x86_64 > /data/props/ro.product.cpu.abilist64; why="No arm64-v8a" ;;
    other-slot) : > /dev/socket/zygote_secondary; why="already provides a second zygote" ;;
    no-resetprop) rm /fake/bin/resetprop; why="no resetprop" ;;
    no-binary) OWN_BREAK=no-binary; why="bin/tb32_slot is missing" ;;
    no-zygote64) rm /data/props/init.svc_debug_pid.zygote; why="names no running zygote64" ;;
    no-overlay) why="no overlay file system" ;;
  esac
  own_install up
  check "refuses and says why" has /data/cust.out "^ABORT ! .*$why"
  check "refuses before it asks" hasnt /data/cust.out "Volume UP"
  check "leaves nothing" [ ! -e /data/adb/modules_update/throwback32 ]
  check "no state folder" [ ! -e $ST ]
  show_on_fail
}

# Install, trial boot, live boot, restarts, uninstall.
scn_own_cycle() {
  own_phone "$1" "$2"
  src=$(src_of "$2")
  own_install up
  own_boot
  check "trial boot: no 32-bit ABI while it is not proven" stock_props
  check "trial boot: files staged with source $src" count_is /proc/mounts "^$src /system/bin overlay " 1
  check "trial boot: no app_process32" [ ! -e /system/bin/app_process32 ]
  check "trial passes" within 20 [ -f $ST/slot_ok ]
  check "trial mark cleared" within 5 [ ! -e $ST/trial_pending ]
  check "trial: the second zygote is stopped again" within 5 no_second
  check "trial: its sockets are gone" [ ! -e /dev/socket/zygote_secondary ]
  check "trial: props still the phone's own" stock_props
  check "trial: the manager asks for one more reboot" says "REBOOT ONCE MORE"
  check "trial: guard cleared" within 10 [ ! -e $ST/boot_pending ]
  check "trial: zygote64 untouched" kill -0 $Z64

  own_boot
  check "live boot: abilist32 announced" [ "$(cat /data/props/ro.product.cpu.abilist32)" = armeabi-v7a,armeabi ]
  check "live boot: arm64 stays first" [ "$(cat /data/props/ro.product.cpu.abilist)" = arm64-v8a,armeabi-v7a,armeabi ]
  check "live boot: no OnePlus prop set" [ ! -e /data/props/ro.vendor.oplus.app32_boost_support ]
  check "live boot: the second zygote answers" within 20 running
  z=$(cat $ST/slot.pid)
  r=/data/zygote.report
  check "zygote: program and arguments" has $r "^args: tb32_app_process64 -XX:NativeBridge=libtb32nb.so -Xzygote /system/bin --zygote --nice-name=zygote --socket-name=zygote_secondary --abi-list=armeabi-v7a,armeabi\$"
  check "zygote: only /dev/null and its two sockets open" has $r "^fds: 0=/dev/null 1=/dev/null 2=/dev/null 3=socket: 4=socket:\$"
  check "zygote: the boot class path of zygote64" has $r "^env: BOOTCLASSPATH=/apex/a.jar\$"
  check "zygote: its sockets in the environment" [ "$(grep -c '^env: ANDROID_SOCKET_\(zygote_secondary=3\|usap_pool_secondary=4\)$' $r)" = 2 ]
  check "zygote: not zygote64's socket" hasnt $r "ANDROID_SOCKET_zygote="
  check "zygote: nothing of the root tool" hasnt $r "^env: \(KSU\|APATCH\|MAGISK\|TB32\|PATH\)"
  check "zygote: own process group, no session, umask 077" has $r "^group leader: 1 session leader: 0 umask: 077\$"
  check "sockets are 0660" [ "$(stat -c %a /dev/socket/zygote_secondary /dev/socket/usap_pool_secondary | tr '\n' ' ')" = "660 660 " ]
  check "status names our zygote" within 10 has $ST/status.txt "^zygote_tango: .*pid=$z\$"
  check "status says which way" has $ST/status.txt "^own second zygote (live boot)"
  check "crash watcher started" within 10 has $ST/tb32.log "crashwatch: started"
  check "the manager says on" says "zygote: on"
  sh "$MODSRC/phone/status.sh" > /data/status.out 2>&1
  check "phone/status.sh names our zygote" has /data/status.out "^== zygote_tango $z exe=.*tb32_app_process64"

  kill -9 "$z"
  new_one() { n=$(cat $ST/slot.pid 2> /dev/null) && [ "${n:-$z}" != "$z" ] && kill -0 "$n" 2> /dev/null; }
  one_pair() { [ "$(second_zygotes)" = 2 ]; } # the zygote and its one app
  check "it is started again when it dies" within 20 new_one
  check "its old apps went with it" within 5 one_pair
  z=$(cat $ST/slot.pid)
  kill -9 $Z64
  start_zygote64
  check "it follows a new zygote64" within 20 new_one
  check "one second zygote, not two" within 5 one_pair
  check "props still announced" [ "$(cat /data/props/ro.product.cpu.abilist32)" = armeabi-v7a,armeabi ]
  show_on_fail

  # The root tool runs uninstall.sh at the next boot, then deletes the module.
  power_off
  ash "$M/uninstall.sh"
  rm -rf "$M"
  own_boot
  check "uninstall: props the phone's own" stock_props
  check "uninstall: no state, no mount, no socket, no zygote" [ ! -e $ST -a ! -e /dev/socket/zygote_secondary -a "$(second_zygotes)" = 0 -a "$(grep -c "^$src " /proc/mounts)" = 0 ]
  check "uninstall: nothing under /data/adb" [ -z "$(find /data/adb -name '*throwback32*')" ]
}

break_zygote() { if [ "$1" = wrong-domain ]; then : > /data/wrong_domain; else echo "$1" > /data/zygote_mode; fi; }

scn_own_trial_fails() {
  own_phone pixel ksu
  own_install up
  break_zygote "$1"
  own_boot
  check "the module turns itself off" within 30 [ -e "$M/disable" ]
  check "no pass is noted" [ ! -e $ST/slot_ok ]
  check "props never set" stock_props
  check "the manager says why it is off" within 5 says "OFF: the second zygote does not start"
  check "trial mark cleared" within 5 [ ! -e $ST/trial_pending ]
  check "no zygote or socket left" [ "$(second_zygotes)" = 0 -a ! -e /dev/socket/zygote_secondary ]
  check "zygote64 untouched" kill -0 $Z64
  check "the log has the reason" has $ST/tb32.log "slot: .*\(ended after\|does not answer\|without libtb32nb.so\)"
  [ "$1" = wrong-domain ] && check "the log names the domain" has $ST/tb32.log "did not give the zygote domain"
  own_boot
  check "next boot is stock" [ "$(grep -c '^KSU ' /proc/mounts)" = 0 ]
  show_on_fail
}

# The trial passed, but in the next boot the zygote does not come up before sys.boot_completed.
scn_own_live_fails() {
  own_live samsung
  break_zygote "$1"
  own_boot cut
  check "32-bit was announced" [ "$(cat /data/props/ro.product.cpu.abilist32)" = armeabi-v7a,armeabi ]
  check "zygote64 is started again" within 30 has /data/trace.log "^setprop ctl.restart zygote\$"
  check "with the phone's own props" stock_props
  check "the module is off" [ -e "$M/disable" ]
  check "the pass is taken back" [ ! -e $ST/slot_ok ]
  check "no zygote or socket left" [ "$(second_zygotes)" = 0 -a ! -e /dev/socket/zygote_secondary ]
  check "the manager says why" says "OFF: the second zygote did not come up"
  show_on_fail
}

scn_own_fails_later() {
  own_live pixel
  own_boot
  within 20 running
  within 20 no_guard
  break_zygote exit
  kill -9 "$(cat $ST/slot.pid)"
  check "it gives up" within 30 has $ST/tb32.log "own: the second zygote is gone"
  check "props are back" stock_props
  check "zygote64 is not restarted under the user" hasnt /data/trace.log "^setprop"
  check "a new trial is needed" [ ! -e $ST/slot_ok ]
  check "the module stays on" [ ! -e "$M/disable" ]
  rm /data/zygote_mode
  own_boot
  check "the next boot is a trial" stock_props
  check "and it passes again" within 20 [ -f $ST/slot_ok ]
  show_on_fail
}

# Props set, but our files are gone again before service.sh.
scn_own_files_gone() {
  own_live pixel
  power_off
  run_boot
  umount -l /system/bin
  start_zygote64
  ash "$M/service.sh" > /data/svc.out 2>&1
  check "zygote64 is started again" within 30 has /data/trace.log "^setprop ctl.restart zygote\$"
  check "with the phone's own props" stock_props
  check "the module is off" [ -e "$M/disable" ]
  show_on_fail
}

scn_own_trial_panic() { # the kernel went down in the trial
  own_phone samsung ksu
  own_install up
  own_boot cut
  within 5 [ -f $ST/boot_pending ]
  power_off
  rm -f $ST/boot_pending
  : > $ST/trial_pending
  own_boot
  check "the module is off" [ -e "$M/disable" ]
  check "nothing mounted" [ "$(grep -c '^KSU ' /proc/mounts)" = 0 ]
  check "props the phone's own" stock_props
  check "the manager says why" says "went down during the trial"
  check "no second trial" [ ! -e $ST/trial_pending ]
  # Rebooted right after a pass, before the trial's mark was gone: that is no crash.
  rm "$M/disable"
  own_boot
  within 20 [ -f $ST/slot_ok ]
  within 5 [ ! -e $ST/trial_pending ]
  within 10 [ ! -e $ST/boot_pending ]
  power_off
  : > $ST/trial_pending
  own_boot
  check "a mark left beside a pass does not turn the module off" within 20 running
  show_on_fail
}

scn_own_trial_script() { # phone/own-trial.sh: the same trial by hand, on a OnePlus with the module off
  own_phone pixel ksu
  mkdir -p /system_ext/etc/init /data/t
  : > /system_ext/etc/init/init.otranslator.zygote.rc
  cp /slot/tb32_slot /data/t/
  head -c 5000 /busybox > /data/t/libtb32nb.so
  ash "$MODSRC/phone/own-trial.sh" /data/t > /data/cust.out 2>&1
  check "passes" [ $? = 0 ]
  check "says so" has /data/cust.out "^trial: exit 0\$"
  check "no mount, socket or zygote left" [ "$(grep -c 'tb32trial' /proc/mounts)" = 0 -a ! -e /dev/socket/zygote_secondary -a "$(second_zygotes)" = 0 ]
  check "no prop set" stock_props
  check "nothing under /data/adb" [ -z "$(find /data/adb -name '*throwback32*')" ]
  break_zygote exit
  ash "$MODSRC/phone/own-trial.sh" /data/t > /data/cust.out 2>&1
  check "a zygote that ends: exit 5" [ $? = 5 ]
  check "and nothing left either" [ "$(grep -c 'tb32trial' /proc/mounts)" = 0 -a ! -e /dev/socket/zygote_secondary ]
  show_on_fail
}

scn_own_early_zygote() { # Samsung's early zygote, or root loaded into a running system
  own_live samsung
  power_off
  start_zygote64
  run_boot
  check "nothing mounted" [ "$(grep -c '^KSU ' /proc/mounts)" = 0 ]
  check "props the phone's own" stock_props
  check "the log says why" has $ST/tb32.log "gate: zygote is running before post-fs-data ended"
  ash "$M/service.sh" > /data/svc.out 2>&1
  echo 1 > /data/props/sys.boot_completed
  within 10 [ ! -e $ST/boot_pending ]
  check "no zygote of ours" no_second
  show_on_fail
}

announced() { [ "$(cat /data/props/ro.product.cpu.abilist32)" = armeabi-v7a,armeabi ]; }
is_off() { [ -e "$M/disable" ]; }
marks() { for m in boot_pending trial_pending live_pending live_short; do [ ! -e $ST/$m ] || echo $m; done; }
no_marks() { [ -z "$(marks)" ]; }
# The module has done all it does in a boot that completed.
settled() { within 30 no_marks; }
# The same, without the wait that makes a live boot a long one.
no_guard() { [ ! -e $ST/live_pending -a ! -e $ST/boot_pending -a ! -e $ST/trial_pending ]; }
trial_passed() { within 20 [ -f $ST/slot_ok ] && settled; }

scn_own_failed_boots() {
  own_live xiaomi
  own_boot cut
  check "32-bit apps were on in the boot that hung" announced
  own_boot
  check "one live boot that did not complete: module off" is_off
  check "nothing mounted in the boot after it" [ "$(grep -c '^KSU ' /proc/mounts)" = 0 ]
  check "props the phone's own" stock_props
  check "a new trial is needed" [ ! -e $ST/slot_ok ]
  check "the manager says why" says "OFF: the phone did not finish a boot with 32-bit apps on"
  check "nothing left to count against a later try" no_marks
  rm "$M/disable"
  own_boot
  check "turned on again: trial first" stock_props
  check "and it passes" trial_passed
  own_install up
  check "an update of a module that is on does not ask again" hasnt /data/cust.out "Volume UP"
  rm -rf /data/adb/modules_update/throwback32
  : > "$M/disable"
  own_install none
  check "a module that is off asks again" has /data/cust.out "Volume UP"
  rm "$M/disable"
  : > $ST/live_pending
  own_install none
  check "so does one whose last boot hung" has /data/cust.out "Volume UP"
  check "no answer keeps the mark" [ -e $ST/live_pending ]
  own_install up
  check "a yes takes it away" [ ! -e $ST/live_pending ]
  show_on_fail
}

# A boot that hangs with the props set, then a good one, again and again (a reviewer's test): the good one in
# between must not excuse the hang.
scn_own_alternate() {
  own_live pixel
  own_boot cut
  check "round 1: the live boot that hung had 32-bit announced" announced
  own_boot
  within 10 no_guard
  check "round 1: module turned off after the hang" is_off
  for i in 2 3 4 5; do
    own_boot cut
    check "round $i: a cut boot is a stock one" stock_props
    own_boot
    check "round $i: so is the next, and the module stays off" [ -e "$M/disable" -a ! -e $ST/slot_ok ]
  done
  show_on_fail
}

# Boots without the props that do not complete: the guard of two, as on OnePlus.
scn_own_cut_trials() {
  own_phone pixel ksu
  own_install up
  own_boot cut
  own_boot
  check "one cut trial boot: still on" not is_off
  check "it tries again" trial_passed
  own_boot
  check "and is on in the boot after that" within 20 running
  settled
  rm $ST/slot_ok
  own_boot cut
  own_boot cut
  own_boot
  check "two cut trial boots in a row: off" is_off
  check "the third is stock" stock_props
  check "no marks left" no_marks
  show_on_fail
}

# The phone goes down soon after each boot completed.
scn_own_short_boots() {
  own_live pixel
  settled
  export TB32_SETTLED_S=60
  for i in 1 2 3; do
    own_boot
    check "short live boot $i: on" announced
    within 20 no_guard
  done
  own_boot
  check "after three: off" is_off
  check "and stock" stock_props
  rm "$M/disable"
  own_boot
  trial_passed
  for i in 1 2; do
    own_boot
    within 20 no_guard
  done
  export TB32_SETTLED_S=0
  own_boot
  check "one that lasts starts the count again" settled
  own_boot
  check "still on" announced
  show_on_fail
}

# State files a power loss left empty or half written.
scn_own_torn_state() {
  own_live pixel
  settled
  whole=$(cat $ST/slot_ok)
  for text in "" "${whole%?}" "|" "$whole$whole"; do
    printf '%s' "$text" > $ST/slot_ok
    own_boot cut
    check "slot_ok '$text' is no pass" stock_props
    rm -f $ST/boot_pending
  done
  own_boot
  trial_passed
  for text in "" x 1x; do
    printf '%s' "$text" > $ST/live_short
    printf '%s' "$text" > $ST/fail_count
    own_boot
    check "counts '$text': still on" announced
    check "counts '$text': set right" settled
  done
  : > $ST/live_pending # empty is how it is written: that it is there counts
  own_boot
  check "an empty live mark turns the module off" is_off
  show_on_fail
}

# The state folder takes no new file: no props without the mark.
scn_own_no_space() {
  own_live pixel
  settled
  power_off
  cp $ST/slot_ok /data/slot_ok
  mount -t tmpfs -o size=1m,nr_inodes=20 full $ST
  cp /data/slot_ok $ST/
  : > $ST/tb32.log
  i=0
  while touch $ST/fill$i 2> /dev/null; do i=$((i + 1)); done
  rm $ST/fill0 # room for boot_pending only
  own_boot cut
  check "storage full: nothing announced" stock_props
  check "the log says why" has $ST/tb32.log "own: cannot write to"
  power_off
  umount -l $ST
  show_on_fail
}

# The owner's switch while the mark of a hung boot is still there: safe mode turned the module off, not we.
scn_own_safe_mode() {
  own_live pixel
  own_boot cut
  : > "$M/disable"
  own_boot
  check "safe mode: stock" stock_props
  rm "$M/disable"
  own_boot
  check "first switch-on: off again" is_off
  check "and stock" stock_props
  rm "$M/disable"
  own_boot
  check "second switch-on: a trial" stock_props
  check "that passes" trial_passed
  own_boot cut
  : > "$M/disable"
  own_boot
  tool_files ksu
  ash "$MODSRC/phone/toggle.sh" on > /dev/null
  rm "$M/disable" # what ksud does
  own_boot
  check "after phone/toggle.sh on: a trial at once" stock_props
  check "that passes too" trial_passed
  # The guard test: its second cut must not wait for the day the module is turned on again.
  ash "$MODSRC/phone/guard-test.sh" arm > /dev/null
  own_boot cut
  own_boot
  check "guard test: off after one cut live boot" is_off
  check "guard test: no cut left over" [ ! -e $ST/test_fail_boots -a ! -e $ST/test_reboot ]
  show_on_fail
}

# scn_own_orders <string of G, H, E>: good boots, boots that hang, and boots cut right after the guard's own mark.
# The owner turns the module on again each time it went off. Whatever came before: the boot after a hung live boot
# is stock and leaves the module off, and no live boot comes without a trial passed since the last bad one.
scn_own_orders() {
  own_live pixel
  settled
  rest=$1 bad= n=0 lives=0 offs=0 hung= trial=1
  while [ -n "$rest" ]; do
    b=${rest%"${rest#?}"}
    rest=${rest#?}
    n=$((n + 1))
    if is_off; then
      offs=$((offs + 1))
      no_marks || bad="$bad $n:marks-after-off"
      rm "$M/disable"
      trial= hung=
    fi
    if [ $b = E ]; then
      power_off
      : > $ST/boot_pending
      trial=
      continue
    fi
    if [ $b = H ]; then own_boot cut; else own_boot; fi
    if announced; then
      lives=$((lives + 1))
      [ -z "$hung" ] || bad="$bad $n:live-after-hung"
      [ -n "$trial" ] || bad="$bad $n:live-without-trial"
      [ $b = G ] || hung=1
    elif [ -n "$hung" ]; then
      is_off || bad="$bad $n:on-after-hung"
    elif [ $b = G ] && ! is_off; then
      if trial_passed; then trial=1; else bad="$bad $n:no-trial"; fi
    fi
    if [ $b = H ]; then trial=; else settled || bad="$bad $n:marks-stay"; fi
  done
  check "$n boots, $lives live, off $offs times: no hung live boot is forgotten$bad" [ -z "$bad" ]
}

# --- the power goes at any one command. sync and fsync, renamed in the module's scripts, save to the fake disk
# (disk.sh); a cut then keeps every write, or only what was saved.
own_disk_names() { sed -i 's/^\( *\)sync$/\1fakesync/; s/^\( *\)fsync /\1fakefsync /' "$M"/*.sh; }
own_disk() {
  own_disk_names
  for c in fakesync fakefsync fakeloss; do cp /stubs/disk.sh /fake/bin/$c; done
  power_off
  rm -rf /data/before
  cp -a /data/adb /data/before
}
own_disk_reset() {
  power_off
  rm -rf /data/adb
  cp -a /data/before /data/adb
  fakesync
}
# cut_run <n> <script> <kept|lost>: runs it and kills it before its n-th command; 1 when it ended by itself.
cut_run() {
  echo "$1" > /data/cut
  rm -rf /data/was_cut /data/cut.lock
  # PS4 is expanded before each command.
  PS4='$(ash /stubs/cut.sh $$)' setsid ash -x "$2" > /data/boot.out 2>&1
  [ -e /data/was_cut ] || return 1
  [ "$3" != lost ] || fakeloss
}

# scn_sync <fsync|sync>: what tb32_sync leaves on the disk, with fsync and in a shell that has none.
scn_sync() {
  own_phone pixel ksu
  own_install scripted
  own_boot cut
  own_disk
  [ $1 = fsync ] || rm /fake/bin/fakefsync
  . $M/common.sh
  echo old > $ST/changed; echo old > $ST/gone; echo old > $ST/moved.new; echo old > $M/other
  fakesync
  echo new > $ST/changed; echo new > $ST/made; mv $ST/moved.new $ST/moved; rm $ST/gone; echo new > $M/other
  tb32_sync $ST/changed $ST/made $ST/moved $ST/gone
  fakeloss
  check "a changed and a new file are whole" [ "$(cat $ST/changed $ST/made | tr '\n' ' ')" = "new new " ]
  check "a renamed file has only its new name" [ "$(cat $ST/moved)" = old -a ! -e $ST/moved.new ]
  check "a removed file stays away" [ ! -e $ST/gone ]
  if [ $1 = fsync ]; then other=old; else other=new; fi
  check "another folder's file is the $other one" [ "$(cat $M/other)" = $other ]
}

# scn_own_power_loss <hung|trial|live> <kept|lost> <first> <step>: post-fs-data.sh after a live boot that hung, a
# trial that never came back, or a good boot, cut before every step-th command.
scn_own_power_loss() {
  at=$3 bad= n=0
  own_live pixel
  settled
  case $1 in
    hung) own_boot cut ;;
    trial) rm $ST/slot_ok; : > $ST/trial_pending ;;
  esac
  own_disk
  while :; do
    own_disk_reset
    cut_run "$at" "$M/post-fs-data.sh" "$2" || break
    n=$((n + 1))
    went=
    stock_props || went=1
    own_boot cut
    if [ $1 != live ]; then
      [ -z "$went" ] && stock_props || bad="$bad $at:announced"
      is_off || bad="$bad $at:still-on"
    elif [ -n "$went" ]; then
      is_off && stock_props || bad="$bad $at:live-again"
    fi
    has "$M/module.prop" '^id=throwback32$' || bad="$bad $at:module.prop"
    at=$((at + $4))
  done
  check "$n cut points: the next boot is right after each$bad" [ $n -gt 3 -a -z "$bad" ]
}

# scn_own_power_loss_service <trial|completed|off> <kept|lost> <first> <step>: the same in service.sh's background
# work, after a real post-fs-data.sh.
scn_own_power_loss_service() {
  at=$3 bad= n=0
  own_live pixel
  settled
  [ $1 != trial ] || rm $ST/slot_ok
  own_disk
  case $1 in trial | completed) call=tb32_own_$1 ;; off) call='tb32_own_off "test."' ;; esac
  printf 'MODDIR=%s\n. $MODDIR/common.sh\n. $MODDIR/own.sh\n%s\n' "$M" "$call" > /data/part.sh
  while :; do
    own_disk_reset
    run_boot
    start_zygote64
    echo 1 > /data/props/sys.boot_completed
    rm $ST/boot_pending
    cut_run "$at" /data/part.sh "$2" || break
    n=$((n + 1))
    own_boot cut
    case $1 in
      # Live only with the whole pass on the disk.
      trial) ! announced || has $ST/slot_ok '|1001|[0-9]*$' || bad="$bad $at:live-without-pass" ;;
      completed) is_off || announced || bad="$bad $at:neither" ;;
      off) is_off && stock_props || bad="$bad $at:live-again" ;;
    esac
    has "$M/module.prop" '^id=throwback32$' || bad="$bad $at:module.prop"
    at=$((at + $4))
  done
  check "$n cut points: the next boot is right after each$bad" [ $n -gt 1 -a -z "$bad" ]
}

scn_own_system_update() {
  own_live pixel
  echo google/shiba/shiba:16.1 > $STOCK/ro.build.fingerprint
  own_boot
  check "a new system version starts with a trial" stock_props
  new_pass() { has $ST/slot_ok '16\.1|'; }
  check "and passes it" within 20 new_pass
  settled
  echo 1002 > $STOCK/ro.build.version.incremental
  own_boot
  check "so does a new build with the old fingerprint" stock_props
  # Another module changes the fingerprint while the phone runs.
  echo other/phone:1 > /data/props/ro.build.fingerprint
  check "and passes it" trial_passed
  own_boot
  check "for the system that boots, whatever the fingerprint became later" announced
  show_on_fail
}

scn_own_update() {
  own_live pixel
  own_boot
  within 20 running
  own_install none # no key: must not ask
  check "installs over a running one" [ "$(cat /data/cust.rc)" = 0 ]
  check "the running zygote goes on" running
  own_boot
  check "new files start with a trial" stock_props
  check "and pass it" within 20 [ -f $ST/slot_ok ]
  show_on_fail
}

# The scripts on a phone without the service and without the installer's yes: as before this way existed.
scn_own_no_marker() {
  own_phone pixel ksu
  own_install up
  rm /data/adb/modules_update/throwback32/own_slot
  own_boot
  check "nothing mounted" [ "$(grep -c '^KSU ' /proc/mounts)" = 0 ]
  check "props the phone's own" stock_props
  check "the log says why" has $ST/tb32.log "not an OnePlus Tango build, nothing done"
  within 10 [ -s $ST/status.txt ]
  check "no zygote of ours" no_second
  show_on_fail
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

# --- every effect of the OnePlus path, for the old-against-new comparison in fakeenv-test.sh.
scn_dump() {
  tool=$1
  fake_phone
  tool_commands "$tool"
  cp /stubs/stub.sh /fake/bin/magiskpolicy
  : > /data/x.zip
  mkdir -p /data/adb/modules/tango32
  echo "== customize"
  tool_env "$tool"
  run_customize
  cat /data/cust.out /data/cust.rc
  echo "== post-fs-data"
  run_boot
  cat /data/boot.out /data/boot.rc
  echo "== mounts"
  grep -E "^$(src_of "$tool") " /proc/mounts
  echo "== files"
  (cd / && find mnt/tb32 system/bin system/lib64 -type f | sort | xargs cksum)
  # own.sh and offline.sh, new since the ref (offline.sh does nothing without a list), are left out of folder listings below.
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
  echo "== boots that do not complete, until the guard acts"
  for i in 1 2 3; do run_boot; done
  cat /data/boot.out /data/boot.rc
  ls "$M" /data/adb/throwback32 | grep -v '^\(own\|offline\|choice\)\.sh$'
  state_log | grep -v 'took [0-9]* ms'
  rm -f "$M/disable"
  echo "== install and toggle (su, the tool's files)"
  unset KSU APATCH MAGISK_VER_CODE
  tool_files "$tool"
  [ "$tool" = ksu ] && cp /stubs/stub.sh /fake/bin/ksud
  ( ash "$MODSRC/phone/install.sh" /data/x.zip ) 2>&1 | sed 's/ own\.sh / /; s/ offline\.sh / /; s/ choice\.sh / /'
  ( ash "$MODSRC/phone/toggle.sh" off ) 2>&1
  ( ash "$MODSRC/phone/toggle.sh" on ) 2>&1
  rm -rf /data/adb/modules/tango32
  ( ash "$MODSRC/phone/toggle.sh" on ) 2>&1
  echo "== trace"
  cat /data/trace.log
}

"scn_$(echo "$S" | tr - _)" "$@"
exit $FAILED

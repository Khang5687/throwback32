#!/bin/bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Phone test of the KernelSU on/off switch and the bootloop guard (5 reboots). Prints a proof log.
# Usage: PHONE_LOCK=... SERIAL=... guard-toggle-test.sh
# Needs the module installed and on, tango32 off. Ends with the module on again.
set -u
D=$(cd "$(dirname "$0")/.." && pwd)
L=${PHONE_LOCK:?set PHONE_LOCK}
S=${SERIAL:?set SERIAL}

find_server() {  # a computer may run two adb servers (5037, 5038); either may own the phone after a reboot
    local port
    for port in 5037 5038; do
        if ADB_SERVER_SOCKET=tcp:localhost:$port timeout 10 adb devices 2>/dev/null | grep -q "^$S[[:space:]]*device"; then
            export ADB_SERVER_SOCKET=tcp:localhost:$port
            return 0
        fi
    done
    return 1
}
A() { adb -s "$S" "$@" < /dev/null; }
root() { flock -o "$L" adb -s "$S" shell su -c "sh /data/local/tmp/tb32-$1.sh $2" < /dev/null; }
reboot_wait() {
    local i
    flock -o "$L" adb -s "$S" reboot < /dev/null
    sleep 40
    for i in $(seq 90); do
        if find_server && [ "$(A shell getprop sys.boot_completed | tr -d '\r')" = 1 ]; then
            sleep 20
            echo "-- booted after ~$((40 + i * 5)) s"
            return 0
        fi
        sleep 5
    done
    echo "-- no boot completed after 490 s"
    return 1
}
state() {
    local z
    z=$(A shell su -c 'getprop init.svc_debug_pid.zygote_tango' | tr -d '\r')  # shell cannot read this prop
    [ -n "$z" ] || z=$(A shell su -c 'cat /data/adb/throwback32/slot.pid 2>/dev/null' | tr -d '\r')  # not a OnePlus
    echo "zygote_tango: $(A shell getprop init.svc.zygote_tango | tr -d '\r') pid=${z:-none}"
    [ -n "$z" ] && echo "zygote_tango exe: $(A shell su -c "readlink /proc/$z/exe" | tr -d '\r')"
    echo "abilist32=$(A shell getprop ro.product.cpu.abilist32 | tr -d '\r')" \
        "no_abi_box=$(A shell getprop debug.wm.disable_deprecated_abi_dialog | tr -d '\r')"
}

find_server || { echo "phone $S not found"; exit 1; }
flock -o "$L" sh -c "adb -s $S push '$D/phone/toggle.sh' /data/local/tmp/tb32-toggle.sh >/dev/null &&
    adb -s $S push '$D/phone/guard-test.sh' /data/local/tmp/tb32-guard-test.sh >/dev/null" < /dev/null || exit 1

echo "== $(date '+%F %T') start"; state
echo "== switch off"; root toggle off; reboot_wait; state
echo "== switch on"; root toggle on; reboot_wait; state
echo "== guard test: arm, reboot, 2 boots cut short, 3rd stock"; root guard-test arm; reboot_wait; root guard-test show; state
echo "== undo guard, module on"; root guard-test undo; reboot_wait; state
flock -o "$L" adb -s "$S" shell rm -f /data/local/tmp/tb32-toggle.sh /data/local/tmp/tb32-guard-test.sh < /dev/null
echo "== $(date '+%F %T') end"

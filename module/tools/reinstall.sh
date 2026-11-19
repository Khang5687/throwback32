#!/bin/bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Push the module zip, install it with KernelSU, reboot, wait for boot, print the adb server that has the phone.
# Usage: PHONE_LOCK=... SERIAL=... reinstall.sh [zip]   (default: out/throwback32-<version>.zip in this folder)
# A computer may run two adb servers (5037 and 5038); after a reboot either one may claim the phone, so this
# asks both and prints "ADB_SERVER_SOCKET=tcp:localhost:<port>" for the caller to export.
set -u
D=$(cd "$(dirname "$0")/.." && pwd)
ZIP=${1:-$D/out/throwback32-$(sed -n 's/^version=//p' "$D/ksu/module.prop").zip}
L=${PHONE_LOCK:?set PHONE_LOCK}
S=${SERIAL:?set SERIAL}

find_server() {
    local port
    for port in 5037 5038; do
        if ADB_SERVER_SOCKET=tcp:localhost:$port timeout 10 adb devices 2>/dev/null | grep -q "^$S[[:space:]]*device"; then
            echo "tcp:localhost:$port"
            return 0
        fi
    done
    return 1
}

sock=$(find_server) || { echo "phone $S not found on adb 5037/5038" >&2; exit 1; }
export ADB_SERVER_SOCKET=$sock
flock -o "$L" sh -c "adb -s $S push '$ZIP' /data/local/tmp/tb32-module.zip >/dev/null &&
  adb -s $S push '$D/phone/install.sh' /data/local/tmp/tb32-install.sh >/dev/null &&
  adb -s $S shell su -c 'sh /data/local/tmp/tb32-install.sh /data/local/tmp/tb32-module.zip' | grep 'install exit' &&
  adb -s $S shell rm -f /data/local/tmp/tb32-install.sh /data/local/tmp/tb32-module.zip &&
  adb -s $S reboot" </dev/null || exit 1
sleep 30
for _ in $(seq 60); do
    if sock=$(find_server); then
        export ADB_SERVER_SOCKET=$sock
        [ "$(adb -s "$S" shell getprop sys.boot_completed | tr -d '\r')" = 1 ] && break
    fi
    sleep 5
done
sleep 15
flock -o "$L" sh -c "adb -s $S push '$D/phone/status.sh' /data/local/tmp/tb32-status.sh >/dev/null &&
  adb -s $S shell su -c 'sh /data/local/tmp/tb32-status.sh' | grep -E '^boot:|zygote_tango exe';
  adb -s $S shell rm -f /data/local/tmp/tb32-status.sh" </dev/null
echo "ADB_SERVER_SOCKET=$ADB_SERVER_SOCKET"

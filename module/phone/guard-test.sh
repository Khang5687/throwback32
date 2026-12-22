# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: arm the bootloop guard test (README.md). The next 2 boots are cut short before
# sys.boot_completed; the 3rd finds 2 failed boots in a row and turns the module off. On a phone without OnePlus'
# service and with 32-bit apps on, one is enough: the 2nd boot turns the module off.
# Usage: su -c 'sh guard-test.sh arm'    then reboot and wait for 3 boots
#        su -c 'sh guard-test.sh show'   log tail and module state
#        su -c 'sh guard-test.sh undo'   turn the module back on (then reboot)
S=/data/adb/throwback32
case "$1" in
  arm) echo 2 > $S/test_fail_boots; rm -f $S/test_reboot; echo "armed: $(cat $S/test_fail_boots)" ;;
  show)
    tail -n 25 $S/tb32.log
    echo "fail_count=$(cat $S/fail_count 2>/dev/null) test_fail_boots=$(cat $S/test_fail_boots 2>/dev/null)"
    if [ -e /data/adb/modules/throwback32/disable ]; then echo "disable: yes"; else echo "disable: no"; fi
    echo "zygote_tango: $(getprop init.svc.zygote_tango) boot_completed=$(getprop sys.boot_completed)" ;;
  undo) rm -f /data/adb/modules/throwback32/disable $S/test_fail_boots $S/test_reboot; echo "undone" ;;
  *) echo "usage: guard-test.sh arm|show|undo"; exit 2 ;;
esac

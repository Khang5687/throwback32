# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: module log, status, mounts, which zygote runs our files, props. su -c 'sh status.sh'
echo "== tb32 log"; tail -20 /data/adb/throwback32/tb32.log
echo "== status"; cat /data/adb/throwback32/status.txt
echo "== modules"; ls /data/adb/modules/throwback32/ /data/adb/modules/tango32/ | tr '\n' ' '; echo
echo "== mounts"; grep -E " /system/(bin|lib64) | /mnt/tb32 " /proc/mounts
zt=$(getprop init.svc_debug_pid.zygote_tango)
echo "== zygote_tango $zt exe=$(readlink /proc/$zt/exe) tb32=$(grep tb32 /proc/$zt/maps | awk '{print $6}' | sort -u | xargs)"
z64=$(pidof zygote64)
echo "== zygote64 $z64 tb32 lines: $(grep -c tb32 /proc/$z64/maps)"
echo "== props"; for p in ro.product.cpu.abilist32 ro.dalvik.vm.isa.arm ro.dalvik.vm.native.bridge init.svc.zygote_tango debug.wm.disable_deprecated_abi_dialog; do echo "$p=$(getprop $p)"; done

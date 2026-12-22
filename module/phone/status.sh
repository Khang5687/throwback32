# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Root, on the phone: module log, status, mounts, which zygote runs our files, props. su -c 'sh status.sh'
echo "== tb32 log"; tail -20 /data/adb/throwback32/tb32.log
echo "== status"; cat /data/adb/throwback32/status.txt
echo "== modules"; ls /data/adb/modules/throwback32/ /data/adb/modules/tango32/ | tr '\n' ' '; echo
echo "== mounts"; grep -E " /system/(bin|lib64) | /mnt/tb32 " /proc/mounts
zt=$(getprop init.svc_debug_pid.zygote_tango)
if [ -f /data/adb/modules/throwback32/own_slot ]; then
  zt=$(cat /data/adb/throwback32/slot.pid 2>/dev/null)
  echo "== own second zygote (no OnePlus service) on $(cat /data/adb/modules/throwback32/own_slot)"
  sed -n 's/^description=//p' /data/adb/modules/throwback32/module.prop
  echo "system: $(getprop ro.build.fingerprint)|$(getprop ro.build.version.incremental)"
  echo "trial passed for: $(cat /data/adb/throwback32/slot_ok 2>/dev/null)"
  echo "marks: $(ls /data/adb/throwback32 | grep -e '_pending$' -e '^live_short$' | tr '\n' ' ')"
fi
echo "== zygote_tango $zt exe=$(readlink /proc/$zt/exe) tb32=$(grep tb32 /proc/$zt/maps | awk '{print $6}' | sort -u | xargs)"
z64=$(pidof zygote64)
echo "== zygote64 $z64 tb32 lines: $(grep -c tb32 /proc/$z64/maps)"
echo "== props"; for p in ro.product.cpu.abilist32 ro.dalvik.vm.isa.arm ro.dalvik.vm.native.bridge init.svc.zygote_tango debug.wm.disable_deprecated_abi_dialog; do echo "$p=$(getprop $p)"; done

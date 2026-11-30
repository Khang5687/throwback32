# Throwback32 root module

A KernelSU module that runs 32-bit (armeabi-v7a) Android apps as normal installs on a 64-bit-only OnePlus
phone. It starts a second zygote whose apps translate their 32-bit code with the Throwback32 runtime. 64-bit
apps and the main zygote are not touched.

Tested: OnePlus 13, OxygenOS 16, KernelSU-Next. OnePlus only for now (it reuses OxygenOS's `zygote_tango`
init service). The tango32 module must be off while this one is on (same service, same file).

## Build

```sh
cmake --preset arm64                                   # the repo's Android arm64 build, build/arm64
ninja -C build/arm64 tb32nb tb32_launcher tb32_runtime # module targets are not part of "all"
sh module/build-zip.sh build/arm64 module/out          # -> module/out/throwback32-<version>.zip + .sha256
```

`build-zip.sh` refuses a runtime that exports more than `tb32_runtime_v1`. The zip holds only our files:
the stock `app_process64` is copied on the phone at each boot, never shipped.

## Install

KernelSU manager: install the zip, reboot. Or as root on the phone: `sh phone/install.sh <zip>` (also turns
tango32 off), then reboot.

## On and off

The module's switch in the KernelSU manager (or `su -c 'sh phone/toggle.sh on|off'`), then reboot. Off means
stock: no second zygote, no 32-bit ABI, none of the props below.

## What it changes while on

Props, set with `resetprop -n` in post-fs-data (not saved; gone after a reboot with the module off):

| Prop | Value | Why |
|---|---|---|
| `ro.vendor.oplus.tango_binfmt_misc_support`, `ro.vendor.oplus.app32_boost_support` | `1` | init starts `zygote_tango` |
| `ro.product.cpu.abilist32` (+ system/vendor copies) | `armeabi-v7a,armeabi` | 32-bit APKs install |
| `ro.product.cpu.abilist` (+ system/vendor copies) | `arm64-v8a,armeabi-v7a,armeabi` | same |
| `debug.wm.disable_deprecated_abi_dialog` | `true` | no "This is a 32-bit app" box on each app's first start |
| `ro.throwback32.module` | the module's version | the Throwback32 app knows the module is there without root; set even while tango32 keeps the module idle |

Files, overlaid on `/system` for this boot: `bin/app_process32` (launcher), `bin/tb32_app_process64` (the
boot-time copy of the stock app_process64), `lib64/libtb32nb.so` (native bridge), `lib64/libtb32_runtime.so`
(translator, loaded only in 32-bit app processes).

Not set on purpose: `ro.dalvik.vm.isa.arm`. It makes 64-bit processes load the 32-bit libraries of
WebView and Play services (see `design.md`).

## Bootloop guard

post-fs-data marks each boot; service.sh clears the mark once `sys.boot_completed` is 1. Two boots in a row
that never complete make the module touch its own `disable` and do nothing: the third boot is stock.

Test it on purpose: `su -c 'sh phone/guard-test.sh arm'`, reboot, wait for 3 boots (2 are cut short before
they complete). `guard-test.sh show` prints the log ("2 boots in a row did not complete: module turned off");
`guard-test.sh undo` and a reboot turn the module back on. `tools/guard-toggle-test.sh` runs the switch and
guard test from a computer (5 reboots).

## When a 32-bit app crashes

It crashes the normal Android way: a tombstone in `/data/tombstones` (the abort message holds the 32-bit
frames) and the system's "app keeps stopping" box. It is not restarted in a loop.

## Crash reports

service.sh starts `crashwatch.sh` once the boot completed (only when `zygote_tango` runs our bridge). It
watches `logcat -b events` for processes our zygote forks; when one of them dies of a crash (its log has a
guest signal, `FATAL EXCEPTION` or `Fatal signal`, or its exit record says crash, native crash, ANR or a
core-dump signal) it keeps its logcat, its `dumpsys activity exit-info` block and, for a native crash, the
head of its tombstone in `/data/adb/throwback32/crashes/<time ms>-<pid>/` (newest 20) and sends
`dev.throwback32.action.ROOT_CRASH`. The Throwback32 app (allowed in KernelSU's Superuser list) reads the
record through `su`, deletes it, and makes the same crash report as in the container: notification, review
screen, Send. Nothing leaves the phone without the app's crash-report choice. A swipe from recents or a
low-memory kill keeps nothing.

The app finds the module through `ro.throwback32.module` (or the bridge library, or an earlier answer through
`su`) before it asks for root; on a phone without the module it never calls `su`. Root not allowed yet: the
app's normal home shows a banner that says to allow Throwback32 in KernelSU > Superuser.

Check it: `adb shell am start -n dev.throwback32.nbtest/.MainActivity --es crash native` (or `java`); within
a few seconds a "stopped" notification, and the report under "Reports waiting to send" on the app's home.

## Restore

- Stock: switch the module off (or `ksud module uninstall throwback32`), reboot. Props and mounts end with the
  boot; uninstall also removes the state folder `/data/adb/throwback32`.
- Back to tango32: as root `touch /data/adb/modules/throwback32/disable` and
  `rm -f /data/adb/modules/tango32/disable`, reboot.
- Phone does not finish booting: the guard turns the module off by the third boot. Or KernelSU safe mode
  (hold Volume Down during boot: every module is skipped once), or `adb shell` during the loop (adb is up
  before zygote) and the restore commands above as root.
- 32-bit apps installed while the module is on stay installed after a restore.

## Updates

KernelSU, Magisk and APatch show an update button when `module.prop` has an `updateJson=` line. It points at
`update.json` on the `main` branch (raw GitHub URL), which holds `version`, `versionCode`, `zipUrl` (the release
asset `module-v<version>/throwback32-<version>.zip`) and `changelog` (the raw URL of `CHANGELOG.md`). The
manager compares `versionCode` with the installed one.

At release time: `sh tools/bump-update-json.sh <version> <versionCode>`, set the same two values in
`ksu/module.prop`, add a `CHANGELOG.md` entry, build the zip, attach it to the release `module-v<version>`,
then push `update.json` last (the button must not point at a zip that is not there yet).

## Checks (`tools/`, `testapp/`)

- `tools/msoak.sh <package> <minutes> [tap file]`: play test of one 32-bit game (pid, fps, memory, crashes,
  screenshots, proof that it runs in our zygote), plus the 64-bit check below before and after.
- `tools/webview64-check.sh`: the 64-bit app `testapp/webview64` must still load WebView with the module on.
- `tools/reinstall.sh`: push, install, reboot, status. `testapp/`: the 32-bit JNI test app.

More: `design.md` (how it works, with source lines).

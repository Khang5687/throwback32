# Throwback32 root module

A KernelSU, Magisk or APatch module that runs 32-bit (armeabi-v7a) Android apps as normal installs on a
64-bit-only OnePlus phone. It starts a second zygote whose apps translate their 32-bit code with the
Throwback32 runtime. 64-bit apps and the main zygote are not touched.

Tested: OnePlus 13, OxygenOS 16, KernelSU-Next. Magisk and APatch are supported but beta, not tested on a real
phone (see Install). Other Android 14+ phones can install it too, untested: see Other phones. The tango32
module must be off while this one is on (same service, same file).

## Build

Besides the NDK it needs a JDK and the SDK's `platforms;android-36` and `build-tools;36.0.0` (`src/fixes/build.sh`).

```sh
cmake --preset arm64                                   # the repo's Android arm64 build, build/arm64
ninja -C build/arm64 tb32nb tb32_launcher tb32_runtime # module targets are not part of "all"
sh module/build-zip.sh build/arm64 module/out          # -> module/out/throwback32-<version>.zip + .sha256
```

`build-zip.sh` refuses a runtime that exports more than `tb32_runtime_v1`. The zip holds only our files:
the stock `app_process64` is copied on the phone at each boot, never shipped.

## Install

KernelSU, Magisk or APatch manager: install the zip, reboot. Or as root on the phone:
`sh phone/install.sh <zip>` (also turns tango32 off), then reboot. `phone/install.sh` and `phone/toggle.sh`
find the root tool from its files (`/data/adb/apd` = APatch, `/data/adb/ksu/bin/ksud` or `/data/adb/ksud` =
KernelSU, Magisk's `magisk` binary = Magisk); a phone that still has files of an older tool picks one with
`TB32_ROOT_TOOL=ksu|magisk|apatch`, e.g. `su -c 'TB32_ROOT_TOOL=magisk sh phone/install.sh <zip>'`.

### Root tools

| Tool | Status | Notes |
|---|---|---|
| KernelSU / KernelSU-Next | works (OnePlus 13) | mount source `KSU`; loads `sepolicy.rule` itself |
| Magisk | **beta: not tested on a real phone yet** | mount source `magisk`; `sepolicy.rule` also applied live with `magiskpolicy` |
| APatch | **beta: not tested on a real phone yet** | mount source `APatch`; `sepolicy.rule` also applied live with `magiskpolicy`; post-fs-data is stopped after 10 s |

What differs per tool, all in `ksu/common.sh` (`tb32_root_tool`) and `ksu/customize.sh`:

- Which tool runs a script: the variable its manager sets (`APATCH`, `KSU`, `MAGISK_VER_CODE`, checked in
  that order), else the tool's own files. No tool found: the installer aborts, and post-fs-data does nothing
  (phone stays stock).
- The source name of our mounts. NeoZygisk hides mounts named after the root tool (`KSU`, `APatch`, `magisk`)
  from 64-bit apps; our mounts must carry the name of the tool in use.
- SELinux: the one rule in `sepolicy.rule` is loaded by all three tools; on Magisk and APatch post-fs-data
  also applies it live and logs whether that worked. KernelSU is left as it was.
- Time: APatch stops post-fs-data after 10 s. Every boot logs `post-fs-data: took N ms (root tool X)` in
  `/data/adb/throwback32/tb32.log`, with `SLOW` over 5 s.
- Magisk only: its built-in Zygisk sets `ro.dalvik.vm.native.bridge` to `libzygisk.so`, which may take the
  bridge slot our second zygote needs. Not settled (it needs a test on a Magisk device or emulator). The
  installer prints a warning when that Zygisk is on; NeoZygisk is the known-good alternative.

## Old games Android refuses

Android 14 and newer refuse to install an app built for Android 5 or older, and that is many old games. In the
Throwback32 app, tap **Add game** and pick the file (`.apk`, `.apks`, `.xapk`): it installs it as root, with its
data file, and the game gets its own icon as any other.

## On and off

The module's switch in the KernelSU, Magisk or APatch manager (or `su -c 'sh phone/toggle.sh on|off'`), then
reboot. Off means stock: no second zygote, no 32-bit ABI, none of the props below.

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

## What other apps can see

The module's mounts are `/mnt/tb32` and two overlays on `/system`. Whether an app sees them depends on its "Umount
modules" switch in KernelSU (on by default) and on NeoZygisk (from both sources' code; not yet checked on a phone):

| KernelSU | "Umount modules" on | off |
|---|---|---|
| without NeoZygisk | not seen, by 32-bit and 64-bit apps | seen |
| with NeoZygisk | not seen by 64-bit apps; **seen by 32-bit apps** | seen |

- Without NeoZygisk, KernelSU itself takes the mounts away before the app runs any code. That needs a KernelSU
  with the `ksud kernel umount` command; `/data/adb/throwback32/tb32.log` then has a `hide:` line. An older
  KernelSU: every app sees them.
- NeoZygisk turns KernelSU's unmounting off and unmounts by itself, so the module's list then does nothing. It
  does that in apps that come from Android's own zygote, not in 32-bit apps, which come from ours. The module
  leaves KernelSU's unmounting off.
- 32-bit games start either way.

**Magisk and APatch** (beta): the module asks for nothing here. Magisk hides them from apps on its DenyList with
"Enforce DenyList" on, or with Zygisk Next's or NeoZygisk's denylist; APatch with NeoZygisk's denylist. The
mounts carry the root tool's name, which those lists look for.

**What an app can still notice**, mounts hidden or not:

- `ro.throwback32.module` names the module and its version (the Throwback32 app reads it without root).
- The phone says it runs 32-bit apps: `Build.SUPPORTED_ABIS`, `ro.product.cpu.abilist*`, `ro.vendor.oplus.tango*`,
  `debug.wm.disable_deprecated_abi_dialog`; props set with `resetprop` can be told from the boot's own.
- There is a second zygote: its socket `/dev/socket/zygote_secondary` and its service state
  (`init.svc.zygote_tango`). Apps cannot list the process itself.
- The empty folder `/mnt/tb32` stays where the mount was; an app can probably tell that it is there.
- 32-bit apps are installed and run.
- A 32-bit game sees its own process: `/proc/self/maps` names `libtb32nb.so`, `libtb32_runtime.so` and
  `tb32_app_process64`, whether or not it sees the mounts.
- What you picked for single games: `debug.armbat.<name>.<package>` (below).
- The root tool itself, by whatever else it leaves.

What you pick for one game in the Throwback32 app (frame rate, 60 fps, **Play offline**) is kept in
`/data/adb/throwback32` and set at each boot as a property, `debug.armbat.<name>.<package>`, which the game reads at its
start. It counts for every user of the phone. Any app can read these properties; none can set them.

A game we tested gets its best 60 fps and **Play offline** settings by itself (the list: `TestedGames.kt` in the app).
The app writes them, as if you had picked them, when you open it; if you never open it, the list does nothing. The
three-dot menu then says "Tested setting". What you pick yourself always wins, on or off, also what you picked before
app 0.1.9. Only "Play offline" turned off by hand in an older app cannot be told from never touched.

Not set on purpose: `ro.dalvik.vm.isa.arm`. It makes 64-bit processes load the 32-bit libraries of
WebView and Play services (see `design.md`).

## Bootloop guard

post-fs-data marks each boot; service.sh clears the mark once `sys.boot_completed` is 1. Two boots in a row
that never complete make the module touch its own `disable` and do nothing: the third boot is stock. On a phone without
OnePlus's 32-bit slot one is enough once 32-bit apps are on ([Other phones](#other-phones)).

Test it on purpose: `su -c 'sh phone/guard-test.sh arm'`, reboot, wait for 3 boots (2 are cut short before
they complete). `guard-test.sh show` prints the log ("2 boots in a row did not complete: module turned off");
`guard-test.sh undo` and a reboot turn the module back on. `tools/guard-toggle-test.sh` runs the switch and
guard test from a computer (5 reboots).

## Play offline

Some old games hang while they wait for a server, and start fine without a network (Asphalt 8 3.9.0 after its age
question). In the Throwback32 app, tap the three dots beside the game and pick **Play offline**: that game gets no
network, the phone and every other app keep it. If the game downloads files, let it finish that first with the
switch off. Pick it again to give the network back. Without the app:

    su -c 'sh /data/adb/modules/throwback32/offline.sh on com.gameloft.android.ANMP.GloftA8HM'    # or off

For a game we tested, such as Asphalt 8 3.9.0, the app turns it on for you, but only once all the game's files are on
the phone: a download is never cut off. So after the first download, open the Throwback32 app once.

It is Android's own firewall for one app (`cmd connectivity set-package-networking-enabled`), set again after each
boot. The game also hears what a phone in flight mode says, from its next start. Android 15, or a late Android 14: an
older one has no such command, and the switch says so. Apps that share one user id share the rule. A game installed again gets its rule at the next boot, or when you switch it off and on.

## Games that keep files in their own folder

On a newer Android, a game made for Android 10 (targetSdk 29) may only make files in Android's own folders, such as
Download. Minetest 5.2.0 cannot make a world in `/sdcard/Minetest`. When Android refuses a 32-bit game such a file
or folder, the module gives that one game the old-style storage it was written for
(`appops set --uid <package> LEGACY_STORAGE allow`), and the game tries again. A note appears once: the game can
save now, or, if the running game cannot use it yet, close it and open it again.

- Only for a 32-bit game, targetSdk 29 or older, that already holds the storage permission. Never for a 64-bit app.
  Root checks this from the process itself, not from anything the game says.
- That game can then read, change and delete every file on shared storage, as any app with the storage permission
  could on Android 9. A game can ask for this on purpose, by making such a file or by writing the request line
  itself. It cannot get it for another app, or without the permission you gave it.
- Turning the module off or removing it puts each game's setting back at the next boot. `/data/adb/tb32-storage`
  lists the games.
- Only files and folders the game's native code makes are seen. What its Java code failed to make before is not
  tried again; open the game again.

## Asphalt 8 at 60 fps

Asphalt 8 3.9.0 draws 30 frames a second. In the Throwback32 app, tap the three dots beside it and pick **60 fps**:
a box says what it costs (races run about 5% slower than real time, the phone may get warmer). From its next start the
game's own `FPSLimit` setting is 60; pick it again to put 30 back. At each start the module sets `GameOptions.jpk` to
match, so a fresh download is covered.

On a fast phone the app turns it on for you ("Tested setting" in the menu). The module then watches the speed: a game
that shows fewer than 48 frames a second for more than half of any two minutes of play is too slow. It leaves a mark,
`files/throwback32/too_slow`, in the game's own folder, and the app puts 30 back the next time you open it. A 60 that
you picked yourself is never taken back.

## When a 32-bit app crashes

It crashes the normal Android way: a tombstone in `/data/tombstones` (the abort message holds the 32-bit
frames) and the system's "app keeps stopping" box. It is not restarted in a loop. Where KernelSU hid the mounts,
the tombstone names the module's own frames by offset and BuildId only (crash_dump cannot open the files).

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

The same watcher keeps all games' saved translations together under 1 GB: `savedtrim.sh` deletes the least
recently played games' `code_cache/translations/*.tb32code` files first, never one a running game holds. It
runs in the background once at the watcher's start and after each exit of one of our processes
(DEVELOPING.md, "Saved translations").

The app finds the module through `ro.throwback32.module` (or the bridge library, or an earlier answer through
`su`) before it asks for root; on a phone without the module it never calls `su`. Root not allowed yet: the
app's normal home shows a banner that says to allow Throwback32 in KernelSU > Superuser.

Check it: `adb shell am start -n dev.throwback32.nbtest/.MainActivity --es crash native` (or `java`); within
a few seconds a "stopped" notification, and the report under "Reports waiting to send" on the app's home.

## Apps built on NativeActivity

Apps whose main screen is `android.app.NativeActivity` (OGRE, Minetest, RetroArch) start and draw: the
translator runs the 32-bit `ANativeActivity_onCreate` and passes the window, touch, keys, lifecycle calls and
saved state on. A key the app has no use for goes back to Android, so Back closes such an app.

## Other phones

On a OnePlus with OxygenOS's 32-bit app slot the module uses that slot. On any other Android 14+ phone it starts
its own second zygote. **That has not been tried on a real phone yet.** The installer says so and only goes on
when you press Volume UP. It takes two reboots: the first one is a trial that changes nothing, the second one
turns 32-bit apps on if the trial passed. The module's text in your root manager says where you are. If the trial
fails, the module turns itself off; the reason is in `/data/adb/throwback32/tb32.log`. After a system update the
trial runs again.

If the phone ever hangs in a boot with 32-bit apps on, force a restart: the next boot is a normal one, and the module
stays off until you turn it on again. The same happens after three boots in a row that each last under 2 minutes, also
when you rebooted by hand.

The installer stops, and changes nothing, on Android 13 and older, on a phone that already runs 32-bit apps, and
when the kernel or root tool lacks a needed part.

To try only the zygote, without installing: `su -c 'sh own-trial.sh <folder with tb32_slot and libtb32nb.so>'`.

Tried it? File a [phone report](https://github.com/Khang5687/throwback32/issues/new?template=phone_report.yml),
whether it worked or not.

| Phone | System | Root tool | Result |
|---|---|---|---|
| OnePlus 13 | OxygenOS 16 | KernelSU-Next | works |

## Known issues

Tested on a OnePlus 13 (OxygenOS 16, KernelSU-Next), December 2026.

- **OnePlus 13 tested; other phones unknown.** On a OnePlus the module borrows the 32-bit app slot of OxygenOS;
  other phones use the module's own zygote, untested. See [Other phones](#other-phones).
- **The first start of a 32-bit app is slower.** The translator sets up the 32-bit system libraries for it. From
  the second start on it does that while Android still prepares the app.
- **Angry Birds Go** 1.0.1 stops at "Download failed" when it is online: the file it downloads comes empty. With
  its data file in place and **Play offline** on, it reaches its menu.
- **GreenAddress** (an old wallet app) showed raw page text up to 0.2.2: it needs a browser feature Chrome
  removed. 0.2.3 gives it that feature. Not yet seen on a phone.
- **Minetest 5.2.0** could not make worlds in `/sdcard/Minetest`; "All files access" did not help. The module now
  gives it old-style storage ([Games that keep files in their own folder](#games-that-keep-files-in-their-own-folder)).
  Not yet seen on a phone.
- **RetroArch's N64 core** quits at start with homebrew ROMs built since early 2024: the emulator does not know
  their boot code ([its bug 1185](https://github.com/mupen64plus/mupen64plus-core/issues/1185)). Others run at
  full speed.
- **Long play can drop from 60 to about 55 fps** once the phone warms up (Stack Ball: from minute 12 of 60;
  the same game held 60 in the Throwback32 app). The likely cause, ads drawn by the processor, is fixed; a full
  hour has not been played again yet.
- **Magisk and APatch** are beta: the scripts pass our fake-phone checks, but no real phone with them has run
  the module yet.

## Restore

- Stock: switch the module off (or `ksud module uninstall throwback32`; Magisk: remove it in the manager;
  APatch: `/data/adb/apd module uninstall throwback32`), reboot. Props and mounts end with the boot;
  uninstall also removes the state folder `/data/adb/throwback32`. Games given old-style storage get their old
  setting back at that boot.
- Back to tango32: as root `touch /data/adb/modules/throwback32/disable` and
  `rm -f /data/adb/modules/tango32/disable`, reboot.
- Phone does not finish booting: the guard turns the module off by the third boot. Or the root tool's own
  safe mode (KernelSU: hold Volume Down during boot, every module is skipped once; see the Magisk and APatch
  docs for theirs), or `adb shell` during the loop (adb is up before zygote) and the restore commands above
  as root.
- 32-bit apps installed while the module is on stay installed after a restore.

## Updates

KernelSU, Magisk and APatch show an update button when `module.prop` has an `updateJson=` line. It points at
`update.json` on the `main` branch (raw GitHub URL), which holds `version`, `versionCode`, `zipUrl` (the release
asset `v<app version>/throwback32-<version>.zip`; 0.2.5 is still on its own `module-v0.2.5` page) and `changelog`
(the raw URL of `CHANGELOG.md`). The manager compares `versionCode` with the installed one.

The app and the module share one release page per app version, "Throwback32 <app version> + root module
<version>": the `.apk`, the module's `.zip` and its `.sha256`. Each keeps its own version number. A module release
therefore needs a new app version too.

Release (a bad update reaches every installed copy at once, and the URL is baked into each of them):

1. On a branch: set `versionName` and `versionCode` in `app/build.gradle.kts`.
   - New module version: also `sh tools/bump-update-json.sh <version> <versionCode> <app version>`, set the same
     module version and versionCode in `ksu/module.prop`, add a `## <version>` entry to `CHANGELOG.md`.
   - Module unchanged: leave `module.prop` and `update.json` alone. The page gets the published zip again.

   `python3 tools/check-update-json.py` must say `ok`; CI runs it on every push (`module-check`).
2. Tag that commit `v<app version>` and push the tag. CI builds the APK (`apk`). `module-release` looks at the page
   `update.json` names: an older page means it downloads that zip and checks its sha256; this tag's page means it
   builds the module. Both ways the zip passes the gate with `--zip`. Then `release` makes a draft, puts the three
   files on it, downloads them again and compares them, publishes it as the latest release and, once the repository
   is public, checks that `zipUrl` answers 200. A failed build or gate leaves no public page.
   From then on phones install the app by themselves one day after the page went public
   (`DEVELOPING.md`, "App updates"). A bad release: see "Pull a bad app release" there.
3. New module version only: merge the branch to `main` after the page is public. The button reads `update.json`
   from `main`, so it must never point at a zip that is not there yet. A push to `main` that names a missing page
   shows a CI warning.

## Checks (`tools/`, `testapp/`)

- `tests/property/run-module.sh`: no phone. Property tests of the module's parts, among them the bridge's handover
  of the runtime across `fork()` (`module_bridge.py`).
- `sh tools/fakeenv-test.sh [--ref <git ref>]`: no phone, no root. Runs `ksu/*.sh` and `phone/*.sh` under
  BusyBox ash on a fake phone (bubblewrap user namespace, real mounts and overlays, logging stubs for
  `resetprop`, `magiskpolicy`, `ksud`, `magisk`, `apd`) once per root tool: the install gate, the mount source
  name, props, files, live sepolicy, timing log, status file, install and toggle commands. `--ref` also
  compares every effect of the KernelSU path with the scripts at that ref, byte for byte. Needs `bwrap` and
  `busybox` (Ubuntu: `bubblewrap busybox-static`). It first tries a tmpfs and an overlay mount and stops with the
  reason if it cannot (exit 2), so a sandbox that refuses mounts never looks like a pass. Ubuntu 25.10 and later
  confine bwrap with the AppArmor profile `bwrap-userns-restrict`, which refuses every mount: unload it
  (`sudo apparmor_parser -R /etc/apparmor.d/bwrap-userns-restrict`); CI does. CI runs it on every push
  (`module-check`).
- `sh tools/java-fixes-test.sh`: no phone. Runs the Java fixes and the code that installs them (`design.md`,
  "Java fixes") in a JVM against what a game does: a listed game is taken from http to https when its server
  sends it there, and nothing changes for any other answer or app.
- `python3 tools/check-update-json.py [--zip <zip>]`: the release gate (Updates).
- `tools/msoak.sh <package> <minutes> [tap file]`: play test of one 32-bit game (pid, fps, memory, crashes,
  screenshots, proof that it runs in our zygote), plus the 64-bit check below before and after.
- `tools/webview64-check.sh`: the 64-bit app `testapp/webview64` must still load WebView with the module on.
- `tools/reinstall.sh`: push, install, reboot, status. `testapp/`: the 32-bit JNI test app.

The runtime's developer switches (`debug.armbat.*`) work for one app without a system property: as root, put a
file with the switch's name and value in `/data/data/<package>/files/throwback32/switches/`, with the app's owner
and label (`chown` and `chcon` as `/data/data/<package>` has them), and start the app again.

More: `design.md` (how it works, with source lines).

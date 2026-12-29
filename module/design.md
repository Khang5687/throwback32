# Throwback32 root module, design note

Status: Phase 1 spike design, 2026-11-19; Phase 2 additions at the end. Sources read: AOSP `android16-release`
(art, frameworks/base). Phone: OOS 16.0.2.402, SDK 36, ART apex 360910040, KernelSU-Next 3.4.2 (no
metamodule), NeoZygisk + Vector + HMA-OSS, tango32 0.2.10.

## The path, step by step (each step names the source line that makes it work)

1. **Who starts our zygote.** OOS ships `/system_ext/etc/init/init.otranslator.zygote.rc`:
   `service zygote_tango /system/bin/app_process32 -Xzygote /system/bin --zygote --socket-name=zygote_secondary`
   (sockets `zygote_secondary` and `usap_pool_secondary`, `disabled`). Init starts it at `zygote-start` when
   `ro.vendor.oplus.tango_binfmt_misc_support=1`, `ro.vendor.oplus.app32_boost_support=1` and
   `persist.sys.tango_zygote32.start=1` (already 1 on the phone, persisted). OxygenOS has no
   `/system/bin/app_process32`; tango32 adds one. **Our module adds its own `/system/bin/app_process32`**: a
   64-bit launcher (label `zygote_exec`, so init's transition gives domain `zygote`). No init rc change needed.
   Phones without this service: "Other phones" at the end.
2. **What the launcher does.** It execs `/system/bin/tb32_app_process64` (a boot-time copy of the stock
   `app_process64`, label `zygote_exec`) with:
   `-XX:NativeBridge=libtb32nb.so -Xzygote /system/bin --zygote --nice-name=zygote --socket-name=zygote_secondary --abi-list=armeabi-v7a,armeabi`.
   - `app_main.cpp:205-250`: every arg before the parent dir that starts with `-` is a VM option, so ART gets
     `-XX:NativeBridge=` from argv; the global `ro.dalvik.vm.native.bridge` stays `0` (`AndroidRuntime.cpp:1113`
     adds nothing for `0`).
   - `app_main.cpp:313-327`: app_process64 adds `--abi-list=<ro.product.cpu.abilist64>` and then appends the
     remaining args; `ZygoteInit.java:853` keeps the **last** `--abi-list=`, so ours (`armeabi-v7a,armeabi`) wins.
     `abilist64` stays `arm64-v8a`.
   - `--nice-name=zygote` (`app_main.cpp:273`): the name a stock secondary zygote has; zygote64 keeps its name.
   - Why a copy instead of `/system/bin/app_process64`: NeoZygisk injects into every exec of exactly
     `/system/bin/app_process64` (tango32 tier2-notes, NeoZygisk `ptracer/zygote_abi.cpp`). Another path means
     our zygote gets no Zygisk, and NeoZygisk's view of zygote64 is unchanged.
3. **ART loads the bridge in our zygote only.** `Runtime::Init` -> `LoadNativeBridge("libtb32nb.so")`
   (`runtime.cc:2173`, `native_bridge.cc:233`): name must match `[a-zA-Z][a-zA-Z0-9._-]*`, opened with
   `OpenSystemLibrary` (system namespace, `/system/lib64`), `dlsym("NativeBridgeItf")`, then
   `isCompatibleWith(3)`. State `kOpened`. Nothing runs in the zygote besides this dlopen, so `libtb32nb.so`
   only needs libc/libdl/liblog: no threads, no fds (the zygote fd allowlist and single-thread fork check stay
   happy). The translator (`libtb32_runtime.so`) is dlopened only in the app child.
4. **system_server picks our zygote.** `ProcessList` passes `abi=armeabi-v7a` (or `armeabi` for an app whose
   primaryCpuAbi is armeabi), `instructionSet=arm`; `ZygoteProcess.openZygoteSocketIfNeeded`
   (`ZygoteProcess.java:1082-1102`) tries zygote64 (`arm64-v8a`), then `zygote_secondary` (ours,
   `armeabi-v7a,armeabi`): match. Without `armeabi` in the list an armeabi app fails to start with
   "Unsupported zygote ABI: armeabi".
5. **App child.** `SpecializeCommon` (`com_android_internal_os_Zygote.cpp:1930`) sees isa `arm` != `arm64`:
   `PreInitializeNativeBridge` (code cache dir, optional `/proc/cpuinfo` bind from `/system/etc/cpuinfo.arm.txt`;
   failure is only a warning). `ZygoteHooks.postForkChild` (`dalvik_system_ZygoteHooks.cc:428-434`) ->
   `InitializeNativeBridge(env,"arm")` -> our `initialize(runtime_cbs, "<data>/code_cache", "arm")`, then
   `getAppEnv("arm")`: `os.arch=armv7l`, `Build.CPU_ABI=armeabi-v7a`, `CPU_ABI2=armeabi`.
   The app's Java code runs on the 64-bit ART (fast, native); only its JNI libraries are bridged.
6. **Namespaces.** `NativeLoaderNamespace::Create` (`native_loader_namespace.cpp:93-145`) asks
   `isPathSupported(library_path)`; we answer yes for `/lib/arm` and `!/lib/armeabi*` entries, so the class
   loader namespace is bridged: `createNamespace`, `getExportedNamespace("system")`, `linkNamespaces` for system,
   apex, vendor, product public libraries (`library_namespaces.cpp:350-450`). Our namespaces are bookkeeping
   only (the guest linker inside the runtime resolves everything).
7. **Library load.** `OpenNativeLibrary` -> `ns->Load(path)` -> `loadLibraryExt(path, RTLD_NOW, ns)`
   (`native_loader_namespace.cpp:166-182`), outside nativeloader's lock. The runtime starts a `GuestContainer`
   for the app's own APK (same code as the container app: `LoadApk` unpacks the ARMv7 libraries) and opens the
   library asked for with the Android 7 guest linker (`GuestContainer::OpenGuestFile`); the others stay closed
   until the app loads them. The bridge gets the Java VM first (`JniBridge::UseVm`): a library's constructor may
   call Java.
8. **JNI_OnLoad and native methods.** `java_vm_ext.cc:1120` asks `getTrampolineWithJNICallType(handle,
   "JNI_OnLoad")` and calls it with the class loader override set: we return a host function that
   binds the library's `Java_*` exports (`JniBridge::BindExports`) and runs the guest `JNI_OnLoad`. `RegisterNatives` from a bridged namespace
   (`jni_internal.cc:2710`) passes every function pointer through `getTrampolineForFunctionPointer`; ours are
   already host trampolines (JniBridge's arm64 stubs), so we return them unchanged and answer
   `isNativeBridgeFunctionPointer=false`.
9. **Callbacks version: 8** (`native_bridge.cc:121-138`). Android 16 needs >= 3; 7 and 8 are required here
   because `RegisterNatives` in a bridged namespace calls the v7 function-pointer hook.
10. **NativeActivity apps.** `android.app.NativeActivity` loads the app's library through the bridge and asks
    `NativeBridgeGetTrampoline(handle, func_name, nullptr, 0)` for its entry point (`android_app_NativeActivity.cpp`,
    `loadNativeCode_native`); then it calls that entry itself with the platform's `ANativeActivity`. A lookup with
    no shorty that is neither `JNI_OnLoad` nor `Java_*` gets `HostNativeActivityOnCreate` (`tb32_runtime.cpp`). It
    gives the bridge the activity's class loader if no `JNI_OnLoad` did yet, builds the guest's
    own 32-bit `ANativeActivity` and runs the guest entry (`GuestContainer::StartNativeActivity`, the container's
    code), then fills the platform's callback table with host functions that forward each callback to the guest's
    table (`NotifyNative`): lifecycle, focus, window (`SetNativeWindow`, one extra window reference that it gives
    back on destroy), the content rect, configuration, low memory. The guest gets its input queue when the
    platform hands its own over, window or not: older Unity games draw on a view of their own and never get a
    window here. The platform's `AInputQueue` is read on the UI thread's looper and
    each event is copied into the guest's queue (`GuestInputQueue`). A touch is finished as handled at once; a key
    is held until the guest finishes its copy, and gets the guest's answer (`held_keys.h`), so Back that the game
    left alone reaches the activity. After 4 s without an answer it counts as handled, before Android calls the
    app stuck. Saved state is copied out of the guest (`SaveNativeState`) and back in with its `onCreate`.
    `ANativeActivity_finish`, `_setWindowFlags` and `_setWindowFormat` from the guest reach the platform's
    activity (`armbat::SetHostNativeActivity`). `ANativeActivity_showSoftInput` does not: the platform asks for the
    keyboard with a view that never has the focus, and gets none. The guest's call asks with the window's decor.
11. **The early world.** The guest's bionic, linker and lent threads need nothing of the app. A process that loaded
    an app library in its last run (`code_cache/tb32-early-<process>`) boots them from `initialize`, on a thread of
    its own (`GuestContainer::Boot`), while Android binds the app; the first library load takes the world over as
    its main thread. Only app children do this, after the fork: nothing of it is in the zygote. The mark is removed
    before the boot and written again by the library load, so a boot that crashes is not tried again.
12. **`is64Bit`.** `VMRuntime.is64Bit()`, which `Process.is64Bit()` asks, is registered again in the child
    (`host_java.cpp`). It answers false when the app's own class loader called it, directly or through a platform
    class, and true to everyone else: WebView and the framework load 64-bit libraries by it.
13. **Hardware drawing.** A game with `hardwareAccelerated="false"` (Unity's default) gets
    `FLAG_HARDWARE_ACCELERATED` on the window of the activity that is starting when it loads a library. Without it a
    WebView or TextureView video in that window has no picture, and the pages are drawn by the processor. The
    container's window is always hardware drawn.

`debug.armbat.early_start`, `debug.armbat.is64bit` and `debug.armbat.hardware_windows` set to `0` turn 11, 12 and 13
off for one app.

## Props (resetprop -n in post-fs-data; nothing else global)

| Prop | Value | Why |
|---|---|---|
| `ro.vendor.oplus.tango_binfmt_misc_support` | 1 | init trigger for `zygote_tango` |
| `ro.vendor.oplus.app32_boost_support` | 1 | init trigger for `zygote_tango` |
| `ro.product.cpu.abilist32` (+ system/vendor copies) | `armeabi-v7a,armeabi` | PackageManager installs 32-bit APKs |
| `ro.product.cpu.abilist` (+ system/vendor copies) | `arm64-v8a,armeabi-v7a,armeabi` | same |
| `debug.wm.disable_deprecated_abi_dialog` | `true` | no "This is a 32-bit app" box (`AppWarnings`) while the module is on |

Not set (Phase 2 fix): `ro.dalvik.vm.isa.arm=arm64`. `LoadedApk.adjustNativeLibraryPaths` compares that value
with the runtime ISA (`arm64` in every 64-bit process), so 64-bit processes picked the 32-bit libs of 64/32
packages (WebView, Play services) and failed. Without it, dex of `arm` apps is compiled for `arm` and our
64-bit runtime runs it with the JIT (no AOT). Fresh installs were `status=verify` anyway.

Kept stock: `ro.zygote=zygote64`, `ro.product.cpu.abilist64=arm64-v8a`, `ro.dalvik.vm.native.bridge=0`.

## Files placed (self mode overlay, like tango32: tmpfs stage `/mnt/tb32`, source = root tool's name)

- `/system/bin/app_process32` launcher (`zygote_exec`)
- `/system/bin/tb32_app_process64` copy of stock app_process64 made at each boot (`zygote_exec`)
- `/system/lib64/libtb32nb.so` NativeBridgeItf (`system_lib_file`)
- `/system/lib64/libtb32_runtime.so` translator (`system_lib_file`), dlopened in app children only

Source `KSU` (`APatch` on APatch, `magisk` on Magisk; `tb32_root_tool` in `ksu/common.sh` picks it): NeoZygisk
unmounts every mount whose source is the root tool's name (`unmount.cpp`, `mount_source_name`) in zygote64's
namespace for 64-bit apps, so banking apps never see them. A mount under any other name would stay visible.

## Hidden mounts (KernelSU)

KernelSU unmounts, for an app, only what is on its umount list (`kernel/feature/kernel_umount.c`, `mount_list`),
and only while `ksu_module_mounted` is set. It does so in `setresuid` of a zygote child (domain `zygote`), for app
and isolated uids whose profile says "Umount modules". `tb32_hide_mounts` (`ksu/common.sh`) adds our three mounts
(`ksud kernel umount add <mount> -f 2`) and calls `ksud kernel notify-module-mounted`, which a metamodule normally
does. An app child has a mount namespace of its own by then: `SpecializeCommon` makes one before the uid switch
(`MountEmulatedStorage` is forced for a process that needs a native bridge), so the zygote keeps its mounts.

Our second zygote is in domain `zygote` too, so its children lose the mounts before
`ZygoteHooks.postForkChild` calls the bridge's `initialize`. What a child opens from the mounts after its fork:

| File | How it gets it |
|---|---|
| `libtb32nb.so`, `tb32_app_process64` | mapped by the zygote; nothing opens them again |
| `libtb32_runtime.so` | a descriptor, `android_dlopen_ext` with `ANDROID_DLEXT_USE_LIBRARY_FD` |

The zygote cannot just keep that descriptor: at each fork it ends itself when it holds a file that is not on its
list (`fd_utils.cpp`). So `libtb32nb.so` registers `pthread_atfork` handlers: they run inside `fork()`, after that
check; the zygote opens the file, the child inherits it and closes it after the load, the zygote closes its own
before `fork()` returns. Nothing of the runtime is in the zygote, so it costs no memory there. An app zygote
inherits the descriptor the same way (`app_zygote` may use `zygote` descriptors); its isolated children inherit
the loaded library. SELinux: `allow appdomain zygote:fd use` (`app.te`). Where the descriptor fails, `initialize`
opens by name as before.

`/proc/<pid>/maps` keeps the file names. crash_dump runs in the app's namespace and cannot open the files there, so
it reads our ELF images from memory: tombstones hold offsets and BuildIds of our frames, no names.

NeoZygisk turns KernelSU's `kernel_umount` feature off when its daemon starts (`zygiskd/src/main.rs`,
`root_impl/mod.rs`, v2.4) and unmounts by itself, so with it our list does nothing. We do not turn the feature on
again. It takes mounts by source name (`KSU`) from apps with "Umount modules" on, but only in zygotes it injects:
those exec'd as `/system/bin/app_process64` or `app_process32`. Ours runs as `tb32_app_process64`, so 32-bit apps
keep the mounts there. An app with the switch off is put in the root mount namespace and sees every mount.
The descriptor handover is the same in all of these cases. `testapp/webview64` logs which of the three mounts it
sees (`tb32wv64: mounts seen=<n>`).

## Safety

- Bootloop guard from the first install: post-fs-data marks the boot pending, boot-completed clears it; two
  pending boots in a row -> the module touches its own `disable` and does nothing.
- zygote_tango is not `critical`: if our zygote dies, init restarts it; zygote64 and boot are not affected.
- A guest crash (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS, SIGSTKFLT left at SIG_DFL) ends in
  `abort()` with the guest report as the abort message (`SetGuestFatalAbort`, set by `libtb32_runtime.so`): the
  platform's crash_dump writes a tombstone and ActivityManager shows its normal crash box. The container keeps
  its SIGKILL (its own crash watcher reports the death). Before, the module also used SIGKILL, and Android
  relaunched the killed top app at once: a crashing app looped (25 restarts in 27 s).
- tango32 must be disabled while ours is on (same service, same `app_process32` path). Restore steps:
  `README.md`.

## Known gaps after Phase 1 (for Phase 2)

- `Build.SUPPORTED_ABIS` still lists arm64 first in the 32-bit app's Java side (`Process.is64Bit()` is answered since).
- Class loader for guest `FindClass` = context class loader; needs the namespace's own loader.
- A `Java_*` method that `RegisterExports` could not bind (class missing at load time) has no lazy trampoline yet.
- APKs with `extractNativeLibs=false` (`base.apk!/lib/...`): `LoadApk` reads the APK itself, so they should
  work, but Phase 1 tests only the extracted case.
- OnePlus only (init rc of OOS). Since then: "Other phones" at the end.

## Other phones: our own second zygote

Status: December 2026, host tests only; **never run on a phone**. Used when the OnePlus rc file is missing and the
owner said yes in the installer (`own_slot` in the module folder). Sources read: AOSP `android14-release` to
`android17-release`; KernelSU, Magisk, APatch as of December 2026.

**The danger that shapes it.** With a 32-bit ABI announced, system_server needs the second zygote:
`ZygoteProcess.bootCompleted` asks the zygote of `SUPPORTED_32_BIT_ABIS[0]` and throws when it does not answer, and
`ActivityManagerService.finishBooting` calls it before it sets `sys.boot_completed`. No second zygote then means a
phone that never finishes booting. So nothing is announced before the same system version has shown that the zygote
runs:

1. *Trial boot* (after an install, a module update, a system update, or a trial boot that did not complete): files are
   staged, no prop is set. After `sys.boot_completed` `tb32_slot trial` starts the zygote, asks its ABI list, looks
   for our bridge in its maps and stops it. Pass: `slot_ok` =
   `ro.build.fingerprint|ro.build.version.incremental|versionCode`, as post-fs-data read them. Fail: module off.
   A trial that never returns (kernel panic) leaves `trial_pending`, and the next boot turns the module off.
2. *Live boot* (`slot_ok` fits): props in post-fs-data (zygote64 fixes `Build.SUPPORTED_ABIS` when it starts), then
   `tb32_slot run` from service.sh. No answer within 30 s, or 5 quick deaths: the props go back to what they were.
   Before the boot completed the module also turns itself off and restarts zygote64 (`ctl.restart`), so this boot
   ends as a stock one.
   A live boot that hangs or is cut short turns the module off in the very next boot, which is stock: `live_pending`
   is on the disk before the first prop is set, and goes when a live boot completed. A trial never clears it, for it
   says nothing about a boot with the props set. Only the owner turns the module on again, and a trial comes first.
   A battery pulled during a live boot looks the same and ends the same.
3. Three live boots in a row that end within 2 minutes of completing turn the module off too (`live_short`): a phone
   that goes down right after each boot has completed every one of them. Three quick reboots by hand do the same.
4. The guard of two failed boots counts as on OnePlus; what is left for it are the trial boots.

Every mark is synced before the step it guards and goes only after what replaces it is synced; files with content are
written beside the old one and renamed. Storage that takes no mark: nothing is announced. One rough edge: when a root
tool's safe mode turned the module off after a hang, `live_pending` is still there, so the first switch-on in the
manager ends in one stock boot and "off" again; the second one gets its trial (`phone/toggle.sh on` at once).

**What `tb32_slot` does in init's place** (`src/launcher/tb32_slot.c`): the two sockets (`init/util.cpp`
`CreateSocket`: 0660 root:system, `zygote_socket`), zygote64's environment (`BOOTCLASSPATH` and friends, nothing of
the root tool), limits, groups, priority and oom score of `init.zygote64.rc`, domain `zygote` by `attr/exec`. It
starts the zygote again when it dies and when zygote64 restarts. Its second stage runs in the zygote domain and
opens `/dev/null` anew, because apps inherit the zygote's files; it refuses to go on in any other domain.

**Ways compared:**

| Way | Works on | Why not |
|---|---|---|
| **Own supervisor from service.sh** | KernelSU, Magisk, APatch alike | picked: one way for all three, nothing outlives the boot, testable without a phone |
| rc file from the root tool | new KernelSU only (module folder `initrc/`) | Magisk takes rc files only from `overlay.d` in the boot image, APatch has a fixed text; KernelSU keeps its copy in `/metadata` |
| rc file through a fake apex (`ctl.apex_load`, Android 14+) | in theory all | leaves an apex and linker config changes that every app can see |
| Zygisk module | phones with a Zygisk | runs inside zygote64: a fault there takes the whole phone down |
| Child zygote of system_server | none without a hook | needs code in system_server |

**Not solved by it:** root that loads into a running system, and Samsung's early zygote: zygote64 has read the props
before us. The module logs it and stays idle.

## Phase 2 additions

- **Other APKs' native libraries run natively.** The app process is a 64-bit ART that claims the `arm` ISA, so
  WebView and Play services code loaded into it is told to use `armeabi-v7a`. `LoadLibrary` loads the arm64
  build from the same APK instead (`LoadArm64Twin`: one shared linker namespace per APK folder, search path
  the twin's folder plus `/system/lib64`). A plain AArch64 ELF file (`/system/lib64/...`) is dlopened as is.
  `getTrampoline` returns host symbols for these. Only the app's own APK and files outside APKs go to the guest.
- **One copy per guest library.** Code that dlopens the installer's `lib/arm/x.so` by full path (il2cpp does)
  gets the container's copy from the app lib folder (`GuestContainer::SetNativeLibraryDir`, repo patch).
  Before, a second instance loaded with an empty JavaVM global (Firebase crash).
- **Guest `FindClass` falls back to ART's lookup** (repo patch), which uses the loading library's class loader
  inside `JNI_OnLoad` (Play services' DroidGuard library from a DexClassLoader).
- Library class loader for exports (fix 4) and a version script that exports only `tb32_runtime_v1` (fix 5).
- Runtime changes for the module (in `runtime/`): `GuestContainer::SetNativeLibraryDir` and the `FindClass`
  fallback above. The top-level `CMakeLists.txt` adds `module/src` to Android builds (`EXCLUDE_FROM_ALL`).
- **64-bit apps stay unchanged, checked every run.** `testapp/webview64` (64-bit, no native libs) loads WebView
  and runs one line of JavaScript; `tools/webview64-check.sh` wants its PASS line, WebView's 64-bit RELRO and
  oat mapped, none of the 32-bit ones, and 0 "is 32-bit instead of 64-bit" lines. `msoak.sh` runs it before and
  after every game.

## Java fixes

The container app rewrites a guest's Java calls (GuestDex). Here ART runs the installed app as it is, so a fix
for the app's Java side goes in through a seam the platform has. `src/fixes/java` holds the module's side; the
rules themselves are the app's own files (`GuestHttp.java`, `GuestWebView.java`, `FrameRates.java`,
`GuestSurfaces.java`, `ThreadWindows.java`), so both modes follow one source. `src/fixes/build.sh` compiles them into one dex, which
`libtb32_runtime.so` carries.

- **Who gets it.** The packages in `kFixes` (`src/runtime/java_fixes.cpp`), games that play offline, and apps with a library linked against
  OpenGL or Vulkan (`GuestContainer::DrawsItself`), for their windows. Nothing is in the zygote.
- **When.** The listed fixes: when ART makes the first linker namespace for the app (`createNamespace`), inside
  `handleBindApplication` and before the app's code. The windows: when the app's first library loads.
- **How it is loaded.** `InMemoryDexClassLoader` with the boot loader as parent: no file in the app's folders, and
  the app's classes and ours never see each other. It runs on a thread of its own, because ART trusts a JNI
  lookup from a thread without a Java frame (`GetJniAccessContext`, `art/runtime/jni/jni_internal.cc`), so
  hidden API rules do not refuse `URL.handlers` or `ActivityThread.currentApplication`.
- **http.** `java.net.URL.handlers["http"]` is replaced by a handler that opens with the platform's and hands the
  connection to GuestHttp, which also follows a redirect from http to https. Android refuses that one step; every
  other is still its own. Not `URL.setURLStreamHandlerFactory`: a process may call it once, and the game's own call
  would throw. No server is named, but only listed games get it. In the container app every guest does: its dex is
  rewritten anyway. Here an app that needs no fix would load a dex at each start, one that handles such a redirect
  itself would no longer see it, and a live app may look for foreign code in its process.
- **Play offline.** The firewall cuts the game's network, but Android then answers half and half:
  `getActiveNetworkInfo` still names the Wi-Fi, as blocked, while `getActiveNetwork` is null. The InMobi ads in Hill
  Climb Racing take the first as "there is one" and crash on the second. So `ServiceManager.sCache["connectivity"]` is
  replaced by a binder whose local interface gives the app's answers (`OfflineNetwork.java`), those of flight mode.
  The game knows by a property that `ksu/offline.sh` sets.
- **A blocked network.** Android gives the same half and half to a game that is online, while it is off the screen and
  its network is held back. For Hill Climb Racing `getActiveNetworkInfo` then answers null too, as with no network at
  all; every other answer and the game's requests stay Android's, so it hears when the network is back. Only that game:
  another may use the answer without a look.
- **Frame rate.** An activity callback asks the window for the rate and its display mode, 60 unless the user
  picked another.
- **The user's choices** (Play offline, frame rate, Asphalt 8's 60 fps). Root keeps them in its own folder
  (`ksu/offline.sh`, `ksu/choice.sh`) and hands each to the game as a property, `debug.armbat.<name>.<package>`
  (`src/runtime/choice.h`): every app may read `debug.*` and none may set it (`property_contexts`, `domain.te`). So
  root needs no file in a folder the game can write to. A game cannot read `/data/adb`, and root managers hide mounts
  from apps.
- **Surfaces.** An engine that was not ready when Android handed it the surface is told of it again, 1.5, 4 and 10
  seconds later, while the guest has made no EGL window surface (`GuestSurfaces.java`): Spider-Man Unlimited. A view
  that leaves the window without telling `SurfaceView` (Unity 4) is reported to it, or a picture still on its way
  crashes the game: Eyes 2.0.

A new per-game fix: a rule in the app's code, an entry point in `ModuleFixes.java`, a line in `kFixes`, and a case
in `tools/java-fixes-test.sh`.
- **Leaving a game with a window on its own thread.** Since Android 10 `Activity.performStop` waits, with no limit, for
  the thread of each window of the activity. An Apportable game's thread waits for a new surface then, which comes only
  after that: black for good, on a real phone too. From `onActivityPaused` to `onActivityResumed` such windows stand
  under another token in `WindowManagerGlobal.mParams`, so the platform passes them by, and `ThreadWindows` sends them
  the same `setWindowStopped`, with 500 ms for the answer. `runtime/src/jni/platform_windows.cpp` finds the list for
  the app and the module.

## Old-style storage for a game's own folder

A targetSdk 29 app on Android 11 or later is "legacy" for MediaProvider only when its `LEGACY_STORAGE` app op is
allowed and it holds `WRITE_EXTERNAL_STORAGE` (`MediaProvider.isLegacyWrite`). Without it, a file outside the
default folders fails with EPERM (`insertFileIfNecessaryForFuse`), a new top-level folder with EACCES. targetSdk 28
and older are legacy by themselves. From 30 on Android does not give the op, but MediaProvider honours one that is set
up to targetSdk 34 (`LocalCallingIdentity.isLegacyStorageGranted`, Android 16), so root refuses those apps itself.
MediaProvider watches the op and drops its cached identity of the uid on a change, so a running game can use it at once.

- **Seeing the refusal.** `SetGuestRefusedCreateHandler` in the guest kernel: a `mkdir` or an `open` with `O_CREAT`
  that the host refused with EPERM or EACCES. A file that is not there does not count. `storage_access.cpp` acts
  only on shared storage outside `Android/` and MediaProvider's default folders, only when `StorageNote.mayAsk`
  says the op can help (looked at again at later refusals, so a permission granted meanwhile counts), and asks once
  per process. Files made by the app's Java code are not seen.
- **Asking.** One line with the tag `tb32storage` in the crash buffer (`__android_log_buf_write`), repeated for 3 s
  while the game's call waits and is tried again. `crashwatch.sh` follows that tag with its own `logcat`. No new
  daemon and no new door: any app can write that line, and root takes only the pid and uid logd put on it. One look per
  app in 5 s, each in a process of its own.
- **Root's checks** (`storage.sh`): the pid's parent is our zygote, its uid is the sender's and an app's, the uid has
  exactly one package and is no `sharedUserId`, that package is 32-bit (every `primaryCpuAbi` of its dump), targetSdk
  29 or older (every `targetSdk`), and holds the permission for that user (`dumpsys package check-permission`).
- **Abuse.** A 32-bit game in our zygote with the storage permission can ask without a refusal, and gets read and
  write of all shared storage. That is the whole gain: the grant goes to the package of the asking pid, so it
  cannot reach another app, a 64-bit app, another op, or an app without the permission. A pid that was used again
  counts only within the same app. An app that is updated to 64-bit or a newer targetSdk keeps the op until the next boot.
- **Keeping it.** `StorageManagerService` remembers which uids have the op, and the permission sync then keeps it
  (`SoftRestrictedPermissionPolicy.mayAllowExtraAppOp`). At boot that sync may run before the service has read the
  ops and set it to ignore, so `crashwatch.sh` first runs `storage.sh apply`: the listed packages that still pass the
  checks get it again, the others their old mode. The first set races the same sync, hence the check a second later.
- **Taking it back.** Android keeps the op when the module goes, so before the first grant `storage.sh` installs
  `storage-restore.sh` as `/data/adb/service.d/tb32-storage.sh`. With the module off or removed it restores the
  listed modes and deletes itself; a mode that Android did not keep stays listed for the next boot. It covers the
  manager's switch, uninstall and the bootloop guard. `apply` puts this module version's script in the old one's place.

The watcher runs after `sys.boot_completed`, and not in the trial boot of our own second zygote.

## Frame pacing

The panel's rate is Android's choice: a window's request is a preference (`preferredDisplayModeId`), and OxygenOS
ignores it at launch. So the runtime holds a game to its rate on any panel (`runtime/include/armbat/frame_pacing.h`,
the same code as in the app). 60, unless the user's choice names another rate from 30 to 240.

- **When.** Only while `AChoreographer_registerRefreshRateCallback` reports a panel more than 3% faster than the
  game's rate. On a panel that obeys the platform's own refreshes go through.
- **Counting refreshes.** `AChoreographer` and Java's `Choreographer` called from native code run on a timer
  (`timerfd` on the caller's looper) at the game's rate, and `Display.getRefreshRate` read from native code says
  that rate. Not "skip some refreshes": 60 on 90 Hz would come as 11 and 22 ms, and an engine that waits for
  16.7 ms falls to 45 on those (Swappy's `calculateSwapInterval`, Unity).
- **Showing frames.** `eglSwapBuffers`, `vkQueuePresentKHR` and `ANativeWindow_unlockAndPost` wait for the frame's
  turn. GLSurfaceView swaps from Java, past the game's EGL, so `EGLImpl.eglSwapBuffers` gets our native.
- **Not covered.** A game that swaps through `android.opengl.EGL14` from Java or posts to `Choreographer` from its
  own Java code sees the panel's rate there.
- **Log.** `pace: the panel runs at 90.0 Hz, the game at 60.0 Hz: the game gets its own clock`. The switch
  `debug.armbat.frame_pacing` set to 0 turns it off, to compare.

## Crash reports (rooted app)

- **Abort, so the platform sees the crash (0.2.1).** A guest crash ends in `KillGuestProcess`
  (`runtime/src/kernel/guest_signal.cpp`): it logs `signal: guest killed by signal ...` (tag `Armbat`). Up to
  0.2.0 it then sent itself SIGKILL: no tombstone, and Android relaunched the top activity at once (a crash in
  `onCreate` looped). Since 0.2.1 the module runtime calls `SetGuestFatalAbort(true)`, so the same text becomes
  the abort message and the process ends in `abort()`: crash_dump writes a tombstone, ActivityManager records
  `crash-native`, shows its usual dialog and does not relaunch. The module runtime logs to logcat only.
- **Which processes are ours.** `crashwatch.sh` reads `am_proc_start` / `am_proc_died` from the events
  buffer; a started pid whose `PPid` is `init.svc_debug_pid.zygote_tango` is ours. On its death it waits a
  second, then saves `logcat --pid` (main, system, crash) and the matching `ApplicationExitInfo` block
  (retried for 5 s: the record lands after the death event). For a native crash (exit reason 5 or a bionic
  `Fatal signal` line) it also saves the head of the tombstone whose `pid:` line matches, written since the
  process started (up to the memory dumps; the tombstone's own crash_dump log lines carry crash_dump's pid,
  so `logcat --pid` misses them). Ordinary ends (exit-self, low memory, user stop, a swipe) are dropped; Java
  and bionic crashes of the app's 64-bit side are kept too.
- **The app builds the report.** The module keeps raw files only; `RootCrashes.collect` (app, through `su`)
  turns them into the schema-1 `CrashReport` with the same `CrashReportBuilder` and redaction the container
  uses (logcat lines parse like the container's log), then `CrashReports.deliver`: save, notify or auto-send
  as the user chose. Of the tombstone the report keeps the pid, signal, abort message and the crashing
  thread's backtrace (lines marked `tombstone:` at the end of the log), never registers or memory. The
  guest line wins over bionic's `Fatal signal 6 (SIGABRT)` that the abort adds; for a crash in 64-bit code
  the `Fatal signal` line is the crash point and the backtrace the frames. The table `public.crash_reports`
  is unchanged.
- **A log without a crash.** "Does this game work?" can add the log of the game's last run (`WorksLog`, app). The app
  reads it through `su` when the player picks Partly or Doesn't work: the last `am_proc_start` of that package in the
  events buffer gives the pid, then the same `logcat --pid` as `crashwatch.sh`. It is gone after a reboot or once the
  buffer rolled over; the sheet then says there is no log. The module keeps nothing for it.
- **Who can wake the app.** `RootCrashReceiver` is exported only to senders holding `DUMP` (root, shell).
  A forged broadcast could only make the app look at the root-owned folder.
- **How the app finds the module without root.** post-fs-data sets `ro.throwback32.module=<version>` right
  after the bootloop guard (before the tango32 gate). The app reads it (`SystemProperties`, a `default_prop`
  every app may read), or sees `/system/lib64/libtb32nb.so`, or remembers an earlier answer through `su` (a
  module switched off for this boot sets nothing, and its switch must stay reachable). Only then it runs
  `su`; refused: the normal home with the "allow root" banner; module gone: the mark is cleared.

# Developing Throwback32

Notes for people working on the code: how the container works, where it keeps
files, how to build it and where its parts come from. Most of this text is the
armbat README that Throwback32 started from; the user-facing README is
[README.md](README.md).

## How it works

- **One flat 4 GiB arena.** A guest address is a 32-bit offset into it, so
  fastmem works without translating pointers.
- **Real bionic userland.** The guest is not run against a re-implementation of
  libc: `runtime/sysroot` carries the linker, libc, libm, libdl and libstdc++
  from an official `armeabi-v7a` system image, and the container boots them.
- **Syscalls** go through `SVC #0`, Linux ARM EABI, dispatch by `r7`.
- **HLE only where the platform cannot be reused:** JNI, `AAssetManager`, EGL and
  GLES (forwarded to the host driver), `liblog`, `ANativeWindow`, OpenSLES.
  Guest libraries importing them get trampolines that trap into the container by
  symbol name.
- **Input** is a `MotionEvent` pass-through: the decor view is scaled to the
  guest surface, and the framework translates window to guest pixels per pointer,
  keeping id, action index, pressure and time.
- **ELF32 loader** handles segments, `DT_NEEDED`, `dlopen`/`dlsym`, ARM
  relocations (`R_ARM_RELATIVE`, `ABS32`, `GLOB_DAT`, `JUMP_SLOT`, `PREL31`) and
  `DT_INIT_ARRAY`.

The single real acceptance test is Minecraft 1.2.0.81 (`com.mojang.minecraftpe`):
menu, world creation and loading, rendering, playable frame rate, multitouch. The
synthetic suites under `tests/` are a development aid, not proof.

## Screenshots

|                     N.O.V.A. 3                     |                      The Sims 3                      |
|:--------------------------------------------------:|:----------------------------------------------------:|
| ![N.O.V.A. 3](screenshots/nova3.jpg)               | ![The Sims 3](screenshots/sims3.jpg)                 |

|                     Subway Surfers                     |                     Minecraft                      |
|:------------------------------------------------------:|:--------------------------------------------------:|
| ![Subway Surfers](screenshots/subway.jpg)              | ![Minecraft](screenshots/minecraft.jpg)            |

## Device requirements

- Android 12 (API 31) or newer on `arm64-v8a`. The device may have no 32-bit ABI
  at all; that is the case the container exists for.
- A GPU whose driver exposes EGL and GLES 2.0 or newer; rendering is forwarded to
  the host driver.
- "All files access" granted to the app: the library, a game's data and its
  expansion files live under shared storage.
- Only 32-bit ARMv7 (`armeabi-v7a`) archives are supported. For now.

## Permissions

An imported archive is never installed, so its manifest does not belong to any
installed package. The guest runs under the container's package name and asks the
platform about itself, and the answer comes from the container's own manifest.
That is why the manifest declares the union of what ARMv7-era archives ask for:
network, phone state, location, camera, microphone, Wi-Fi, Bluetooth, storage and
the rest. A permission the container does not declare cannot be granted to a
guest at all.

Nothing is asked at startup. Before a guest leaves the launcher, the container
intersects the archive's permissions with its own, drops the ones it already
holds, and requests the dangerous remainder in one dialog. The guest cannot ask
for itself: a permission dialog belongs to a real activity and a real
`ActivityThread`, so a guest waiting for one would wait forever. Afterwards the
guest's own `checkPermission` calls see the platform's answer.

Only the intersection goes into the request. The framework refuses a batch that
contains a name the package does not declare, and refuses the whole batch with
it, so a camera permission the container never declared would silently deny the
phone-state request next to it. Names outside the intersection are logged once
and stay denied, exactly as for a package that never declared them.

Storage is the exception. `READ`/`WRITE_EXTERNAL_STORAGE` are capped by target SDK
on current releases and are answered "denied" to every application, which stops
an old archive at its own permission screen. The container needs all files access
anyway, because the library, a game's data and its expansion files live on shared
storage, so the guest is answered from that grant and the two legacy names are
not requested at all.

## Where files live

The container keeps everything under one folder on shared storage: `armbat` in
the root of the user storage, `/sdcard/armbat` on most devices. A private app
directory would not do, because imported APKs, saves and expansion files have to
be reachable from a file manager. The same folder is what the guest sees as its
own `/sdcard`.

```
/sdcard/armbat/
  logs/                            runtime and guest log files
  <package>-<version>.apk          imported archives
  Android/data/<package>/
    files/                         Context.getFilesDir()
    cache/                         Context.getCacheDir()
    databases/                     SQLite databases
    shared_prefs/                  SharedPreferences
    external/files/                Context.getExternalFilesDir()
    external/cache/                Context.getExternalCacheDir()
  Android/obb/<package>/           expansion files, main.*.obb and patch.*.obb
```

An imported archive is stored as `<packageName>-<versionName>.apk`, for example
`com.mojang.minecraftpe-1.2.0.81.apk`. Importing another version of the same
package deletes the previous file, so the library keeps one copy per package. An
APK copied into the folder by hand is picked up as well.

Data can be put in place before the first launch: these directories are created
when the archive is imported, and again whenever the guest asks for one. An obb
only has to be copied into `Android/obb/<package>/`, a save into `files/` or
`external/files/`.

Without "all files access" the folder cannot be read and the library stays empty
until the grant is given.

Debug builds also accept a folder that needs no grant: if
`/sdcard/Android/data/dev.armbat.debug/files/armbat` exists and all files access
is not granted, the whole tree above lives there instead. The app has to create
it itself: starting it with `am start -n dev.armbat.debug/dev.armbat.MainActivity
-e import <apk path> -e launch <package>` makes the folder, imports the archive
and starts it. Debug builds also log to
`/sdcard/Android/data/dev.armbat.debug/files/logs` (the app's log plus its own
logcat). Uninstalling the app removes both. `tools/phone/selftest.sh` uses this.
`tools/phone/app-sweep.sh` imports and runs a folder of APK sets this way, one
app after another (90 s each, safe first-run taps only), and writes one CSV row
per app; `tools/phone/app-sweep-summary.py` turns the CSV into a table.

### Saved translations

The JIT keeps the blocks it translates in one file per game, and the next launch
loads a block from there instead of translating it again. The file is
`translations/<package>-f<n>l<n>n<n>c<n>.tb32code` in the code cache of the
process that runs the game: `/data/user/0/<app>/code_cache/` for the container,
the game's own `/data/user/0/<package>/code_cache/` under the root module. The
four digits are the JIT settings the blocks were made with. Android empties
`code_cache` when the app is updated. The file header holds the runtime
library's GNU build id: a different build empties the file and starts over.
Each block carries a hash of the guest code it came from and is loaded only
when the code at its address hashes the same, so the game's libraries are
opened at the same guest address every launch (`SetGuestLibraryZone`).

File format (version 2, `common/saved_code.cpp`): a 32-byte header (magic,
format version, build id), then one record per block, appended. A record head
is 16 bytes: the block's guest descriptor, a crc32 of the body and the body's
length. The body is the block on its own, compressed with LZ4
(`third_party/lz4`): the bookkeeping as varints (offsets as deltas,
descriptors as the difference from the block's own), then the host code
words. Words the loading JIT links again (branches to the dispatcher, the
memory helpers and other blocks) are saved as 0: they point into the maker's
code cache, so they differ in every block and would not compress. Blocks are
small and alike, so each file has one dictionary: the first 64 KB of blocks a
new file gets go into a record of their own, and every later block is
compressed against it. Opening reads only the record heads; a block is
decompressed when a JIT asks for it, so blocks load on demand and one bad
record costs only that block. A file of another format version or build id
is emptied and started over. zlib was the first choice (Android ships it),
but inflating one small block cost about 9 µs on the build machine against
0.1 µs for LZ4, and a second launch reads some 300,000 blocks.

Limits: a file stops growing at 256 MB, and all games' files together stay
under 1 GB, least recently played dropped first (a file's time is set when
its game opens it; a file a running game holds stays).
- Container: every game's file sits in the app's own folder. When a game
  starts, the runtime deletes other games' files there until they and a full
  file of this game fit in 1 GB.
- Root module: each game's file is in that game's own code cache, so a game
  can't see the others. `module/ksu/savedtrim.sh` trims across them: the
  crash watcher (`crashwatch.sh`) runs it in the background once at its
  start and after each exit of one of our processes. It touches only
  `/data/user/*/*/code_cache/translations/*.tb32code`, skips a file whose
  game runs (`pidof`) or that a runtime holds (`flock -n`), and runs one at
  a time (guard directory `savedtrim.run` in the module's state folder).
  Fake-phone tests: `module/tools/fakeenv-test.sh` (`savedtrim`,
  `crashwatch-trim`).

One process uses a file at a time (`flock`); a second
process of the same app runs without one. A file that can't be opened or
written means no saved translations, nothing else. The switch
`debug.armbat.savedcode` (in the container a file in the switch folder, see
`tools/phone/launchbench.sh`; under the root module only the system property
of that name):
`0` turns it off, `verify` loads nothing and compares each fresh translation
with its saved copy (`saved_verify_mismatch` in the `bench:` line must stay 0;
the first 12 mismatches are logged as `saved verify mismatch:` lines). The
Dynarmic side is `patches/dynarmic/0029-arm64-saved-translations.patch`,
`0030-saved-translations-one-process-per-file.patch` and
`0031-saved-translations-smaller-records.patch`.

## Build requirements

JDK 21, Android SDK with NDK 29.0.13113456 and CMake 3.31.6, Python 3.8+. NDK and
build-tools versions are pinned in `app/build.gradle.kts`; Gradle finds them
through the SDK.

## Build

Submodules are required: Dynarmic (a fork), Boost and the guest bionic sysroot.

```bash
git clone https://github.com/Khang5687/throwback32.git
cd throwback32
git submodule update --init

./gradlew :app:assembleRelease
```

The APK is written to `app/build/outputs/apk/release/app-release.apk`. Set
`versionCode`/`versionName` in `app/build.gradle.kts`; the runtime reports the
same number in its first log line, there is no second copy in C++.

### CLI build

The self-test suites are cross-compiled and meant to run on the device:

```bash
export ANDROID_NDK_ROOT=<sdk>/ndk/29.0.13113456
export ARMBAT_NINJA=<sdk>/cmake/3.31.6/bin/ninja
cmake --preset arm64
cmake --build --preset arm64
```

The binaries land in `build/arm64/tests/`. The suites and their fixtures (guest
libraries, test APKs, libc++) are not part of the APK build. To get the in-app
`Native.runSelfTest` entry point, configure with `-DARMBAT_SELFTEST_IN_APK=ON`.

## Repository layout

```
app/                  Kotlin/Compose UI and the launcher that owns the window,
                      EGL surface, input and orientation
platform/             android.app.NativeActivity compiled and dexed for the guest
runtime/
  include/armbat/     public headers: arena, A32Machine, loader, reports
  src/bionic/         start-up stack and the kuser helper page
  src/cpu/            arena and the Dynarmic wrapper
  src/heap/           guest malloc/free/calloc/realloc
  src/hle/            host implementations of platform imports
  src/kernel/         Linux ARM syscalls and guest memory
  src/loader/         ELF32: segments, dynamic section, relocations, dlopen
  src/jni/            JNI bridge and the Java-facing entry points
  src/runtime/        container, threads, watchdog, crash handler
  src/selftest/       JIT and loader suites
  sysroot/            bionic-sysroot submodule: guest linker, libc, libm, ...
tests/guest/          ARMv7 test program, native test libraries, baseline
tools/                generators, log analysis, APK packaging
third_party/          dynarmic and boost submodules
```

## Dynarmic fork

The JIT fixes (FPSR at run boundaries, whole-register `VLD1`/`VST1`, `VADDHN`,
and others) live as commits in `https://github.com/dima-xd/dynarmic`, pulled in as
the `third_party/dynarmic` submodule.

## Guest sysroot provenance

`runtime/sysroot` is not built by Armbat. It is a submodule pinned to a commit of
`dima-xd/bionic-sysroot`, which holds `linker`, `libc`, `libm`, `libdl`, `libc++`,
`libstdc++` and `libz` copied byte for byte out of the official Android 7.0
`armeabi-v7a` system image `system-images;android-24;default;armeabi-v7a`
(package `armeabi-v7a-24_r07.zip`, SHA-1
`3454546b4eed2d6c3dd06d47757d6da9f4176033`). The reproduction script lives at
`runtime/sysroot/tools/fetch-sysroot.ps1`; it verifies that archive and extracts
the files with `debugfs`. `runtime/sysroot/CHECKSUMS.txt` pins every extracted
file. All of it is AOSP bionic under Apache-2.0; see `NOTICE`.

Building these libraries from AOSP sources for `armeabi-v7a` API 24 is the
planned next step. Until then the pinned official image is the source of truth,
and no binary in this repository comes from anywhere else.

## Bundled components

Bundled components keep their own terms: Dynarmic is 0BSD, Boost comes from
`Vita3K/ext-boost` (BSL-1.0), and `runtime/sysroot` is AOSP bionic (Apache-2.0),
copied byte for byte from the Android 7.0 `armeabi-v7a` system image. All
submodules are pinned to commits; `NOTICE` lists them. The licence of the whole
work is in [LICENSING.md](LICENSING.md).

# Host test build (x86_64 and aarch64 Linux)

The runtime also builds for the x86_64 Linux build machine, on Dynarmic's x64
backend, so the headless native tests run there at full speed and under
sanitizers, with no phone. On an aarch64 Linux machine the same build uses
Dynarmic's arm64 backend, the one the phone runs.

```bash
tools/host/run-tests.sh            # asan and tsan, every test
tools/host/run-tests.sh tsan icu   # one flavour, one test
tools/host/run-tests.sh plain      # no sanitizer, full speed
tools/host/run-tests.sh plain guest-file prop-library_order   # builds and runs only these
```

It builds only the programs the named tests need. While you change the core,
name the tests that cover the change; run the whole set once, at the end.

It prints one `PASS` or `FAIL` line per test and flavour and exits non-zero
when any failed. A run fails when the test exits non-zero or its sanitizer
reports anything. Each run's full output is in
`build/host-<x64|arm64>-<flavour>/host-tests/<test>.log`.

## Thread ids above 65535

32-bit bionic stores a mutex owner's thread id in 16 bits (bionic
`docs/32-bit-abi.md`, "pthread_mutex_t is too small for large pids"). A
guest thread whose host tid is 65536 or more hangs in its first recursive
mutex: on the build machine (`pid_max` 4194304) the guest hung in
`jemalloc_constructor` before `main`. Phones keep `pid_max` small, so this is
a host-only limit.

So when `/proc/sys/kernel/pid_max` is above 65535, `run-tests.sh` runs each
test in a Docker container: its own PID namespace (tids start at 1), the
host's `/usr` mounted read-only over `ubuntu:24.04` (`ARMBAT_HOST_IMAGE`), the
repo mounted at the same path, your uid. `ARMBAT_HOST_PIDNS=docker|none`
forces the choice. A test run by hand outside the script needs the same.

## Flavours

| Preset | Sanitizers | Build dir |
| --- | --- | --- |
| `host-x64-asan` | AddressSanitizer + UndefinedBehaviorSanitizer | `build/host-x64-asan` |
| `host-x64-tsan` | ThreadSanitizer | `build/host-x64-tsan` |
| `host-x64-plain` | none | `build/host-x64-plain` |
| `host-arm64-asan`, `-tsan`, `-plain` | the same three, for an aarch64 machine | `build/host-arm64-*` |

Both sanitizers instrument Dynarmic too. The plain build has function names and
line numbers only (`-g1`), so a test program is small; for variables in gdb use
a sanitizer build. By hand:

```bash
export ANDROID_NDK_ROOT=~/Android/Sdk/ndk/29.0.13113456
export ARMBAT_NINJA=~/Android/Sdk/cmake/3.31.6/bin/ninja
~/Android/Sdk/cmake/3.31.6/bin/cmake --preset host-x64-asan
~/Android/Sdk/cmake/3.31.6/bin/cmake --build --preset host-x64-asan
```

## On an aarch64 machine

The NDK does not run on aarch64 Linux, so the guest side (the ARMv7 libraries,
ICU, the test APKs) is built on an x86_64 machine and brought over:

```bash
# x86_64, with the NDK
cmake --preset host-x64-plain
cmake --build --preset host-x64-plain --target tb32_guest_bundle
# aarch64: unpack build/host-x64-plain/tb32-guest.tar.gz into a folder, then
export ARMBAT_GUEST_PREBUILT=/path/to/that/folder
tools/host/run-tests.sh plain
```

Both sides must come from the same commit. `ARMBAT_GUEST_PREBUILT` works on
x86_64 too: no NDK is needed there then.

`.github/workflows/arm64.yml` does all of it on GitHub's free ARM machines (by
hand, or on a push to a branch `x100/**` or `test/**`): the tests in three
flavours, the A32 difftest (`tests/difftest`) on the CPU itself instead of under
qemu-user, and the CPU speed tests (`tools/bench/arm64_bench.py`).
`tools/host/ci-arm64-setup.sh` prepares such a machine: ninja and zlib,
`kernel.pid_max=65535` instead of Docker, the ICU data file at the phone's
path. It changes the machine it runs on; do not use it on your own.

## Tests

| Name | What runs |
| --- | --- |
| `selftest` | `armbat-selftest`: the JIT and loader suites |
| `t32hard` | `throwback32-run bench/tb32-t32hard.apk` |
| `thread-churn` | `tb32-thread-churn bench/tb32-threadchurn.apk` (2000 threads, 10000 in `plain`; `ARMBAT_HOST_THREADS`) |
| `guest-file` | `tb32-guest-file` on `bench/sysload` |
| `late-library` | `tb32-late-library bench/tb32-sysload-late.apk` on `bench/sysload` |
| `icu` | `throwback32-run bench/tb32-icu.apk` |
| `newer` | `throwback32-run bench/tb32-newer.apk`: a library built for API 35. Calls newer than Android 7 work; the ones the container refuses answer an error to a strong import and are absent for `dlsym`, `dlopen` and weak imports |
| `exclusive-aba` | `tb32-exclusive-aba 8 20000 8` |
| `unix-socket` | `throwback32-run bench/tb32-unixsock.apk`: a too-long AF_UNIX socket name in the guest's data tree; its node goes to `<cache dir>/../sockets` |
| `fifo` | `throwback32-run bench/tb32-fifo.apk`: a Realm-style FIFO in the guest's data tree; its node goes to `<cache dir>/../fifos` |
| `tmpfile` | `throwback32-run bench/tb32-tmpfile.apk`: the guest's `$TMPDIR` is its cache directory, `tmpfile()` opens there, `utime`/`futimens` set a file's times |
| `syscalls` | `throwback32-run bench/tb32-syscalls.apk`: system calls by their 32-bit ARM numbers (timerfd, eventfd, fallocate, preadv, sendmmsg, sendfile, ids, clocks), each checked by what it does |
| `mapshared` | `throwback32-run bench/tb32-mapshared.apk`: `MAP_SHARED` files as SQLite's WAL index, MMKV and LMDB use them: one set of pages for every view and for `read()`, a file that grows under a longer view, `SIGBUS` past its end |
| `names` | `throwback32-run bench/tb32-names.apk`: `getaddrinfo()` and `gethostbyname()` keep bionic's rules (a name is not an address, service names, null host), with no network |
| `oldlocks` | `throwback32-run bench/tb32-oldlocks.apk`: six threads each add through the kernel helpers `__kuser_cmpxchg` and `__kuser_cmpxchg64` (carry flag only) and under `SWP`/`SWPB` spin locks with CP15 barriers; the totals must be exact |
| `log-ring` | `tb32-log-ring <cache dir>`: eight threads flood the log until it drops records; a record written after the writer caught up must reach `current.log` |
| `crash-record` | `tb32-crash-record`: a guest and the host die in each way the app reports; checks the record each leaves. Turns core dumps off for itself |
| `guest-pages` | `tb32-guest-pages [rounds]`: mmap, munmap, mprotect, mremap, brk and shared files with 4 KiB guest pages on 4 KiB and on emulated 16 KiB host pages |
| `texture-decode` | `tb32-texture-decode-test`: PVRTC, ATC and S3TC blocks and images with known pixels |
| `shader-repair` | `tb32-shader-repair-test`: the two ES 1.00 shader repairs, shaders that must stay as they are, and uniform start values: read, merged and set on a fake driver |
| `frame-pacing` | `tb32-frame-pacing-test`: three kinds of 60 fps game on simulated panels of 48 to 165 Hz: 60 frames a second and never more on a faster panel, not one frame moved on a panel that obeys |
| `library-stamps` | `tb32-library-stamps`: when an unpacked library may be used again and when it is unpacked fresh |
| `linked-archive` | `tb32-linked-archive <any-guest.apk> <cache> [folder]`: a guest started through a link to a picked file keeps reading its archive while the link moves to the library's copy and the picked file goes |
| `network-off` | `tb32-network-off`: with "Play offline" on, outside addresses and names are refused in the guest kernel, and this machine itself still answers |
| `crossing` | `tb32-crossing-bench <tb32-crossing.apk> <cache> [calls] [threads]`: what one guest call into host code costs (GLES draw, JNI, memcpy, mutex); fails on a wrong answer |

Under ASan, `thread-churn` runs with `quarantine_size_mb=0`: ASan's quarantine
of freed memory otherwise fills over the 2000 threads and reads as RSS growth
to the test's `rss_flat` check. Under TSan, and under ASan on aarch64, that
check always passes, because the RSS holds the sanitizer's own memory; the
`plain` run is the one that measures. Expect about 10 minutes for it under ASan and
5 under TSan (30 s plain).

## Teardown

The test tools end with `_Exit` after their last line and never destroy their
container: its platform threads (96, parked in `libarmbat_attach.so`) are
still in guest code, and a destroyed container under them is a
use-after-free (ASan), a race with `operator delete` (TSan), or the phone's
`FORTIFY: pthread_mutex_lock called on a destroyed mutex`. The app never
destroys its container either. So these tests do not check container
teardown.

## TSan suppressions

`tools/host/tsan.supp` hides one thing: the container's watchdog thread reads
running machines (pc, busy flag, halt reason, JIT sample) without a lock, on
purpose. Every other report counts.

## How it is built

- Host side: the system gcc/g++ (it ships the sanitizer runtimes; the NDK's
  clang has none for x86_64 Linux). `ARMBAT_HOST_BUILD` is on when CMake
  configures for x86_64 Linux without the NDK toolchain file.
- Guest side: unchanged. The ARMv7 libraries, the sysroot
  (`runtime/sysroot`), ICU and the test APKs are built by the NDK's clang
  (`ARMBAT_GUEST_CC`/`ARMBAT_GUEST_CXX`), so `ANDROID_NDK` must be set, or
  copied from `ARMBAT_GUEST_PREBUILT`. In `runtime/CMakeLists.txt` a command
  that runs an NDK tool goes through `tb32_guest_command`: that is what puts its
  output in the bundle.
- Android-only calls go to `runtime/host`: liblog writes to stderr
  (`ARMBAT_HOST_LOGCAT=V|D|I|W|E` sets the level), fdsan owns no
  descriptor, the system properties are a small fixed table, and `jni.h` is
  the NDK's own.
- Left out: the forwarders to Android's own libraries (GLES core, Vulkan,
  camera, media, OpenSL ES, looper and sensors, configuration and
  choreographer, hardware buffers), and the app's JNI libraries.
- Dynarmic: patch `0023` gives the x64 backend the arm64 backend's exclusive
  monitor (a STREX ends every other core's reservation, so ABA is caught) and
  the undefined-instruction trap for an uninstalled coprocessor (`0015`).
- Signals: the runtime and Dynarmic own SIGSEGV and SIGBUS (fastmem, guest
  faults), so the default `ASAN_OPTIONS` hand them over
  (`handle_segv=0:handle_sigbus=0:allow_user_segv_handler=1`). Dynarmic's x64
  fault handler installs its own 2 MiB `sigaltstack`; without
  `use_sigaltstack=0` ASan tries to unmap it at thread exit and aborts.
- Each test runs with `TMPDIR` set to its own cache folder; the selftest's
  file syscalls need it (on the phone they use `/data/local/tmp`).
- ICU data: the guest's ICU reads `icudt76l.dat` from the phone's
  `/apex/com.android.i18n/etc/icu`. The container mounts the upstream ICU
  source's own copy there (`build/host-x64-*/runtime/icu4c_source-prefix/
  src/icu4c_source/source/data/in`).
- TSan: runs under `setarch -R` (gcc 13's TSan fails with "unexpected memory
  mapping" under the kernel's full mmap randomisation). The memory callbacks'
  guest-memory accessors (`A32Machine` `Read`/`Write`, and the same in
  `tb32-exclusive-aba`) are built without TSan instrumentation: a race
  between guest threads on guest memory is the guest's own, races on the
  phone too, and the JIT's fastmem accesses are invisible to TSan anyway.

## What it cannot test

- On x86_64: the arm64 JIT backend. The host runs Dynarmic's x64 backend: the
  same A32 frontend and IR, other code generation, fastmem and exclusive monitor
  code. A bug in `backend/arm64` shows only on aarch64 or on the device.
- On an aarch64 server: a phone's CPU cores. The code the JIT makes is the
  same, its speed is not; and Android's own kernel settings are missing.
- The GPU, audio, camera, media and input paths: their forwarders are not
  built.
- The Java side (the app, the guest's Java framework, JNI from Java).
- Android's own behaviour: bionic as the host libc, seccomp, SELinux,
  fdsan, the device's page size and memory pressure.

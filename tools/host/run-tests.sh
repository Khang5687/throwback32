#!/usr/bin/env bash
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Builds the host flavours of the runtime (x86_64, or aarch64 on an aarch64
# machine) and runs the headless tests in them, one line of PASS/FAIL per test
# and flavour (tools/host/README.md).
#
#   tools/host/run-tests.sh [plain|asan|tsan|all] [test ...]
#
# all: asan and tsan. plain: no sanitizer, full speed.
#
# Tests: selftest t32hard thread-churn guest-file late-library icu newer oldmedia exclusive-aba unix-socket fifo tmpfile syscalls mapshared names structcopy oldlocks
# log-ring crash-record texture-decode shader-repair frame-pacing guest-pages library-stamps linked-archive network-off refused-create crossing, and prop-<name>
# for each tests/property/<name>.cpp (default: all). Only the programs of the named tests are built. A test fails when
# it exits non-zero or when its sanitizer reports
# anything; the full output of each run is in build/host-<x64|arm64>-<flavour>/
# host-tests/<test>.log. Exit status: 0 when every run passed.
#
# Needs: gcc/g++ with libasan/libubsan/libtsan, the NDK (ANDROID_NDK_ROOT,
# default ~/Android/Sdk/ndk/29.0.13113456), CMake 3.22+ and Ninja
# (ARMBAT_CMAKE / ARMBAT_NINJA, default: the SDK's newest cmake, else PATH).
# With ARMBAT_GUEST_PREBUILT (the folder tb32-guest.tar.gz was unpacked in, the
# only way on aarch64) no NDK is needed.
# ARMBAT_HOST_BUILD_PREFIX (for example "heavy") is put before the build
# commands; ARMBAT_HOST_THREADS sets the thread-churn thread count (default
# 2000, the device test's 10000 is slow under TSan). ARMBAT_HOST_SECONDS is the
# time limit of one test (default 1800; under TSan t32hard and thread-churn need
# more than 500). TB32_PROP_SEEDS=1:3 runs three cases of each property that has
# more than one: a test that starts many games (prop-library_order: 55 starts of
# 15 s and up to 1.8 GB each under ASan) needs a quarter of an hour without it.
#
# Thread ids: 32-bit bionic keeps a mutex owner's tid in 16 bits, so a guest
# thread whose tid is 65536 or more hangs in its first recursive mutex
# (bionic docs/32-bit-abi.md). Phones keep pid_max small; build machines often
# do not. When /proc/sys/kernel/pid_max is above 65535 each test runs in a
# Docker container (its own PID namespace, the host's /usr mounted read-only,
# image ARMBAT_HOST_IMAGE, default ubuntu:24.04). ARMBAT_HOST_PIDNS=docker
# forces that, =none runs on the host anyway.
set -u
# A crashing test must not leave a core dump: guests reserve gigabytes, one dump is about 15 GB. The container
# below needs its own limit.
ulimit -c 0

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
flavour=${1:-all}
[[ $# -gt 0 ]] && shift
case "$flavour" in
plain) flavours=(plain) ;;
asan) flavours=(asan) ;;
tsan) flavours=(tsan) ;;
all) flavours=(asan tsan) ;;
*)
    echo "usage: $0 [plain|asan|tsan|all] [test ...]" >&2
    exit 2
    ;;
esac
case "$(uname -m)" in
aarch64 | arm64) arch=arm64 ;;
*) arch=x64 ;;
esac
all_tests=(selftest t32hard thread-churn guest-file late-library icu newer oldmedia exclusive-aba unix-socket fifo tmpfile syscalls mapshared names structcopy oldlocks
    log-ring crash-record texture-decode shader-repair frame-pacing guest-pages library-stamps linked-archive network-off refused-create crossing)
for source in "$root"/tests/property/*.cpp; do
    all_tests+=("prop-$(basename "$source" .cpp)")
done
if [[ $# -gt 0 ]]; then
    tests=("$@")
else
    tests=("${all_tests[@]}")
fi
for test in "${tests[@]}"; do
    if [[ " ${all_tests[*]} " != *" $test "* ]]; then
        echo "unknown test: $test (one of: ${all_tests[*]})" >&2
        exit 2
    fi
done

# The programs the chosen tests run, and nothing else: every program holds its own copy of the core, so
# building all of them after a small change in the core writes gigabytes.
programs=()
for test in "${tests[@]}"; do
    case "$test" in
    selftest) programs+=(armbat-selftest) ;;
    t32hard | icu | newer | oldmedia | unix-socket | fifo | tmpfile | syscalls | mapshared | names | structcopy | oldlocks)
        programs+=(throwback32-run) ;;
    texture-decode | shader-repair | frame-pacing) programs+=("tb32-$test-test") ;;
    crossing) programs+=(tb32-crossing-bench) ;;
    *) programs+=("tb32-$test") ;;
    esac
done

export ARMBAT_GUEST_PREBUILT=${ARMBAT_GUEST_PREBUILT:-}
export ANDROID_NDK_ROOT=${ANDROID_NDK_ROOT:-$HOME/Android/Sdk/ndk/29.0.13113456}
if [[ -z $ARMBAT_GUEST_PREBUILT && ! -f $ANDROID_NDK_ROOT/build/cmake/android.toolchain.cmake ]]; then
    echo "no NDK at $ANDROID_NDK_ROOT (set ANDROID_NDK_ROOT)" >&2
    exit 2
fi
cmake=${ARMBAT_CMAKE:-}
if [[ -z $cmake ]]; then
    sdk_cmake=$(ls -d "$HOME"/Android/Sdk/cmake/*/bin/cmake 2>/dev/null | sort -V | tail -1)
    cmake=${sdk_cmake:-$(command -v cmake)}
fi
export ARMBAT_NINJA=${ARMBAT_NINJA:-}
if [[ -z $ARMBAT_NINJA ]]; then
    if [[ -x $(dirname "$cmake")/ninja ]]; then
        ARMBAT_NINJA=$(dirname "$cmake")/ninja
    else
        ARMBAT_NINJA=$(command -v ninja)
    fi
fi
read -r -a prefix <<<"${ARMBAT_HOST_BUILD_PREFIX:-}"
threads=${ARMBAT_HOST_THREADS:-2000}
limit=${ARMBAT_HOST_SECONDS:-1800}

pidns=${ARMBAT_HOST_PIDNS:-auto}
if [[ $pidns == auto ]]; then
    pidns=none
    if (($(cat /proc/sys/kernel/pid_max) > 65535)); then
        pidns=docker
    fi
fi
image=${ARMBAT_HOST_IMAGE:-ubuntu:24.04}
if [[ $pidns == docker ]] && ! docker image inspect "$image" >/dev/null 2>&1 &&
    ! docker pull -q "$image" >/dev/null; then
    echo "pid_max is above 65535 and Docker cannot run $image; guest threads would" >&2
    echo "hang (see the header). Set ARMBAT_HOST_IMAGE, or ARMBAT_HOST_PIDNS=none." >&2
    exit 2
fi

# Runs one test command, in its own PID namespace when needed. Sanitizer and
# log settings pass through. `timeout` runs inside the container, as its PID 1
# (Docker's --init lives under the /usr this mounts over), so it stops the
# test, not just the Docker client, and the test itself is not PID 1.
# The guest's ICU reads its data from the phone's
# /apex/com.android.i18n/etc/icu (ICU_DATA); the container mounts the upstream
# ICU source's own icudt<NN>l.dat there, so the icu test's collator and break
# iterator have data. Without the container they report U_FILE_ACCESS_ERROR.
run_test() {
    if [[ $pidns == docker ]]; then
        local icu_data=$build/runtime/icu4c_source-prefix/src/icu4c_source/source/data/in
        docker run --rm --user "$(id -u):$(id -g)" \
            --security-opt seccomp=unconfined --ulimit core=0 \
            -v /usr:/usr:ro -v "$root:$root" -w "$root" \
            -v "$icu_data:/apex/com.android.i18n/etc/icu:ro" \
            -e ASAN_OPTIONS -e UBSAN_OPTIONS -e TSAN_OPTIONS -e TMPDIR -e ARMBAT_HOST_LOGCAT \
            -e TB32_PROP_SEEDS \
            "$image" timeout -k 10 "$limit" "${norandom[@]}" "$@"
    else
        timeout -k 10 "$limit" "${norandom[@]}" "$@"
    fi
}

# The runtime and Dynarmic handle SIGSEGV/SIGBUS themselves (fastmem, guest
# faults), so the sanitizers leave those signals alone. Dynarmic installs its
# own sigaltstack, which ASan would otherwise try to unmap at thread exit.
# Leaks are not checked, threads neither: the guest arena, the JIT caches and
# their writer live until exit.
# UBSan reports and keeps going; ASan stops at its first report.
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:handle_segv=0:handle_sigbus=0:handle_sigfpe=0:allow_user_segv_handler=1:use_sigaltstack=0}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=0}
export TSAN_OPTIONS=${TSAN_OPTIONS:-halt_on_error=0:report_thread_leaks=0:report_signal_unsafe=0:second_deadlock_stack=1:suppressions=$root/tools/host/tsan.supp}

# One count per sanitizer report, so a log can be judged without reading it.
# A report's first line, not its SUMMARY: a report from a thread that is still
# running when the process exits is cut off before its SUMMARY.
findings() {
    grep -cE '^==[0-9]+==ERROR: AddressSanitizer|^WARNING: ThreadSanitizer|: runtime error: ' "$1"
}

failed=0
for f in "${flavours[@]}"; do
    preset=host-$arch-$f
    build=$root/build/$preset
    mkdir -p "$root/build"
    # gcc 13's TSan cannot place its shadow under the kernel's full mmap
    # randomisation ("unexpected memory mapping"); it runs with ASLR off.
    norandom=()
    if [[ $f == tsan ]]; then
        norandom=(setarch "$(uname -m)" -R)
    fi
    echo "== $preset: building"
    if ! (cd "$root" && "${prefix[@]}" "$cmake" --preset "$preset" >"$root/build/$preset.configure.log" 2>&1); then
        echo "FAIL $preset configure (see build/$preset.configure.log)"
        failed=1
        continue
    fi
    if ! "${prefix[@]}" "$cmake" --build "$build" --target "${programs[@]}" tb32_bench_guests \
        tb32_sysload_guests tb32_apportable_guests tb32_icu_guest tb32_constructor_guest tb32_newer_guest tb32_oldmedia_guest \
        -- -k 0 >"$build/host-build.log" 2>&1; then
        echo "FAIL $preset build (see $build/host-build.log)"
        failed=1
        continue
    fi
    logs=$build/host-tests
    mkdir -p "$logs"
    for test in "${tests[@]}"; do
        cache=$logs/$test.cache
        rm -rf -- "$cache"
        mkdir -p "$cache"
        case "$test" in
        selftest) cmd=("$build/tests/armbat-selftest") ;;
        t32hard) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-t32hard.apk" "$cache") ;;
        thread-churn)
            # Plain is fast, and the one that measures memory without a sanitizer's own.
            count=$threads
            if [[ $f == plain ]]; then
                count=${ARMBAT_HOST_THREADS:-10000}
            fi
            cmd=("$build/tests/tb32-thread-churn" "$build/bench/tb32-threadchurn.apk" "$cache" "$count") ;;
        guest-file) cmd=("$build/tests/tb32-guest-file" "$build/bench/tb32-t32hard.apk" "$cache" "$build/bench/sysload") ;;
        late-library) cmd=("$build/tests/tb32-late-library" "$build/bench/tb32-sysload-late.apk" "$cache" "$build/bench/sysload") ;;
        icu) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-icu.apk" "$cache") ;;
        newer) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-newer.apk" "$cache") ;;
        oldmedia) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-oldmedia.apk" "$cache") ;;
        exclusive-aba) cmd=("$build/tests/tb32-exclusive-aba" 8 20000 8) ;;
        unix-socket) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-unixsock.apk" "$cache") ;;
        fifo) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-fifo.apk" "$cache") ;;
        tmpfile) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-tmpfile.apk" "$cache") ;;
        syscalls) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-syscalls.apk" "$cache") ;;
        mapshared) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-mapshared.apk" "$cache") ;;
        names) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-names.apk" "$cache") ;;
        structcopy) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-structcopy.apk" "$cache") ;;
        oldlocks) cmd=("$build/tests/throwback32-run" "$build/bench/tb32-oldlocks.apk" "$cache") ;;
        log-ring) cmd=("$build/tests/tb32-log-ring" "$cache") ;;
        crash-record) cmd=("$build/tests/tb32-crash-record" "$build/bench/tb32-crash.apk" "$cache") ;;
        texture-decode) cmd=("$build/tests/tb32-texture-decode-test") ;;
        shader-repair) cmd=("$build/tests/tb32-shader-repair-test") ;;
        frame-pacing) cmd=("$build/tests/tb32-frame-pacing-test") ;;
        guest-pages) cmd=("$build/tests/tb32-guest-pages") ;;
        library-stamps) cmd=("$build/tests/tb32-library-stamps" "$cache") ;;
        linked-archive) cmd=("$build/tests/tb32-linked-archive" "$build/bench/tb32-names.apk" "$cache") ;;
        network-off) cmd=("$build/tests/tb32-network-off") ;;
        refused-create) cmd=("$build/tests/tb32-refused-create") ;;
        # A speed test, run here for its checked answers and the race checker.
        crossing) cmd=("$build/tests/speed/tb32-crossing-bench" "$build/bench/tb32-crossing.apk" "$cache" 5000 4) ;;
        prop-*) cmd=("$build/tests/tb32-$test" "$cache" "$build/bench") ;;
        esac
        log=$logs/$test.log
        start=$SECONDS
        # The selftest's file syscalls need a writable TMPDIR (on the phone it
        # falls back to /data/local/tmp).
        # ASan's 256 MiB quarantine of freed memory fills over the churn's
        # threads and reads as RSS growth to its rss_flat check; without it
        # the check means what it means on the phone.
        if [[ $f == asan && $test == thread-churn ]]; then
            ASAN_OPTIONS=$ASAN_OPTIONS:quarantine_size_mb=0 TMPDIR=$cache run_test "${cmd[@]}" >"$log" 2>&1
        else
            TMPDIR=$cache run_test "${cmd[@]}" >"$log" 2>&1
        fi
        status=$?
        count=$(findings "$log")
        seconds=$((SECONDS - start))
        if [[ $status -eq 0 && $count -eq 0 ]]; then
            echo "PASS $preset $test (${seconds}s)"
        else
            echo "FAIL $preset $test: exit $status, $count sanitizer report(s), ${seconds}s, log $log"
            failed=1
        fi
        rm -rf -- "$cache"
    done
done
exit $failed

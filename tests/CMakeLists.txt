# Modified for Throwback32: adds throwback32-run, the native speed tests, the A32 difftest harness, the shadow-pages test, the thread-churn test, the load-by-path test, the late archive library test, the exclusive-monitor ABA test and the log ring test; the host build links them dynamically (the sanitizers need it) and has no native speed tests here.
# The binaries below are cross-compiled for the device and run over adb (see
# README), so they are deliberately not registered with ctest: a host-side
# `ctest` could only ever report "exec format error".
add_executable(armbat-selftest runtime/selftest_cli.cpp)
target_link_libraries(armbat-selftest PRIVATE armbat_selftest armbat_warnings)
target_compile_features(armbat-selftest PRIVATE cxx_std_20)

# Headless container: `armbat-apk <application.apk>` unpacks the APK's ARMv7
# libraries, opens the ones it is given and prints what happened. Same class the
# shell uses.
add_executable(armbat-apk apk_tool.cpp)
target_link_libraries(armbat-apk PRIVATE armbat_core armbat_warnings)
target_compile_features(armbat-apk PRIVATE cxx_std_20)

# Throwback32: `throwback32-run <application.apk> <cache-directory> [symbol]`
# calls one exported entry point (default `main`) of the APK's ARMv7 libraries
# through the JIT, with the guest's stdout on this process's stdout.
add_executable(throwback32-run run_tool.cpp)
target_link_libraries(throwback32-run PRIVATE armbat_core armbat_warnings)
target_compile_features(throwback32-run PRIVATE cxx_std_20)

# Throwback32: the Vulkan shadow-map page tracker (runtime/src/hle/
# shadow_pages.cpp) on its own: a model check and a Unity-like replay that
# prints faults, mprotects and time a submit. Builds on the host too (see the
# file's header).
add_executable(tb32-shadow-pages-test runtime/shadow_pages_test.cpp
               ${PROJECT_SOURCE_DIR}/runtime/src/hle/shadow_pages.cpp)
target_include_directories(tb32-shadow-pages-test PRIVATE ${PROJECT_SOURCE_DIR}/runtime/src/hle)
target_link_libraries(tb32-shadow-pages-test PRIVATE armbat_warnings)
target_compile_features(tb32-shadow-pages-test PRIVATE cxx_std_20)

# Throwback32: `tb32-thread-churn <tb32-threadchurn.apk> <cache> [threads]`:
# short-lived platform threads that each run one guest native must leave
# nothing behind (RSS, guest heap, key destructors).
add_executable(tb32-thread-churn runtime/thread_churn.cpp)
target_link_libraries(tb32-thread-churn PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-thread-churn PRIVATE cxx_std_20)

# Throwback32: `tb32-guest-file <any-guest.apk> <cache> <bench/sysload>`: an
# ARMv7 library System.loaded by path from outside the archive (SoLoader's
# unpacked superpack) loads into the guest with its sibling dependency.
add_executable(tb32-guest-file runtime/guest_file.cpp)
target_link_libraries(tb32-guest-file PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-guest-file PRIVATE cxx_std_20)

# Throwback32: `tb32-late-library <tb32-sysload-late.apk> <cache> <bench/sysload>`:
# an archive library that cannot open at launch (its dependency only appears
# later, as Facebook's superpack libraries do) is remembered and opens once
# its dependency is loaded.
add_executable(tb32-late-library runtime/late_library.cpp)
target_link_libraries(tb32-late-library PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-late-library PRIVATE cxx_std_20)

# Throwback32: `tb32-native-state <apk with libtb32_native_state.so> <cache> [early]`:
# a native activity's saved state, its answers to keys, and a guest booted by
# another thread than the one that loads the archive.
add_executable(tb32-native-state runtime/native_state.cpp)
target_link_libraries(tb32-native-state PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-native-state PRIVATE cxx_std_20)

# Throwback32: `tb32-library-stamps <cache>`: a start keeps the libraries an
# earlier one extracted, unless the archive or the file changed.
add_executable(tb32-library-stamps runtime/library_stamps.cpp)
target_link_libraries(tb32-library-stamps PRIVATE armbat_core armbat_warnings z)
target_compile_features(tb32-library-stamps PRIVATE cxx_std_20)

# Throwback32: `tb32-linked-archive <any-guest.apk> <cache> [folder]`: a guest
# started through a link keeps reading its archive while the link moves.
add_executable(tb32-linked-archive runtime/linked_archive.cpp)
target_link_libraries(tb32-linked-archive PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-linked-archive PRIVATE cxx_std_20)

# Throwback32: the JIT half of the A32/T32 differential tester
# (tests/difftest/difftest.py). Static, so qemu-aarch64 runs it on the build
# host next to the reference CPU.
add_executable(tb32-a32-difftest difftest/a32_difftest.cpp)
target_link_libraries(tb32-a32-difftest PRIVATE dynarmic)
if(NOT ARMBAT_HOST_BUILD)
    target_link_options(tb32-a32-difftest PRIVATE -static)
endif()
target_compile_features(tb32-a32-difftest PRIVATE cxx_std_20)

# Throwback32: random programs of linked blocks, with each arm64 code-quality
# switch of the JIT on and off (tests/difftest/a32_blocktest.cpp).
add_executable(tb32-a32-blocktest difftest/a32_blocktest.cpp)
target_link_libraries(tb32-a32-blocktest PRIVATE dynarmic)
if(NOT ARMBAT_HOST_BUILD)
    target_link_options(tb32-a32-blocktest PRIVATE -static)
endif()
target_compile_features(tb32-a32-blocktest PRIVATE cxx_std_20)

# Throwback32: `tb32-exclusive-aba [threads] [rounds] [delay]`: guest
# LDREX/STREX on many threads through the JIT with one shared exclusive
# monitor; a tagless lock-free stack must lose no update, and the exclusive
# add loops give the cost of one LDREX/STREX pair. Static on the device, so it
# also runs under qemu-aarch64 on the build host; the host build runs it on the
# x64 backend.
add_executable(tb32-exclusive-aba runtime/exclusive_aba.cpp)
target_link_libraries(tb32-exclusive-aba PRIVATE dynarmic)
if(NOT ARMBAT_HOST_BUILD)
    target_link_options(tb32-exclusive-aba PRIVATE -static)
endif()
target_compile_features(tb32-exclusive-aba PRIVATE cxx_std_20)

# Throwback32: `tb32-log-ring <directory>`: the log's record ring under a
# flood from eight threads drops records, and a record written once the
# writer has caught up still reaches the file (a drop used to stop the log
# for the rest of the process).
add_executable(tb32-log-ring runtime/log_ring.cpp)
target_link_libraries(tb32-log-ring PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-log-ring PRIVATE cxx_std_20)

# Throwback32: `tb32-crash-record <tb32-crash.apk> <directory>`: a guest (and
# the host) dies in each way the app reports, and the record it leaves
# (SetCrashRecord) names the signal, the address and the frames; one that
# recovers leaves none.
add_executable(tb32-crash-record runtime/crash_record.cpp)
target_link_libraries(tb32-crash-record PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-crash-record PRIVATE cxx_std_20)

# Throwback32: `tb32-network-off`: a game's "Play offline" switch in the guest
# kernel (SetGuestNetworkOff): names and outside addresses fail, loopback works.
add_executable(tb32-network-off runtime/network_off_test.cpp)
target_link_libraries(tb32-network-off PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-network-off PRIVATE cxx_std_20)

# Throwback32: `tb32-refused-create`: SetGuestRefusedCreateHandler: the guest's
# refused mkdir and O_CREAT open reach it, and its retry is the guest's answer.
add_executable(tb32-refused-create runtime/refused_create_test.cpp)
target_link_libraries(tb32-refused-create PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-refused-create PRIVATE cxx_std_20)

# Throwback32: the software texture decoders (runtime/src/hle/texture_decode.h)
# and the ES 1.00 shader repairs (shader_repair.h) on known inputs, and the frame
# pacing (frame_pacing_rules.h) on simulated panels of 48 to 165 Hz. Header-only,
# so none needs the runtime.
add_executable(tb32-texture-decode-test runtime/texture_decode_test.cpp)
add_executable(tb32-shader-repair-test runtime/shader_repair_test.cpp)
add_executable(tb32-frame-pacing-test runtime/frame_pacing_test.cpp)
foreach(_tb32_test tb32-texture-decode-test tb32-shader-repair-test tb32-frame-pacing-test)
    target_include_directories(${_tb32_test} PRIVATE ${PROJECT_SOURCE_DIR}/runtime/src/hle)
    target_link_libraries(${_tb32_test} PRIVATE armbat_warnings)
    target_compile_features(${_tb32_test} PRIVATE cxx_std_20)
endforeach()

# Throwback32: `tb32-guest-pages`: the guest's 4 KiB pages (arena and
# mmap/munmap/mprotect/madvise/mremap) on 4 KiB and on 16 KiB host pages; the
# 16 KiB rules run on any kernel, the page size is a parameter of the arena.
add_executable(tb32-guest-pages runtime/guest_pages_test.cpp)
target_link_libraries(tb32-guest-pages PRIVATE armbat_core armbat_warnings)
target_link_options(tb32-guest-pages PRIVATE
    -Wl,--wrap=mmap,--wrap=mprotect,--wrap=madvise,--wrap=msync,--wrap=mremap)
target_compile_features(tb32-guest-pages PRIVATE cxx_std_20)

# Throwback32: the property tests (tests/property/README.md): one program for
# each tests/property/<name>.cpp, tb32-prop-<name>. tools/host/run-tests.sh runs
# them as prop-<name>.
if(ARMBAT_HOST_BUILD)
    file(GLOB _tb32_properties CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/property/*.cpp")
    add_custom_target(tb32_properties)
    set(_tb32_ndk_include "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include")
    foreach(_tb32_source IN LISTS _tb32_properties)
        get_filename_component(_tb32_name "${_tb32_source}" NAME_WE)
        add_executable(tb32-prop-${_tb32_name} "${_tb32_source}")
        target_include_directories(tb32-prop-${_tb32_name} PRIVATE "${PROJECT_SOURCE_DIR}/runtime/src")
        target_include_directories(tb32-prop-${_tb32_name} PRIVATE "${PROJECT_SOURCE_DIR}/runtime/src/hle")
        # Dynarmic's own headers (the saved blocks, its IR) include mcl, fmt and boost.
        target_link_libraries(tb32-prop-${_tb32_name} PRIVATE armbat_core dynarmic merry::mcl fmt::fmt armbat_warnings)
        target_include_directories(tb32-prop-${_tb32_name} SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
        # The media_* tests read the NDK's own headers (SLES, android, EGL); without the folder they print SKIP.
        if(EXISTS "${_tb32_ndk_include}/SLES")
            target_compile_options(tb32-prop-${_tb32_name} PRIVATE "SHELL:-idirafter ${_tb32_ndk_include}")
        endif()
        target_compile_features(tb32-prop-${_tb32_name} PRIVATE cxx_std_20)
        add_dependencies(tb32_properties tb32-prop-${_tb32_name})
    endforeach()
endif()

# --- Speed tests (Throwback32) -------------------------------------------------
# Native arm64 builds of tests/bench (`cpubench`, `fpops`) and of
# tests/speed (`neonf`, `fastcalls`), the baseline for the translated runs built
# in runtime/CMakeLists.txt. Same -O2, no auto-vectorization and no FP
# contraction, so the only difference is the ISA. The host build's compiler is
# not the guest's, so its baselines are the NDK's tb32-static-* programs
# (runtime/CMakeLists.txt).
if(NOT ARMBAT_HOST_BUILD)
set(TB32_BENCH_DIR "${PROJECT_SOURCE_DIR}/tests/bench")
set(TB32_SPEED_DIR "${PROJECT_SOURCE_DIR}/tests/speed")
foreach(_tb32_entry
        "cpubench=${TB32_BENCH_DIR}/cpubench.c"
        "fpops=${TB32_BENCH_DIR}/fpops.c"
        "neonf=${TB32_SPEED_DIR}/neonf.c"
        "fastcalls=${TB32_SPEED_DIR}/fastcalls.c")
    string(REPLACE "=" ";" _tb32_parts "${_tb32_entry}")
    list(GET _tb32_parts 0 _tb32_name)
    list(GET _tb32_parts 1 _tb32_source)
    add_executable(tb32-native-${_tb32_name} "${_tb32_source}")
    target_compile_options(tb32-native-${_tb32_name} PRIVATE
        -O2 -fno-vectorize -fno-slp-vectorize -ffp-contract=off)
    target_link_libraries(tb32-native-${_tb32_name} PRIVATE ${CMAKE_DL_LIBS})
    set_target_properties(tb32-native-${_tb32_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bench")
endforeach()
endif()

add_subdirectory(speed)

# Modified for Throwback32: adds the Throwback32 speed-test guests (tests/bench), the
# fast-call shims, the Throwback32 speed tests, the signal test, the Tango
# hard-case probes (tests/hard), the shared-file-mapping test (tests/hard/
# mapshared.c), the thread-churn guest (tests/hard/threadchurn.c), the
# lock-free stack ABA guest (tests/hard/abastack.c), the
# load-by-path guests (tests/hard/sysload*.c, bench/sysload, the late archive
# library apk bench/tb32-sysload-late.apk), the AAudio
# shim, the libGLESv3 and libmediandk shims, the dex native-signature reader,
# the ES 3.x core GL forwarders and the NdkMedia forwarders (linked against the
# platform's libmediandk), the Vulkan bridge (generated thunks, the libvulkan
# shim, the 32-bit layout check, the shadow page tracker), the tb32-vkclear
# guest test, the system-property library (guest/props.c), the libcamera2ndk
# shim with its forwarders (src/hle/guest_camera.cpp), the platform forwarders
# of src/hle/guest_platform.cpp (configuration, choreographer, trace, CPU
# window locking, frame rate), linked against libandroid and libcamera2ndk,
# and the newer-libc library (guest/compat.c), and the GLES/EGL entry points
# generated from gl.xml/egl.xml (guest_gles_ext.cpp, tb32-gl guest test).
# Also: the AHardwareBuffer forwarders (src/hle/guest_hardware_buffer.cpp) and
# the libnativewindow shim; armbat_boot loses lld's DF_1_PIE bit
# (tools/clear_df1_pie.py), which the guest's linker warns about. The sysroot
# also serves ICU 76 (libicuuc, libicui18n), built from upstream icu4c source
# (third_party/icu, an ExternalProject, built on every build so a change there
# reaches the libraries), and the tb32-icu guest test
# (tests/hard/icu.c) uses it. The x86_64 host build (ARMBAT_HOST_BUILD, see
# the top-level file) leaves out the forwarders to Android's own libraries and
# the JNI libraries, answers the Android-only calls in runtime/host, and builds
# the guest side with the NDK's clang (ARMBAT_GUEST_CC/CXX); on aarch64, where
# the NDK does not run, it copies the guest side from ARMBAT_GUEST_PREBUILT.
# Also: the made-up Apportable game (tests/hard/apportable.c, bench/apportable).
# Also: a library that calls Java from its constructor (tests/hard/constructor_java.c).
# Also: the tb32-unixsock guest test (tests/hard/unixsock.c), the guest's own
# AF_UNIX socket names.
# Also: the tb32-fifo guest test (tests/hard/fifo.c), the guest's own FIFOs.
# Also: the tb32-tmpfile guest test (tests/hard/tmpfile.c), $TMPDIR, tmpfile() and file times.
# Also: the tb32-syscalls guest test (tests/hard/syscalls.c), system calls by their 32-bit ARM numbers.
# Also: the tb32-names guest test (tests/hard/names.c), the guest's getaddrinfo() family.
# Also: the tb32-oldlocks guest test (tests/hard/oldlocks.c), the kernel's helper page, SWP and the CP15 barriers.
# Also: the GLES shims are built with gl.xml (--gl), so they export the ES 2+ extension commands.
# Also: the calls newer than Android 7 (src/hle/guest_api_errors.cpp,
# guest_newer_api.cpp, runtime/guest/newer.c as c.so, a dependency of the
# guest's libc.so), and the OpenMAX AL, MIDI, NDK binder, NNAPI,
# libnativehelper, libsync and libicu shims; src/kernel/refused_imports.cpp and
# the tb32-newer guest test (tests/hard/newer.c).
add_library(armbat_core STATIC
    src/armbat/version.cpp
    src/bionic/bionic_boot.cpp
    src/bionic/guest_sysroot.cpp
    src/cpu/guest_arena.cpp
    src/cpu/a32_machine.cpp
    src/heap/guest_heap.cpp
    src/hle/hle.cpp
    src/hle/guest_stdio.cpp
    src/hle/guest_pthread.cpp
    src/hle/guest_libc.cpp
    src/hle/guest_extra.cpp
    src/hle/fast_calls.cpp
    src/hle/guest_android.cpp
    src/hle/guest_api_errors.cpp
    src/hle/guest_newer_api.cpp
    src/hle/guest_opensles.cpp
    src/hle/guest_aaudio.cpp
    src/hle/guest_mediandk.cpp
    src/hle/guest_camera.cpp
    src/hle/guest_platform.cpp
    src/hle/frame_pacing.cpp
    src/hle/guest_input.cpp
    src/hle/guest_gles.cpp
    src/hle/guest_vulkan.cpp
    src/hle/shadow_pages.cpp
    src/hle/guest_gles3.cpp
    src/hle/guest_gles_ext.cpp
    src/hle/guest_hardware_buffer.cpp
    src/kernel/guest_kernel.cpp
    src/kernel/guest_signal.cpp
    src/kernel/guest_memory.cpp
    src/kernel/refused_imports.cpp
    src/kernel/guest_modules.cpp
    src/kernel/guest_ptrace.cpp
    src/kernel/guest_itimer.cpp
    src/loader/dynamic_loader.cpp
    src/loader/elf32_loader.cpp
    src/loader/guest_apk.cpp
    src/loader/dex_methods.cpp
    src/loader/relocations.cpp
    src/jni/jni_bridge.cpp
    src/jni/platform_windows.cpp
    src/runtime/crash_handler.cpp
    src/runtime/handles.cpp
    src/runtime/linked_files.cpp
    src/runtime/bench.cpp
    src/runtime/log.cpp
    src/runtime/symbolizer.cpp
    src/runtime/guest_container.cpp
)

# Gradle passes the APK's versionName/versionCode so the number has one owner;
# the defaults keep a bare `cmake --preset arm64` build working.
set(ARMBAT_VERSION_NAME "0.0.0" CACHE STRING "Version name reported by the runtime")
set(ARMBAT_VERSION_CODE 0 CACHE STRING "Version code reported by the runtime")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated/armbat")
configure_file(version.h.in "${CMAKE_BINARY_DIR}/generated/armbat/version_config.h" @ONLY)

target_include_directories(armbat_core PUBLIC include "${CMAKE_BINARY_DIR}/generated")
# Dynarmic's headers are part of our own public headers; z/log/OpenSLES are
# implementation details and must not leak into every consumer.
target_link_libraries(armbat_core PUBLIC dynarmic)
if(ARMBAT_HOST_BUILD)
    # The forwarders to Android's own libraries (GLES core, Vulkan, camera,
    # media, OpenSL ES, looper and sensors, configuration and choreographer,
    # hardware buffers) have nothing to forward to here; runtime/host/
    # host_platform.cpp stands in for the few entry points the rest calls. A
    # guest call into those APIs finds no registry entry.
    set_source_files_properties(
        src/hle/guest_android.cpp
        src/hle/guest_opensles.cpp
        src/hle/guest_mediandk.cpp
        src/hle/guest_camera.cpp
        src/hle/guest_platform.cpp
        src/hle/frame_pacing.cpp
        src/hle/guest_vulkan.cpp
        src/hle/guest_gles3.cpp
        src/hle/guest_hardware_buffer.cpp
        PROPERTIES HEADER_FILE_ONLY ON)
    target_sources(armbat_core PRIVATE
        "${PROJECT_SOURCE_DIR}/runtime/host/host_android.cpp"
        "${PROJECT_SOURCE_DIR}/runtime/host/host_pacing.cpp"
        "${PROJECT_SOURCE_DIR}/runtime/host/host_platform.cpp")
    # liblog, fdsan, system properties and jni.h, as runtime/host provides them.
    target_include_directories(armbat_core PUBLIC "${PROJECT_SOURCE_DIR}/runtime/host/include")
    target_compile_definitions(armbat_core PUBLIC ARMBAT_HOST_BUILD=1
        "ARMBAT_NDK_JNI_H=\"${CMAKE_BINARY_DIR}/guest/jni.h\"")
    add_dependencies(armbat_core tb32_jni_h)
    find_package(Threads REQUIRED)
    target_link_libraries(armbat_core PRIVATE z ${CMAKE_DL_LIBS} Threads::Threads armbat_warnings)
else()
    target_link_libraries(armbat_core PRIVATE z log OpenSLES mediandk android camera2ndk
        armbat_warnings)
endif()
target_compile_features(armbat_core PUBLIC cxx_std_20)
# The container is linked into one image whose only dynamic entry points are the
# JNI functions, so dead code and the symbol table can be trimmed at link time.
target_compile_options(armbat_core PRIVATE
    -ffunction-sections -fdata-sections -fvisibility=hidden)
add_dependencies(armbat_core guest_unwind guest_sysroot)

# The bionic guest runtime is opt-in until it reaches parity with the HLE one.
option(ARMBAT_GUEST_RUNTIME_BIONIC "Run the guest on the real bionic userland" OFF)
if(ARMBAT_GUEST_RUNTIME_BIONIC)
    target_compile_definitions(armbat_core PUBLIC ARMBAT_GUEST_RUNTIME_BIONIC=1)
endif()

# --- Guest toolchain ---------------------------------------------------------
# The container and the ARMv7 images it loads come from one NDK: the guest code
# is built by the same clang, driven with an explicit --target. The host build
# compiles the container with the host's compiler and still takes the guest's
# from the NDK.
find_package(Python3 3.8 COMPONENTS Interpreter REQUIRED)

# Throwback32: every command that runs an NDK tool is a tb32_guest_command: an
# add_custom_command whose outputs also go into tb32_guest_bundle (below). With
# ARMBAT_GUEST_PREBUILT set the command is not run, and each output is copied
# from the same place in the unpacked bundle.
function(tb32_guest_command)
    cmake_parse_arguments(PARSE_ARGV 0 _guest "VERBATIM" "COMMENT" "OUTPUT;COMMAND;DEPENDS")
    set_property(GLOBAL APPEND PROPERTY TB32_GUEST_OUTPUTS ${_guest_OUTPUT})
    if(NOT ARMBAT_GUEST_PREBUILT)
        add_custom_command(${ARGN})
        return()
    endif()
    foreach(_output IN LISTS _guest_OUTPUT)
        file(RELATIVE_PATH _name "${CMAKE_BINARY_DIR}" "${_output}")
        add_custom_command(
            OUTPUT "${_output}"
            COMMAND "${CMAKE_COMMAND}" -E copy "${ARMBAT_GUEST_PREBUILT}/${_name}" "${_output}"
            DEPENDS "${ARMBAT_GUEST_PREBUILT}/${_name}"
            COMMENT "Copying prebuilt ${_name}"
            VERBATIM
        )
    endforeach()
endfunction()

if(ARMBAT_HOST_BUILD)
    set(ARMBAT_GUEST_CC "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang")
    set(ARMBAT_GUEST_CXX "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++")
else()
    set(ARMBAT_GUEST_CC "${CMAKE_C_COMPILER}")
    set(ARMBAT_GUEST_CXX "${CMAKE_CXX_COMPILER}")
endif()
get_filename_component(_tool_dir "${ARMBAT_GUEST_CC}" DIRECTORY)
set(_objcopy "${_tool_dir}/llvm-objcopy${CMAKE_EXECUTABLE_SUFFIX}")
set(_nm "${_tool_dir}/llvm-nm${CMAKE_EXECUTABLE_SUFFIX}")
set(_strip "${_tool_dir}/llvm-strip${CMAKE_EXECUTABLE_SUFFIX}")
# The host's binutils cannot read ARM objects; only the NDK's own tools here.
if(NOT ARMBAT_HOST_BUILD)
    if(CMAKE_OBJCOPY)
        set(_objcopy "${CMAKE_OBJCOPY}")
    endif()
    if(CMAKE_NM)
        set(_nm "${CMAKE_NM}")
    endif()
    if(CMAKE_STRIP)
        set(_strip "${CMAKE_STRIP}")
    endif()
endif()

# API 21 matches the ARMv7 sysroot the guest runs on (see runtime/sysroot).
set(ARMBAT_GUEST_TRIPLE armv7a-linux-androideabi21)
set(ARMBAT_GUEST_ARCH_FLAGS
    "--target=${ARMBAT_GUEST_TRIPLE}"
    "-march=armv7-a"
    "-mfpu=neon"
    "-mfloat-abi=softfp"
)
# Linked against our own libc stub: every import stays unresolved on purpose.
set(ARMBAT_GUEST_BARE_FLAGS ${ARMBAT_GUEST_ARCH_FLAGS}
    "-O2"
    "-fPIC"
    "-shared"
    "-nostdlib"
    "-fno-exceptions"
    "-fno-asynchronous-unwind-tables"
    "-fno-unwind-tables"
    "-Wl,--build-id=none"
)
# Normally linked: keeps libc.so/libdl.so in DT_NEEDED and calls bionic instead
# of raw syscalls.
set(ARMBAT_GUEST_LINKED_FLAGS ${ARMBAT_GUEST_ARCH_FLAGS}
    "-O2"
    "-fPIC"
    "-shared"
    "-Wl,--build-id=none"
)
set(ARMBAT_GUEST_LINKED_CXX_FLAGS ${ARMBAT_GUEST_LINKED_FLAGS} "-fno-exceptions" "-fno-rtti")
set(ARMBAT_GUEST_LINKED_STD_FLAGS ${ARMBAT_GUEST_LINKED_FLAGS} "-fexceptions")

set(_guest_lib_dir "${CMAKE_BINARY_DIR}/guest")

if(ARMBAT_HOST_BUILD)
    # The host build's <jni.h>, copied so that it travels in the bundle.
    set(_ndk_jni_h "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/jni.h")
    tb32_guest_command(
        OUTPUT "${_guest_lib_dir}/jni.h"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_ndk_jni_h}" "${_guest_lib_dir}/jni.h"
        DEPENDS "${_ndk_jni_h}"
        COMMENT "Copying the NDK's jni.h"
        VERBATIM
    )
    add_custom_target(tb32_jni_h DEPENDS "${_guest_lib_dir}/jni.h")
endif()

# Embedding turns a guest image into a C array inside the container, so neither
# the APK nor the CLI has to ship guest files next to the binary.
function(armbat_embed_binary input output namespace name)
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_embedded_binary.py"
                --input "${input}" --output "${output}"
                --namespace "armbat::${namespace}" --name "${name}"
        DEPENDS "${input}" "${PROJECT_SOURCE_DIR}/tools/gen_embedded_binary.py"
        COMMENT "Embedding ${name}"
        VERBATIM
    )
endfunction()

# Compile one ARMv7 module with the guest flags and strip its debug info. The
# extra arguments are additional inputs: objects or libraries to link against.
function(armbat_guest_module output soname source compiler flags)
    tb32_guest_command(
        OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_guest_lib_dir}"
        COMMAND "${compiler}" ${flags} "-Wl,-soname,${soname}" "${source}" ${ARGN}
                -o "${output}"
        COMMAND "${_strip}" --strip-debug "${output}"
        DEPENDS "${source}" ${ARGN}
        COMMENT "Building ${soname}"
        VERBATIM
    )
endfunction()

# --- Guest ARMv7 blob --------------------------------------------------------
set(_guest_blob "${CMAKE_BINARY_DIR}/generated/guest_blob.h")

tb32_guest_command(
    OUTPUT "${_guest_blob}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_guest_blob.py"
            --clang "${ARMBAT_GUEST_CC}"
            --objcopy "${_objcopy}"
            --nm "${_nm}"
            --source "${PROJECT_SOURCE_DIR}/tests/guest/guest_functions.c"
            --out "${_guest_blob}"
    DEPENDS
        "${PROJECT_SOURCE_DIR}/tests/guest/guest_functions.c"
        "${PROJECT_SOURCE_DIR}/tools/gen_guest_blob.py"
    COMMENT "Generating ARMv7 guest blob"
    VERBATIM
)

add_custom_target(guest_blob DEPENDS "${_guest_blob}")

# --- Selftest suites (guest blob and guest libraries consumers) --------------
# Cross-compiled for the device: they run over adb, not through CTest.
add_library(armbat_selftest STATIC
    src/selftest/jit_selftest.cpp
    src/selftest/loader_selftest.cpp
    "${PROJECT_SOURCE_DIR}/tests/guest/host_baseline.c"
)

target_include_directories(armbat_selftest PRIVATE
    "${CMAKE_BINARY_DIR}/generated"
    "${PROJECT_SOURCE_DIR}/tests/guest"
)
target_link_libraries(armbat_selftest PUBLIC armbat_core PRIVATE armbat_warnings)
target_compile_features(armbat_selftest PUBLIC cxx_std_20)
add_dependencies(armbat_selftest guest_blob)

# The native baseline must differ from the guest only in ISA, not in
# auto-vectorization, otherwise the ratio measures the compiler.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set(_baseline_no_vectorize "-fno-tree-vectorize")
else()
    set(_baseline_no_vectorize "-fno-vectorize;-fno-slp-vectorize")
endif()
set_source_files_properties(
    "${PROJECT_SOURCE_DIR}/tests/guest/host_baseline.c"
    PROPERTIES COMPILE_OPTIONS "${_baseline_no_vectorize}"
)

# --- JNI surface (APK harness) -----------------------------------------------
# The suites drag their fixtures (guest libraries, test APKs, libc++) into the
# shipped image and into every native build, and nothing in the app calls
# runSelfTest(); keep them out of the APK unless asked.
option(ARMBAT_SELFTEST_IN_APK "Embed the selftest suites and fixtures in the APK" OFF)

# The app's libraries; the host build has no app.
if(NOT ARMBAT_HOST_BUILD)
    add_library(armbat_jni SHARED src/jni/armbat_jni.cpp src/jni/armbat_container.cpp
        src/jni/linked_files_jni.cpp src/jni/thread_windows_jni.cpp)
    target_link_libraries(armbat_jni PRIVATE armbat_core log armbat_warnings)
    target_compile_options(armbat_jni PRIVATE
        -ffunction-sections -fdata-sections -fvisibility=hidden)
    target_link_options(armbat_jni PRIVATE -Wl,--gc-sections)
    if(ARMBAT_SELFTEST_IN_APK)
        target_link_libraries(armbat_jni PRIVATE armbat_selftest)
        target_compile_definitions(armbat_jni PRIVATE ARMBAT_SELFTEST_IN_APK=1)
    endif()

    # An archive that only ships armeabi-v7a still calls System.loadLibrary, and
    # the loader has to find a file for the name. This is that file: empty on
    # purpose.
    add_library(guestsdk SHARED src/jni/guestsdk.cpp)
    target_link_libraries(guestsdk PRIVATE armbat_warnings)
endif()

# --- ARMv7 unwinder ----------------------------------------------------------
# ARM EHABI needs a real `_Unwind_*` implementation for C++ exceptions. bionic
# carries one inside libc.so; the container has to carry its own, because a
# guest image links against the platform and finds ours instead.
# The clang directory is versioned (clang/NN), so it is discovered, not assumed.
file(GLOB _ndk_unwind_candidates
    "${_tool_dir}/../lib/clang/*/lib/linux/arm/libunwind.a")
if(_ndk_unwind_candidates)
    list(SORT _ndk_unwind_candidates)
    list(GET _ndk_unwind_candidates -1 _ndk_unwind)
elseif(NOT ARMBAT_GUEST_PREBUILT)
    message(FATAL_ERROR
        "libunwind.a not found under ${_tool_dir}/../lib/clang: the NDK layout changed")
endif()

set(_guest_unwind_so "${_guest_lib_dir}/libarmbat_unwind.so")
set(_guest_unwind_header "${CMAKE_BINARY_DIR}/generated/guest_unwind.h")

tb32_guest_command(
    OUTPUT "${_guest_unwind_so}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_guest_lib_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/build_unwind.py"
            --clang "${ARMBAT_GUEST_CC}"
            --objcopy "${_objcopy}"
            --nm "${_nm}"
            --archive "${_ndk_unwind}"
            --out "${_guest_unwind_so}"
    DEPENDS "${_ndk_unwind}" "${PROJECT_SOURCE_DIR}/tools/build_unwind.py"
    COMMENT "Building ARMv7 unwinder"
    VERBATIM
)

armbat_embed_binary("${_guest_unwind_so}" "${_guest_unwind_header}"
    guest_unwind kUnwind)

add_custom_target(guest_unwind DEPENDS "${_guest_unwind_header}")

# --- Guest resolver shim -----------------------------------------------------
# bionic resolves a hostname through netd, and the container has no netd. The
# shim exports getaddrinfo() and asks the container instead (one private trap),
# which makes a server address a player typed work the way it does on a device.
set(_guest_net_so "${_guest_lib_dir}/libarmbat_net.so")
# The resolver must interpose libc's getaddrinfo() for later-loaded game
# libraries. Mark it global in the ELF so its exports are visible to later loads
# without relying on the runtime linker's handling of RTLD_GLOBAL.
set(_guest_net_flags ${ARMBAT_GUEST_LINKED_FLAGS} "-Wl,-z,global")
armbat_guest_module("${_guest_net_so}" "libarmbat_net.so"
    "${PROJECT_SOURCE_DIR}/runtime/guest/net.c"
    "${ARMBAT_GUEST_CC}" "${_guest_net_flags}")

set(_guest_net_header "${CMAKE_BINARY_DIR}/generated/guest_net.h")
armbat_embed_binary("${_guest_net_so}" "${_guest_net_header}" guest_net kNet)

add_custom_target(guest_net DEPENDS "${_guest_net_header}")
add_dependencies(armbat_core guest_net)

# --- Throwback32 system properties ----------------------------------------------
# The guest libc's property calls answer "" when /property_contexts is missing
# (Android 8+ keeps it elsewhere) and it has no __system_property_read_callback;
# this global library answers both from the host's bionic (runtime/guest/
# props.c, one private trap).
set(_guest_props_so "${_guest_lib_dir}/libthrowback32_props.so")
armbat_guest_module("${_guest_props_so}" "libthrowback32_props.so"
    "${PROJECT_SOURCE_DIR}/runtime/guest/props.c"
    "${ARMBAT_GUEST_CC}" "${_guest_net_flags}")

set(_guest_props_header "${CMAKE_BINARY_DIR}/generated/guest_props.h")
armbat_embed_binary("${_guest_props_so}" "${_guest_props_header}" guest_props kProps)

add_custom_target(guest_props DEPENDS "${_guest_props_header}")
add_dependencies(armbat_core guest_props)

# --- Throwback32 newer libc ----------------------------------------------------
# The guest libc is Android 7's; this global library adds the libc calls newer
# libraries import (getentropy, getrandom, fdsan, nl_langinfo, SysV IPC...),
# done as bionic does them (runtime/guest/compat.c).
set(_guest_compat_so "${_guest_lib_dir}/libthrowback32_compat.so")
armbat_guest_module("${_guest_compat_so}" "libthrowback32_compat.so"
    "${PROJECT_SOURCE_DIR}/runtime/guest/compat.c"
    "${ARMBAT_GUEST_CC}" "${_guest_net_flags}")

set(_guest_compat_header "${CMAKE_BINARY_DIR}/generated/guest_compat.h")
armbat_embed_binary("${_guest_compat_so}" "${_guest_compat_header}" guest_compat kCompat)

add_custom_target(guest_compat DEPENDS "${_guest_compat_header}")
add_dependencies(armbat_core guest_compat)

# --- Throwback32 fast-call shims -----------------------------------------------
# Global libraries opened before the application's, like the resolver above:
# libthrowback32_mem.so takes memcpy/memmove/memset/memcmp/strlen and traps long
# calls to the host (src/hle/fast_calls.cpp); libthrowback32_math.so answers
# sqrt/sqrtf/sqrtl with VSQRT and never traps. ARM state for the 24-bit SVC
# immediate; no builtins so the fallback loops stay loops; no frame in a function
# that calls none, where a push and a pop cost as much as a short copy.
set(_tb32_fast_flags ${ARMBAT_GUEST_LINKED_FLAGS} "-marm" "-fno-builtin" "-momit-leaf-frame-pointer"
    "-Wl,-z,global")
foreach(_tb32_fast mem math)
    set(_tb32_fast_so "${_guest_lib_dir}/libthrowback32_${_tb32_fast}.so")
    set(_tb32_fast_header "${CMAKE_BINARY_DIR}/generated/guest_fast${_tb32_fast}.h")
    armbat_guest_module("${_tb32_fast_so}" "libthrowback32_${_tb32_fast}.so"
        "${PROJECT_SOURCE_DIR}/runtime/guest/fast${_tb32_fast}.c"
        "${ARMBAT_GUEST_CC}" "${_tb32_fast_flags}")
    armbat_embed_binary("${_tb32_fast_so}" "${_tb32_fast_header}"
        guest_fast${_tb32_fast} kFast)
    add_custom_target(guest_fast${_tb32_fast} DEPENDS "${_tb32_fast_header}")
    add_dependencies(armbat_core guest_fast${_tb32_fast})
endforeach()

# --- Guest bionic sysroot ----------------------------------------------------
# The guest runs the real Android userland: the linker from the ARMv7 system
# image plus the libc/libm/libdl family it loads. The files are pinned copies
# from an official SDK image (see the sysroot repository); they are embedded so
# the runtime does not depend on an asset pipeline or on the APK carrying them.
set(_sysroot_dir "${PROJECT_SOURCE_DIR}/runtime/sysroot/armeabi-v7a")

set(_sysroot_boot "${CMAKE_BINARY_DIR}/guest/armbat_boot")
set(_crt_dir "${_tool_dir}/../sysroot/usr/lib/arm-linux-androideabi/21")

tb32_guest_command(
    OUTPUT "${_sysroot_boot}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_guest_lib_dir}"
    COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_ARCH_FLAGS}
            "-O2"
            "-fPIE"
            "-nostdlib"
            "-Wl,-pie"
            "-Wl,--dynamic-linker=/system/bin/linker"
            "-Wl,--build-id=none"
            "-Wl,-z,nocopyreloc"
            "${_crt_dir}/crtbegin_dynamic.o"
            "${PROJECT_SOURCE_DIR}/runtime/guest/boot.c"
            "${_sysroot_dir}/lib/libc.so"
            "${_sysroot_dir}/lib/libdl.so"
            "${_crt_dir}/crtend_android.o"
            "-o" "${_sysroot_boot}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/clear_df1_pie.py" "${_sysroot_boot}"
    DEPENDS
        "${PROJECT_SOURCE_DIR}/runtime/guest/boot.c"
        "${PROJECT_SOURCE_DIR}/tools/clear_df1_pie.py"
        "${_crt_dir}/crtbegin_dynamic.o"
    COMMENT "Building the guest bionic boot program"
    VERBATIM
)

# The guest's libc.so names one more dependency, c.so (runtime/guest/newer.c,
# below), so every library that has libc in reach also reaches the libc calls
# newer than Android 7, after its own libraries.
set(_newer_libc "${_guest_lib_dir}/newer/libc.so")
tb32_guest_command(
    OUTPUT "${_newer_libc}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_guest_lib_dir}/newer"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/add_guest_needed.py"
            --input "${_sysroot_dir}/lib/libc.so" --needed c.so --output "${_newer_libc}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/add_guest_needed.py" "${_sysroot_dir}/lib/libc.so"
    COMMENT "Adding c.so to the guest libc's dependencies"
    VERBATIM
)

# One embedded image per file, named after the guest path it serves.
set(_sysroot_embeds
    "linker:bin/linker:sysroot_linker:kLinker"
    "libm:lib/libm.so:sysroot_libm:kLibm"
    "libdl:lib/libdl.so:sysroot_libdl:kLibdl"
    "libstdcxx:lib/libstdc++.so:sysroot_libstdcpp:kLibstdcpp"
    "libz:lib/libz.so:sysroot_libz:kLibz"
)

set(_sysroot_header_list "")
foreach(_entry IN LISTS _sysroot_embeds)
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _key)
    list(GET _parts 1 _rel)
    list(GET _parts 2 _ns)
    list(GET _parts 3 _name)
    set(_header "${CMAKE_BINARY_DIR}/generated/${_ns}.h")
    armbat_embed_binary("${_sysroot_dir}/${_rel}" "${_header}" "${_ns}" "${_name}")
    list(APPEND _sysroot_header_list "${_header}")
endforeach()

# --- ICU (third_party/icu) ------------------------------------------------------
# An app that opens /system/lib/libicuuc.so itself (Viber's libsqliteX.so) gets
# ICU, as on a phone with a 32-bit userland. The source is the pinned upstream
# release (third_party/icu/PROVENANCE.md), downloaded at build time and checked
# against its SHA-512; TB32_ICU_SOURCE may name a local copy of the same file.
# The libraries are built by the NDK's own armeabi-v7a toolchain and read the
# host's data file (ICU_DATA in the guest's environment).
include(ExternalProject)
set(TB32_ICU_SOURCE
    "https://github.com/unicode-org/icu/releases/download/release-76-1/icu4c-76_1-src.tgz"
    CACHE STRING "icu4c-76_1-src.tgz: URL or local path")
set(_icu_source_dir "${CMAKE_CURRENT_BINARY_DIR}/icu4c_source-prefix/src/icu4c_source/source")
set(_icu_build_dir "${CMAKE_BINARY_DIR}/icu-armeabi-v7a")
# Also what a Linux host serves at the phone's ICU data path (tools/host/run-tests.sh).
set(_icu_files "${_icu_build_dir}/libicuuc.so" "${_icu_build_dir}/libicui18n.so"
    "${_icu_source_dir}/data/in/icudt76l.dat")
if(ARMBAT_GUEST_PREBUILT)
    tb32_guest_command(OUTPUT ${_icu_files})
    add_custom_target(icu_guest DEPENDS ${_icu_files})
else()
ExternalProject_Add(icu4c_source
    URL "${TB32_ICU_SOURCE}"
    URL_HASH SHA512=b702ab62fb37a1574d5f4a768326d0f8fa30d9db5b015605b5f8215b5d8547f83d84880c586d3dcc7b6c76f8d47ef34e04b0f51baa55908f737024dd79a42a6c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    CONFIGURE_COMMAND ""
    BUILD_COMMAND ""
    INSTALL_COMMAND ""
)
ExternalProject_Add(icu_guest
    SOURCE_DIR "${PROJECT_SOURCE_DIR}/third_party/icu"
    BINARY_DIR "${_icu_build_dir}"
    DEPENDS icu4c_source
    CMAKE_ARGS
        "-DCMAKE_TOOLCHAIN_FILE=${ANDROID_NDK}/build/cmake/android.toolchain.cmake"
        "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
        -DANDROID_ABI=armeabi-v7a
        -DANDROID_PLATFORM=android-21
        -DANDROID_STL=c++_static
        -DCMAKE_BUILD_TYPE=Release
        "-DICU_SOURCE_DIR=${_icu_source_dir}"
    INSTALL_COMMAND ""
    # The source folder is in this tree, and ExternalProject does not watch
    # it: without this an edit to third_party/icu never reaches a build tree
    # that built ICU once. The inner ninja does nothing when nothing changed.
    BUILD_ALWAYS TRUE
    BUILD_BYPRODUCTS "${_icu_build_dir}/libicuuc.so" "${_icu_build_dir}/libicui18n.so"
)
endif()
foreach(_icu_entry IN ITEMS "libicuuc:kLibicuuc" "libicui18n:kLibicui18n")
    string(REPLACE ":" ";" _parts "${_icu_entry}")
    list(GET _parts 0 _icu_lib)
    list(GET _parts 1 _icu_name)
    set(_header "${CMAKE_BINARY_DIR}/generated/sysroot_${_icu_lib}.h")
    armbat_embed_binary("${_icu_build_dir}/${_icu_lib}.so" "${_header}" "sysroot_${_icu_lib}"
        "${_icu_name}")
    list(APPEND _sysroot_header_list "${_header}")
endforeach()

# Android 7's Roboto (third_party/roboto), for a guest that reads the phone's
# font list as Android 7 wrote it.
foreach(_font IN ITEMS RobotoRegular:Roboto-Regular RobotoBold:Roboto-Bold
        RobotoItalic:Roboto-Italic RobotoCondensedBold:RobotoCondensed-Bold)
    string(REPLACE ":" ";" _parts "${_font}")
    list(GET _parts 0 _font_name)
    list(GET _parts 1 _font_file)
    string(TOLOWER "font_${_font_name}" _font_ns)
    set(_header "${CMAKE_BINARY_DIR}/generated/${_font_ns}.h")
    armbat_embed_binary("${PROJECT_SOURCE_DIR}/third_party/roboto/${_font_file}.ttf" "${_header}"
        "${_font_ns}" "k${_font_name}")
    list(APPEND _sysroot_header_list "${_header}")
endforeach()

set(_newer_libc_header "${CMAKE_BINARY_DIR}/generated/sysroot_libc.h")
armbat_embed_binary("${_newer_libc}" "${_newer_libc_header}" sysroot_libc kLibc)
list(APPEND _sysroot_header_list "${_newer_libc_header}")

set(_boot_header "${CMAKE_BINARY_DIR}/generated/guest_boot.h")
armbat_embed_binary("${_sysroot_boot}" "${_boot_header}" guest_boot kBoot)

add_custom_target(guest_sysroot DEPENDS ${_sysroot_header_list} "${_boot_header}")
add_dependencies(guest_sysroot icu_guest)

# --- Guest platform shims ----------------------------------------------------
# A game links against libEGL, libGLESv2, libandroid, liblog, libOpenSLES and
# friends. The device's implementations cannot run here (they talk to real
# drivers), so the container answers those APIs itself. The guest still has to
# load a library with that name and resolve every imported symbol, so each shim
# exports the platform's own API surface - taken from the NDK's API-24 stub
# library - as trampolines that trap into the HLE registry by symbol name.
set(_shim_work "${CMAKE_BINARY_DIR}/shims")
set(_shim_libraries
    libEGL libGLESv1_CM libGLESv2 libGLESv3 libandroid libjnigraphics liblog libmediandk
    libOpenSLES libOpenMAXAL libcamera2ndk)
set(_shim_outputs "")
# The generator reads the NDK stubs; a re-installed NDK has to rebuild the shims.
set(_shim_stub_deps "")
foreach(_library IN LISTS _shim_libraries)
    if(_library STREQUAL "libOpenMAXAL")  # nothing stands behind it, see _late_libraries
        list(APPEND _shim_outputs "${_shim_work}/lib/_ibOpenMAXAL.so")
    else()
        list(APPEND _shim_outputs "${_shim_work}/lib/${_library}.so")
    endif()
    file(GLOB _stubs
        "${ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/lib/arm-linux-androideabi/24/${_library}.so")
    list(APPEND _shim_stub_deps ${_stubs})
endforeach()
tb32_guest_command(
    OUTPUT ${_shim_outputs}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shim_work}/lib"
    # -B: the generator imports gen_gles_thunks.py; no __pycache__ in the source tree.
    COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}"
            --gl "${PROJECT_SOURCE_DIR}/third_party/registry/gl.xml" ${_shim_libraries}
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            "${PROJECT_SOURCE_DIR}/tools/gen_gles_thunks.py"
            "${PROJECT_SOURCE_DIR}/third_party/registry/gl.xml" ${_shim_stub_deps}
    COMMENT "Building the guest platform shim libraries"
    VERBATIM
)
# AAudio arrived in API 26 and gained calls in 28, so its shim is taken from
# the API-28 stub library; the container forwards it to the platform's
# libaaudio (src/hle/guest_aaudio.cpp).
set(_aaudio_shim "${_shim_work}/lib/libaaudio.so")
file(GLOB _aaudio_stub
    "${ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/lib/arm-linux-androideabi/28/libaaudio.so")
tb32_guest_command(
    OUTPUT "${_aaudio_shim}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shim_work}/lib"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}" --api 28 libaaudio
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py" ${_aaudio_stub}
    COMMENT "Building the guest AAudio shim library"
    VERBATIM
)
list(APPEND _shim_outputs "${_aaudio_shim}")
# libnativewindow (API 26) carries the AHardwareBuffer and ANativeWindow calls
# libandroid also exports. Its shim is taken from the API-33 stub: every call up
# to that level has a registry entry (guest_hardware_buffer.cpp,
# guest_android.cpp, guest_platform.cpp). The API-34 parcel calls take an
# AParcel from libbinder_ndk, which no guest gets.
set(_nativewindow_shim "${_shim_work}/lib/libnativewindow.so")
file(GLOB _nativewindow_stub
    "${ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/lib/arm-linux-androideabi/33/libnativewindow.so")
tb32_guest_command(
    OUTPUT "${_nativewindow_shim}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shim_work}/lib"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}" --api 33 libnativewindow
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py" ${_nativewindow_stub}
    COMMENT "Building the guest libnativewindow shim library"
    VERBATIM
)
list(APPEND _shim_outputs "${_nativewindow_shim}")
# libvulkan: the Vulkan bridge (src/hle/guest_vulkan.cpp). The API-35 stub
# carries the 1.3 core entry points the platform loader exports.
set(_vulkan_shim "${_shim_work}/lib/libvulkan.so")
file(GLOB _vulkan_stub
    "${ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/lib/arm-linux-androideabi/35/libvulkan.so")
tb32_guest_command(
    OUTPUT "${_vulkan_shim}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shim_work}/lib"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}" --api 35 libvulkan
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py" ${_vulkan_stub}
    COMMENT "Building the guest Vulkan shim library"
    VERBATIM
)
list(APPEND _shim_outputs "${_vulkan_shim}")
# Libraries newer than API 24, whole: a guest that links one loads. MIDI, NDK
# binder and NNAPI answer that there is no device (src/hle/guest_api_errors.cpp),
# so like OpenMAX AL they go by a hidden name, _ib<...>.so, that only
# src/kernel/refused_imports.cpp leads to: dlopen of the real one still fails.
# libnativehelper and libsync are src/hle/guest_newer_api.cpp.
set(_late_libraries libamidi libbinder_ndk libneuralnetworks libnativehelper libsync)
set(_late_shims "")
set(_late_stubs "")
foreach(_library IN LISTS _late_libraries)
    if(_library MATCHES "^lib(amidi|binder_ndk|neuralnetworks)$")
        list(APPEND _late_shims "${_shim_work}/lib/_ib${CMAKE_MATCH_1}.so")
    else()
        list(APPEND _late_shims "${_shim_work}/lib/${_library}.so")
    endif()
    file(GLOB _stubs
        "${ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/lib/arm-linux-androideabi/35/${_library}.so")
    list(APPEND _late_stubs ${_stubs})
endforeach()
tb32_guest_command(
    OUTPUT ${_late_shims}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_shim_work}/lib"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}" --api 35 ${_late_libraries}
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py" ${_late_stubs}
    COMMENT "Building the guest shims of the libraries newer than API 24"
    VERBATIM
)
list(APPEND _shim_outputs ${_late_shims})
# libicu (API 31): the C names without a version over the guest's own ICU.
set(_icu_shim "${_shim_work}/icu/lib/libicu.so")
tb32_guest_command(
    OUTPUT "${_icu_shim}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}/icu" --icu "${_icu_build_dir}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            "${_icu_build_dir}/libicuuc.so" "${_icu_build_dir}/libicui18n.so"
    COMMENT "Building the guest libicu"
    VERBATIM
)
# c.so: the libc, libm, libz and libdl calls newer than the guest's Android 7
# (runtime/guest/newer.c and the NDK's static libc for the rest), and a trap
# under a hidden name for each platform call no shim above exports
# (refused_names.inc, src/kernel/refused_imports.cpp). Only what newer.map names comes
# out; everything it uses comes from the guest's own libc.
set(_newer_so "${_guest_lib_dir}/c.so")
tb32_guest_command(
    OUTPUT "${_shim_work}/newer.S" "${_shim_work}/newer.map" "${_shim_work}/refused_names.inc"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py"
            --ndk "${ANDROID_NDK}" --out "${_shim_work}" --newer "${_sysroot_dir}/lib"
            "${_guest_props_so}" "${_guest_compat_so}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_platform_shims.py" ${_shim_outputs}
            "${_guest_props_so}" "${_guest_compat_so}"
    COMMENT "Listing the Android calls newer than the guest's libraries"
    VERBATIM
)
armbat_guest_module("${_newer_so}" "c.so"
    "${PROJECT_SOURCE_DIR}/runtime/guest/newer.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_ARCH_FLAGS};-O2;-fPIC;-shared;-Wall;-Wextra;-nostdlib;-Wl,--build-id=none;-Wl,--no-undefined;-Wl,--gc-sections;-Wl,--hash-style=both"
    "${_shim_work}/newer.S" "${_shim_work}/newer.map"
    "${_sysroot_dir}/lib/libc.so" "${_sysroot_dir}/lib/libdl.so"
    "${_crt_dir}/../libc.a" "${_crt_dir}/../libm.a")
# Android 4's private libstagefright, libutils and libui, as far as old Adobe AIR
# links them (runtime/guest/oldmedia.cpp): one source, each under a hidden name
# of its own, because the linker opens every DT_NEEDED by its file name.
set(_oldmedia_headers "")
set(_oldmedia_flags ${ARMBAT_GUEST_LINKED_CXX_FLAGS} "-std=c++17" "-Wall" "-Wextra" "-nostdlib++"
    "-Wl,--no-undefined" "-Wl,--hash-style=both"
    "-Wl,--version-script=${PROJECT_SOURCE_DIR}/runtime/guest/oldmedia.map")
foreach(_entry IN ITEMS stagefright:kStagefright utils:kUtils ui:kUi)
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _library)
    list(GET _parts 1 _name)
    set(_oldmedia_so "${_guest_lib_dir}/_ib${_library}.so")
    armbat_guest_module("${_oldmedia_so}" "_ib${_library}.so"
        "${PROJECT_SOURCE_DIR}/runtime/guest/oldmedia.cpp" "${ARMBAT_GUEST_CXX}" "${_oldmedia_flags}")
    set(_oldmedia_header "${CMAKE_BINARY_DIR}/generated/guest_ib${_library}.h")
    armbat_embed_binary("${_oldmedia_so}" "${_oldmedia_header}" guest_oldmedia "${_name}")
    list(APPEND _oldmedia_headers "${_oldmedia_header}")
endforeach()
set(_newer_header "${CMAKE_BINARY_DIR}/generated/guest_newer.h")
armbat_embed_binary("${_newer_so}" "${_newer_header}" guest_newer kNewer)
add_custom_target(guest_shims DEPENDS ${_shim_outputs} "${_icu_shim}" "${_newer_so}")
add_dependencies(guest_shims icu_guest)

# One embedded image per shim, so the runtime carries them inside the JNI
# library and writes them into the guest sysroot on first launch.
set(_shim_embeds
    "libEGL:libegl:kEgl"
    "libGLESv1_CM:libglesv1:kGlesv1"
    "libGLESv2:libglesv2:kGlesv2"
    "libGLESv3:libglesv3:kGlesv3"
    "libandroid:libandroid:kAndroid"
    "libjnigraphics:libjnigraphics:kJnigraphics"
    "liblog:liblog:kLog"
    "libmediandk:libmediandk:kMediandk"
    "libOpenSLES:libopensles:kOpensles"
    "libaaudio:libaaudio:kAaudio"
    "libnativewindow:libnativewindow:kNativewindow"
    "libvulkan:libvulkan:kVulkan"
    "libcamera2ndk:libcamera2ndk:kCamera2ndk"
    "_ibOpenMAXAL:libopenmaxal:kOpenmaxal"
    "_ibamidi:libamidi:kAmidi"
    "_ibbinder_ndk:libbinder_ndk:kBinderNdk"
    "_ibneuralnetworks:libneuralnetworks:kNeuralnetworks"
    "libnativehelper:libnativehelper:kNativehelper"
    "libsync:libsync:kSync"
)
set(_icu_header "${CMAKE_BINARY_DIR}/generated/shim_libicu.h")
armbat_embed_binary("${_icu_shim}" "${_icu_header}" shims kIcu)
set(_shim_header_list "${_newer_header}" "${_icu_header}" "${_shim_work}/refused_names.inc"
    ${_oldmedia_headers})
foreach(_entry IN LISTS _shim_embeds)
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _library)
    list(GET _parts 1 _stem)
    list(GET _parts 2 _name)
    set(_header "${CMAKE_BINARY_DIR}/generated/shim_${_stem}.h")
    armbat_embed_binary("${_shim_work}/lib/${_library}.so" "${_header}" shims "${_name}")
    list(APPEND _shim_header_list "${_header}")
endforeach()
add_custom_target(guest_shim_headers DEPENDS ${_shim_header_list})
add_dependencies(guest_shim_headers icu_guest)
add_dependencies(armbat_core guest_shim_headers)
target_include_directories(armbat_core PRIVATE "${_shim_work}")

# --- Vulkan bridge thunks (Throwback32) ---------------------------------------
# tools/gen_vulkan_thunks.py reads the Khronos registry and writes the 32-to-64
# bit thunks guest_vulkan.cpp includes, plus a C file of static asserts that
# pins every converted structure's guest size and offsets. Compiling that file
# for ARMv7 proves the generator's layout model matches the guest compiler's.
set(_vk_registry "${PROJECT_SOURCE_DIR}/third_party/registry/vk.xml")
set(_vk_thunks "${CMAKE_BINARY_DIR}/generated/vulkan_thunks.inc")
set(_vk_layout "${CMAKE_BINARY_DIR}/generated/vulkan_layout_check.c")
set(_vk_layout_obj "${CMAKE_BINARY_DIR}/generated/vulkan_layout_check.o")
add_custom_command(
    OUTPUT "${_vk_thunks}" "${_vk_layout}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_vulkan_thunks.py"
            --registry "${_vk_registry}" --host "${_vk_thunks}" --check "${_vk_layout}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_vulkan_thunks.py" "${_vk_registry}"
    COMMENT "Generating the Vulkan bridge thunks"
    VERBATIM
)
tb32_guest_command(
    OUTPUT "${_vk_layout_obj}"
    COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_ARCH_FLAGS} -c "${_vk_layout}"
            -o "${_vk_layout_obj}"
    DEPENDS "${_vk_layout}"
    COMMENT "Checking the Vulkan bridge's 32-bit structure layouts"
    VERBATIM
)
add_custom_target(vulkan_thunks DEPENDS "${_vk_thunks}" "${_vk_layout_obj}")
add_dependencies(armbat_core vulkan_thunks)
set_source_files_properties(src/hle/guest_vulkan.cpp PROPERTIES OBJECT_DEPENDS "${_vk_thunks}")

# --- GLES/EGL generated entry points (Throwback32) ----------------------------
# tools/gen_gles_thunks.py reads gl.xml and egl.xml and writes the forwarders,
# aliases and extension tables guest_gles_ext.cpp includes.
set(_gl_registry "${PROJECT_SOURCE_DIR}/third_party/registry/gl.xml")
set(_egl_registry "${PROJECT_SOURCE_DIR}/third_party/registry/egl.xml")
set(_gles_thunks "${CMAKE_BINARY_DIR}/generated/gles_thunks.inc")
add_custom_command(
    OUTPUT "${_gles_thunks}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/gen_gles_thunks.py"
            --gl "${_gl_registry}" --egl "${_egl_registry}" --out "${_gles_thunks}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tools/gen_gles_thunks.py" "${_gl_registry}" "${_egl_registry}"
    COMMENT "Generating the GLES/EGL entry points"
    VERBATIM
)
add_custom_target(gles_thunks DEPENDS "${_gles_thunks}")
add_dependencies(armbat_core gles_thunks)
set_source_files_properties(src/hle/guest_gles_ext.cpp PROPERTIES OBJECT_DEPENDS "${_gles_thunks}")

# --- Guest worker stub -------------------------------------------------------
# Platform threads (ART) cannot hold an ARM frame: their registers, stack and
# TLS are the host's, and two of them can be in guest code at once. This stub
# gives the container real guest threads to run such a call on -- see
# runtime/guest/attach.c and GuestContainer::RunOnGuestWorker.
set(_guest_attach_so "${_guest_lib_dir}/libarmbat_attach.so")
set(_guest_attach_header "${CMAKE_BINARY_DIR}/generated/guest_attach.h")

armbat_guest_module("${_guest_attach_so}" libarmbat_attach.so
    "${PROJECT_SOURCE_DIR}/runtime/guest/attach.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_LINKED_FLAGS}")
armbat_embed_binary("${_guest_attach_so}" "${_guest_attach_header}"
    guest_attach kAttach)

add_custom_target(guest_attach DEPENDS "${_guest_attach_header}")
add_dependencies(armbat_core guest_attach)

# --- ELF32 loader fixtures ---------------------------------------------------
# Consumed by the loader selftest only; the APK build never reaches them.
set(_guest_lib_so "${_guest_lib_dir}/libguesttest.so")
set(_guest_lib_missing_so "${_guest_lib_dir}/libguesttest_missing.so")
set(_guest_lib_imports_so "${_guest_lib_dir}/libguesttest_imports.so")
set(_guest_lib_syscalls_so "${_guest_lib_dir}/libguesttest_syscalls.so")
set(_guest_stub_so "${_guest_lib_dir}/libc.so")
set(_guest_lib_needed_so "${_guest_lib_dir}/libguesttest_needed.so")
set(_guest_lib_real_so "${_guest_lib_dir}/libguesttest_real.so")
set(_guest_lib_cpp_so "${_guest_lib_dir}/libguesttest_cpp.so")
set(_guest_lib_stdio_so "${_guest_lib_dir}/libguesttest_stdio.so")
set(_guest_lib_pthread_so "${_guest_lib_dir}/libguesttest_pthread.so")
set(_guest_lib_cppstdlib_so "${_guest_lib_dir}/libguesttest_cppstdlib.so")
set(_guest_lib_dep_so "${_guest_lib_dir}/libguesttest_dep.so")
set(_guest_libcxx_so "${_guest_lib_dir}/libc++_shared.so")
set(_guest_test_apk "${_guest_lib_dir}/armbat-test.apk")
set(_guest_test_apk_armeabi "${_guest_lib_dir}/armbat-test-armeabi.apk")
set(_guest_lib_header "${CMAKE_BINARY_DIR}/generated/guest_lib.h")
set(_guest_lib_missing_header "${CMAKE_BINARY_DIR}/generated/guest_lib_missing.h")
set(_guest_lib_imports_header "${CMAKE_BINARY_DIR}/generated/guest_lib_imports.h")
set(_guest_lib_syscalls_header "${CMAKE_BINARY_DIR}/generated/guest_lib_syscalls.h")
set(_guest_lib_needed_header "${CMAKE_BINARY_DIR}/generated/guest_lib_needed.h")
set(_guest_lib_real_header "${CMAKE_BINARY_DIR}/generated/guest_lib_real.h")
set(_guest_lib_cpp_header "${CMAKE_BINARY_DIR}/generated/guest_lib_cpp.h")
set(_guest_lib_stdio_header "${CMAKE_BINARY_DIR}/generated/guest_lib_stdio.h")
set(_guest_lib_pthread_header "${CMAKE_BINARY_DIR}/generated/guest_lib_pthread.h")
set(_guest_lib_cppstdlib_header "${CMAKE_BINARY_DIR}/generated/guest_lib_cppstdlib.h")
set(_guest_libcxx_header "${CMAKE_BINARY_DIR}/generated/guest_libcxx.h")
set(_guest_test_apk_header "${CMAKE_BINARY_DIR}/generated/guest_apk.h")
set(_guest_test_apk_armeabi_header "${CMAKE_BINARY_DIR}/generated/guest_apk_armeabi.h")

# The arm32 libc++ that ships with the NDK. It is the same file the app's asset
# folder carries, so the CLI and the APK run against identical input.
set(_ndk_libcxx
    "${_tool_dir}/../sysroot/usr/lib/arm-linux-androideabi/libc++_shared.so")

# One library per loader/ELF case: unresolved import, libc imports, raw
# syscalls, DT_NEEDED, C++ with and without the standard library, stdio,
# pthreads, and a library that depends on another one from the same APK.
armbat_guest_module("${_guest_lib_so}" libguesttest.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}")
armbat_embed_binary("${_guest_lib_so}" "${_guest_lib_header}" guest_lib kGuestLib)

armbat_guest_module("${_guest_lib_missing_so}" libguesttest_missing.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_missing.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}")
armbat_embed_binary("${_guest_lib_missing_so}" "${_guest_lib_missing_header}"
    guest_lib_missing kMissingLib)

armbat_guest_module("${_guest_lib_imports_so}" libguesttest_imports.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_imports.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}")
armbat_embed_binary("${_guest_lib_imports_so}" "${_guest_lib_imports_header}"
    guest_lib_imports kImportsLib)

armbat_guest_module("${_guest_lib_syscalls_so}" libguesttest_syscalls.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_syscalls.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}")
armbat_embed_binary("${_guest_lib_syscalls_so}" "${_guest_lib_syscalls_header}"
    guest_lib_syscalls kSyscallsLib)

armbat_guest_module("${_guest_stub_so}" libc.so
    "${PROJECT_SOURCE_DIR}/tests/guest/libc_stub.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}")

armbat_guest_module("${_guest_lib_needed_so}" libguesttest_needed.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_needed.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}" "${_guest_stub_so}")
armbat_embed_binary("${_guest_lib_needed_so}" "${_guest_lib_needed_header}"
    guest_lib_needed kNeededLib)

armbat_guest_module("${_guest_lib_real_so}" libguesttest_real.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_real.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_LINKED_FLAGS}")
armbat_embed_binary("${_guest_lib_real_so}" "${_guest_lib_real_header}"
    guest_lib_real kRealLib)

armbat_guest_module("${_guest_lib_cpp_so}" libguesttest_cpp.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_cpp.cpp"
    "${ARMBAT_GUEST_CXX}" "${ARMBAT_GUEST_LINKED_CXX_FLAGS}")
armbat_embed_binary("${_guest_lib_cpp_so}" "${_guest_lib_cpp_header}"
    guest_lib_cpp kCppLib)

armbat_guest_module("${_guest_lib_stdio_so}" libguesttest_stdio.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_stdio.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_LINKED_FLAGS}")
armbat_embed_binary("${_guest_lib_stdio_so}" "${_guest_lib_stdio_header}"
    guest_lib_stdio kStdioLib)

armbat_guest_module("${_guest_lib_pthread_so}" libguesttest_pthread.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_pthread.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_LINKED_FLAGS}")
armbat_embed_binary("${_guest_lib_pthread_so}" "${_guest_lib_pthread_header}"
    guest_lib_pthread kPthreadLib)

armbat_guest_module("${_guest_lib_cppstdlib_so}" libguesttest_cppstdlib.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_cppstdlib.cpp"
    "${ARMBAT_GUEST_CXX}" "${ARMBAT_GUEST_LINKED_STD_FLAGS}")
armbat_embed_binary("${_guest_lib_cppstdlib_so}" "${_guest_lib_cppstdlib_header}"
    guest_lib_cppstdlib kCppStdLib)

# The real arm32 libc++ from the NDK. Debug info is stripped so the embedded copy
# stays around 1.2 MiB; the app will ship the same file as an asset.
tb32_guest_command(
    OUTPUT "${_guest_libcxx_so}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_guest_lib_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_ndk_libcxx}" "${_guest_libcxx_so}"
    COMMAND "${_strip}" --strip-debug "${_guest_libcxx_so}"
    DEPENDS "${_ndk_libcxx}"
    COMMENT "Staging the ARMv7 libc++"
    VERBATIM
)
armbat_embed_binary("${_guest_libcxx_so}" "${_guest_libcxx_header}"
    guest_libcxx kLibcxx)

# An application library that depends on another library from the same APK.
armbat_guest_module("${_guest_lib_dep_so}" libguesttest_dep.so
    "${PROJECT_SOURCE_DIR}/tests/guest/native_lib_dep.c"
    "${ARMBAT_GUEST_CC}" "${ARMBAT_GUEST_BARE_FLAGS}" "${_guest_lib_so}")

add_custom_command(
    OUTPUT "${_guest_test_apk}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_guest_lib_so}" --extra-library "${_guest_lib_dep_so}"
            --output "${_guest_test_apk}"
    DEPENDS "${_guest_lib_so}" "${_guest_lib_dep_so}"
            "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Building the APK fixture"
    VERBATIM
)
armbat_embed_binary("${_guest_test_apk}" "${_guest_test_apk_header}"
    guest_apk_fixture kTestApk)

# The same archive as Android packaged it before armeabi-v7a existed: the
# libraries live in lib/armeabi, and the container has to find them there.
add_custom_command(
    OUTPUT "${_guest_test_apk_armeabi}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_guest_lib_so}" --extra-library "${_guest_lib_dep_so}"
            --abi armeabi --output "${_guest_test_apk_armeabi}"
    DEPENDS "${_guest_lib_so}" "${_guest_lib_dep_so}"
            "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Building the legacy-ABI APK fixture"
    VERBATIM
)
armbat_embed_binary("${_guest_test_apk_armeabi}" "${_guest_test_apk_armeabi_header}"
    guest_apk_armeabi kTestApk)

add_custom_target(guest_libs DEPENDS
    "${_guest_lib_header}"
    "${_guest_lib_missing_header}"
    "${_guest_lib_imports_header}"
    "${_guest_lib_syscalls_header}"
    "${_guest_lib_needed_header}"
    "${_guest_lib_real_header}"
    "${_guest_lib_cpp_header}"
    "${_guest_lib_stdio_header}"
    "${_guest_lib_pthread_header}"
    "${_guest_lib_cppstdlib_header}"
    "${_guest_libcxx_header}"
    "${_guest_test_apk_header}"
    "${_guest_test_apk_armeabi_header}")
add_dependencies(armbat_selftest guest_libs)

# --- Speed tests (Throwback32) -------------------------------------------------
# Our `cpubench` and `fpops` programs (tests/bench) and the tests/speed programs
# (`neonf`, `fastcalls`), each built three ways from one
# unmodified source: an ARMv7 library whose `main` throwback32-run calls
# through the JIT, an ARMv7 executable for the platform's own translator, and a
# native arm64 executable (tests/CMakeLists.txt). Every build disables
# auto-vectorization so the ratio measures translation, not the vectorizer, and
# floating-point contraction so ARMv7 and arm64 round the same way.
set(TB32_BENCH_DIR "${PROJECT_SOURCE_DIR}/tests/bench")
set(TB32_SPEED_DIR "${PROJECT_SOURCE_DIR}/tests/speed")
set(_tb32_bench_flags ${ARMBAT_GUEST_LINKED_FLAGS} "-fno-vectorize" "-fno-slp-vectorize"
    "-ffp-contract=off" "-lm")
set(_tb32_bench_exe_flags ${ARMBAT_GUEST_ARCH_FLAGS}
    "-O2" "-fPIE" "-pie" "-fno-vectorize" "-fno-slp-vectorize" "-ffp-contract=off"
    "-Wl,--build-id=none" "-lm")
set(_tb32_bench_dir "${CMAKE_BINARY_DIR}/bench")
set(_tb32_bench_outputs)
# tests/signals/signals.c, the Tango hard-case probes in tests/hard (rows H1
# and H2), the SQLite-WAL/MMKV mapping test (mapshared), the thread-churn
# guest (threadchurn, driven by tb32-thread-churn), the lock-free stack ABA
# guest (abastack), the AF_UNIX socket-name test (unixsock), the FIFO test
# (fifo), the temporary-file test (tmpfile), the system-call test (syscalls),
# the name-lookup test (names), the compiler's memory helpers (structcopy) and
# the ARMv5/ARMv6 lock test (oldlocks) are not speed tests but are built the same way: the library runs
# under throwback32-run, the executable is the native reference.
set(_tb32_bench_list
    "cpubench=${TB32_BENCH_DIR}/cpubench.c"
    "fpops=${TB32_BENCH_DIR}/fpops.c"
    "neonf=${TB32_SPEED_DIR}/neonf.c"
    "fastcalls=${TB32_SPEED_DIR}/fastcalls.c"
    "signals=${PROJECT_SOURCE_DIR}/tests/signals/signals.c"
    "t32hard=${PROJECT_SOURCE_DIR}/tests/hard/t32hard.c"
    "toppage=${PROJECT_SOURCE_DIR}/tests/hard/toppage.c"
    "mapshared=${PROJECT_SOURCE_DIR}/tests/hard/mapshared.c"
    "threadchurn=${PROJECT_SOURCE_DIR}/tests/hard/threadchurn.c"
    "abastack=${PROJECT_SOURCE_DIR}/tests/hard/abastack.c"
    "unixsock=${PROJECT_SOURCE_DIR}/tests/hard/unixsock.c"
    "fifo=${PROJECT_SOURCE_DIR}/tests/hard/fifo.c"
    "tmpfile=${PROJECT_SOURCE_DIR}/tests/hard/tmpfile.c"
    "crash=${PROJECT_SOURCE_DIR}/tests/hard/crash.c"
    "syscalls=${PROJECT_SOURCE_DIR}/tests/hard/syscalls.c"
    "names=${PROJECT_SOURCE_DIR}/tests/hard/names.c"
    "structcopy=${PROJECT_SOURCE_DIR}/tests/hard/structcopy.c"
    "oldlocks=${PROJECT_SOURCE_DIR}/tests/hard/oldlocks.c")
foreach(_tb32_entry IN LISTS _tb32_bench_list)
    string(REPLACE "=" ";" _tb32_parts "${_tb32_entry}")
    list(GET _tb32_parts 0 _tb32_name)
    list(GET _tb32_parts 1 _tb32_source)
    set(_tb32_so "${_guest_lib_dir}/libtb32_${_tb32_name}.so")
    set(_tb32_apk "${_tb32_bench_dir}/tb32-${_tb32_name}.apk")
    set(_tb32_exe "${_tb32_bench_dir}/tb32-arm32-${_tb32_name}")
    armbat_guest_module("${_tb32_so}" "libtb32_${_tb32_name}.so" "${_tb32_source}"
        "${ARMBAT_GUEST_CC}" "${_tb32_bench_flags}")
    add_custom_command(
        OUTPUT "${_tb32_apk}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
                --library "${_tb32_so}" --name "libtb32_${_tb32_name}.so"
                --output "${_tb32_apk}"
        DEPENDS "${_tb32_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
        COMMENT "Packaging tb32-${_tb32_name}.apk"
        VERBATIM
    )
    tb32_guest_command(
        OUTPUT "${_tb32_exe}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
        COMMAND "${ARMBAT_GUEST_CC}" ${_tb32_bench_exe_flags} "${_tb32_source}" -o "${_tb32_exe}"
        COMMAND "${_strip}" --strip-debug "${_tb32_exe}"
        DEPENDS "${_tb32_source}"
        COMMENT "Building tb32-arm32-${_tb32_name}"
        VERBATIM
    )
    list(APPEND _tb32_bench_outputs "${_tb32_apk}" "${_tb32_exe}")
endforeach()
# The guest half of tb32-crossing-bench (tests/speed), and a program of its own
# for the calls that need no Java runtime and no GLES. Its native builds are
# static (below).
set(_tb32_crossing_so "${_guest_lib_dir}/libtb32_crossing.so")
set(_tb32_crossing_apk "${_tb32_bench_dir}/tb32-crossing.apk")
tb32_guest_command(
    OUTPUT "${_tb32_crossing_so}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_guest_lib_dir}"
    COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_ARCH_FLAGS} "-O2" "-fPIC" "-shared"
            "-Wl,--build-id=none" "-Wl,-soname,libtb32_crossing.so"
            "${TB32_SPEED_DIR}/crossing.c" -o "${_tb32_crossing_so}" "-lGLESv2" "-lm"
    DEPENDS "${TB32_SPEED_DIR}/crossing.c"
    COMMENT "Building libtb32_crossing.so"
    VERBATIM
)
add_custom_command(
    OUTPUT "${_tb32_crossing_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_crossing_so}" --name "libtb32_crossing.so"
            --output "${_tb32_crossing_apk}"
    DEPENDS "${_tb32_crossing_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-crossing.apk"
    VERBATIM
)
list(APPEND _tb32_bench_outputs "${_tb32_crossing_apk}")
add_custom_target(tb32_bench_guests ALL DEPENDS ${_tb32_bench_outputs})

# The same programs as static executables, for 64-bit and for 32-bit ARM:
# a plain Linux kernel runs them with no Android around, so an aarch64 host
# build has its native baseline, and a CPU that still runs 32-bit user code
# gives the speed of the guest's own instructions (tools/bench/arm64_bench.py).
# Same compiler and flags as the guest library. TB32_STATIC leaves out what a
# static program cannot have: `fastcalls` looks up libc.so by name, `crossing`
# has loops for JNI and GLES.
if(ARMBAT_HOST_BUILD)
    set(_tb32_static_flags "-O2" "-static" "-DTB32_STATIC" "-fno-vectorize" "-fno-slp-vectorize" "-ffp-contract=off"
        "-Wl,--build-id=none" "-Wl,--strip-debug")
    set(_tb32_static_outputs)
    foreach(_tb32_entry
            "cpubench=${TB32_BENCH_DIR}/cpubench.c"
            "fpops=${TB32_BENCH_DIR}/fpops.c"
            "neonf=${TB32_SPEED_DIR}/neonf.c"
            "fastcalls=${TB32_SPEED_DIR}/fastcalls.c"
            "crossing=${TB32_SPEED_DIR}/crossing.c")
        string(REPLACE "=" ";" _tb32_parts "${_tb32_entry}")
        list(GET _tb32_parts 0 _tb32_name)
        list(GET _tb32_parts 1 _tb32_source)
        foreach(_tb32_arch arm32 arm64)
            set(_tb32_arch_flags "--target=aarch64-linux-android21")
            if(_tb32_arch STREQUAL "arm32")
                set(_tb32_arch_flags ${ARMBAT_GUEST_ARCH_FLAGS})
            endif()
            set(_tb32_exe "${_tb32_bench_dir}/tb32-static-${_tb32_arch}-${_tb32_name}")
            tb32_guest_command(
                OUTPUT "${_tb32_exe}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
                COMMAND "${ARMBAT_GUEST_CC}" ${_tb32_arch_flags} ${_tb32_static_flags}
                        "${_tb32_source}" -o "${_tb32_exe}" -lm
                DEPENDS "${_tb32_source}"
                COMMENT "Building tb32-static-${_tb32_arch}-${_tb32_name}"
                VERBATIM
            )
            list(APPEND _tb32_static_outputs "${_tb32_exe}")
        endforeach()
    endforeach()
    add_custom_target(tb32_bench_static DEPENDS ${_tb32_static_outputs})
endif()

# The libraries tb32-guest-file loads by path from a folder outside any
# archive (tests/hard/sysload.c): libtb32_sysload.so needs
# libtb32_sysload_dep.so, and so does libtb32_sysload_orphan.so, which the test
# loads from a folder without it.
set(_tb32_sysload_dir "${_tb32_bench_dir}/sysload")
set(_tb32_sysload_dep "${_tb32_sysload_dir}/libtb32_sysload_dep.so")
set(_tb32_sysload_outputs "${_tb32_sysload_dep}")
tb32_guest_command(
    OUTPUT "${_tb32_sysload_dep}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_sysload_dir}"
    COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_LINKED_FLAGS} "-Wl,-soname,libtb32_sysload_dep.so"
            "${PROJECT_SOURCE_DIR}/tests/hard/sysload_dep.c" -o "${_tb32_sysload_dep}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tests/hard/sysload_dep.c"
    COMMENT "Building libtb32_sysload_dep.so"
    VERBATIM
)
foreach(_tb32_sysload_name IN ITEMS sysload sysload_orphan)
    set(_tb32_sysload_so "${_tb32_sysload_dir}/libtb32_${_tb32_sysload_name}.so")
    tb32_guest_command(
        OUTPUT "${_tb32_sysload_so}"
        COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_LINKED_FLAGS}
                "-Wl,-soname,libtb32_${_tb32_sysload_name}.so"
                "${PROJECT_SOURCE_DIR}/tests/hard/${_tb32_sysload_name}.c" "${_tb32_sysload_dep}"
                -o "${_tb32_sysload_so}"
        DEPENDS "${PROJECT_SOURCE_DIR}/tests/hard/${_tb32_sysload_name}.c" "${_tb32_sysload_dep}"
        COMMENT "Building libtb32_${_tb32_sysload_name}.so"
        VERBATIM
    )
    list(APPEND _tb32_sysload_outputs "${_tb32_sysload_so}")
endforeach()
# tb32-late-library's archive: libtb32_sysload.so without its dependency, so
# the launch cannot open it until the test loads libtb32_sysload_dep.so by
# path (Facebook's libterminate_handler_manager.so and libdexload.so).
set(_tb32_sysload_late_apk "${_tb32_bench_dir}/tb32-sysload-late.apk")
add_custom_command(
    OUTPUT "${_tb32_sysload_late_apk}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_sysload_dir}/libtb32_sysload.so" --name "libtb32_sysload.so"
            --output "${_tb32_sysload_late_apk}"
    DEPENDS "${_tb32_sysload_dir}/libtb32_sysload.so" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-sysload-late.apk"
    VERBATIM
)
list(APPEND _tb32_sysload_outputs "${_tb32_sysload_late_apk}")
add_custom_target(tb32_sysload_guests ALL DEPENDS ${_tb32_sysload_outputs})

# tests/property/library_order.cpp's game (tests/hard/apportable.c): libv.so, a
# library that asks it, two that ask through another one, one with the name of a
# system library, one that asks it, and one on its own. And a mod with its engine
# (tests/hard/mod_order.c).
set(_tb32_apportable_dir "${_tb32_bench_dir}/apportable")
set(_tb32_apportable_outputs)
foreach(_tb32_library IN ITEMS v: one:v two:one three:two icuuc:v four:icuuc own:)
    string(REPLACE ":" ";" _tb32_library "${_tb32_library}")
    list(GET _tb32_library 0 _tb32_name)
    list(GET _tb32_library 1 _tb32_asks)
    set(_tb32_flags "-DTB32_NAME=${_tb32_name}")
    set(_tb32_asked)
    if(_tb32_name STREQUAL "v")
        set(_tb32_flags "-DTB32_ROOT")
    elseif(_tb32_asks)
        list(APPEND _tb32_flags "-DTB32_ASKS=${_tb32_asks}_path")
        set(_tb32_asked "${_tb32_apportable_dir}/lib${_tb32_asks}.so")
    endif()
    set(_tb32_library_so "${_tb32_apportable_dir}/lib${_tb32_name}.so")
    tb32_guest_command(
        OUTPUT "${_tb32_library_so}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_apportable_dir}"
        COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_LINKED_FLAGS} "-Wl,-soname,lib${_tb32_name}.so" ${_tb32_flags}
                "${PROJECT_SOURCE_DIR}/tests/hard/apportable.c" ${_tb32_asked} -o "${_tb32_library_so}"
        DEPENDS "${PROJECT_SOURCE_DIR}/tests/hard/apportable.c" ${_tb32_asked}
        COMMENT "Building apportable/lib${_tb32_name}.so"
        VERBATIM
    )
    list(APPEND _tb32_apportable_outputs "${_tb32_library_so}")
endforeach()
# The same game as Slug it Out has it: no library has a soname, and each names
# the others by the path they had where they were linked, which is gone.
set(_tb32_apportable_maker "${_tb32_bench_dir}/apportable-maker")
set(_tb32_apportable_paths "${_tb32_bench_dir}/apportable-paths")
set(_tb32_apportable_commands)
foreach(_tb32_library IN ITEMS v: one:v two:one three:two icuuc:v four:icuuc own:)
    string(REPLACE ":" ";" _tb32_library "${_tb32_library}")
    list(GET _tb32_library 0 _tb32_name)
    list(GET _tb32_library 1 _tb32_asks)
    set(_tb32_flags "-DTB32_NAME=${_tb32_name}")
    if(_tb32_name STREQUAL "v")
        set(_tb32_flags "-DTB32_ROOT")
    elseif(_tb32_asks)
        list(APPEND _tb32_flags "-DTB32_ASKS=${_tb32_asks}_path" "${_tb32_apportable_maker}/lib${_tb32_asks}.so")
    endif()
    list(APPEND _tb32_apportable_commands COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_LINKED_FLAGS}
         "${PROJECT_SOURCE_DIR}/tests/hard/apportable.c" ${_tb32_flags} -o "${_tb32_apportable_maker}/lib${_tb32_name}.so")
endforeach()
set(_tb32_apportable_path_outputs)
foreach(_tb32_name IN ITEMS v one two three icuuc four own)
    list(APPEND _tb32_apportable_path_outputs "${_tb32_apportable_paths}/lib${_tb32_name}.so")
endforeach()
tb32_guest_command(
    OUTPUT ${_tb32_apportable_path_outputs}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_apportable_maker}"
    ${_tb32_apportable_commands}
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_tb32_apportable_paths}"
    COMMAND "${CMAKE_COMMAND}" -E rename "${_tb32_apportable_maker}" "${_tb32_apportable_paths}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tests/hard/apportable.c"
    COMMENT "Building apportable-paths"
    VERBATIM
)
list(APPEND _tb32_apportable_outputs ${_tb32_apportable_path_outputs})
foreach(_tb32_name IN ITEMS engine mod)
    set(_tb32_library_so "${_tb32_apportable_dir}/libtb32_${_tb32_name}.so")
    string(TOUPPER "TB32_${_tb32_name}" _tb32_flags)
    tb32_guest_command(
        OUTPUT "${_tb32_library_so}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_apportable_dir}"
        COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_LINKED_FLAGS} "-Wl,-soname,libtb32_${_tb32_name}.so"
                "-D${_tb32_flags}" "${PROJECT_SOURCE_DIR}/tests/hard/mod_order.c" -ldl -o "${_tb32_library_so}"
        DEPENDS "${PROJECT_SOURCE_DIR}/tests/hard/mod_order.c"
        COMMENT "Building apportable/libtb32_${_tb32_name}.so"
        VERBATIM
    )
    list(APPEND _tb32_apportable_outputs "${_tb32_library_so}")
endforeach()
# A library that opens another one by path, as Unity 4's libmain.so does
# (tests/hard/library_link.c).
set(_tb32_library_so "${_tb32_apportable_dir}/libtb32_link.so")
tb32_guest_command(
    OUTPUT "${_tb32_library_so}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_apportable_dir}"
    COMMAND "${ARMBAT_GUEST_CC}" ${ARMBAT_GUEST_LINKED_FLAGS} "-Wl,-soname,libtb32_link.so"
            "${PROJECT_SOURCE_DIR}/tests/hard/library_link.c" -ldl -o "${_tb32_library_so}"
    DEPENDS "${PROJECT_SOURCE_DIR}/tests/hard/library_link.c"
    COMMENT "Building apportable/libtb32_link.so"
    VERBATIM
)
list(APPEND _tb32_apportable_outputs "${_tb32_library_so}")
add_custom_target(tb32_apportable_guests ALL DEPENDS ${_tb32_apportable_outputs})

# tb32-icu (tests/hard/icu.c): the sysroot's ICU opened by path, as Viber's
# libsqliteX.so does, headless under throwback32-run.
set(_tb32_icu_so "${_guest_lib_dir}/libtb32_icu.so")
set(_tb32_icu_apk "${_tb32_bench_dir}/tb32-icu.apk")
armbat_guest_module("${_tb32_icu_so}" "libtb32_icu.so"
    "${PROJECT_SOURCE_DIR}/tests/hard/icu.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_LINKED_FLAGS};-ldl")
add_custom_command(
    OUTPUT "${_tb32_icu_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_icu_so}" --name "libtb32_icu.so" --output "${_tb32_icu_apk}"
    DEPENDS "${_tb32_icu_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-icu.apk"
    VERBATIM
)
add_custom_target(tb32_icu_guest ALL DEPENDS "${_tb32_icu_apk}")

# tests/property/constructor_java.cpp's game (tests/hard/constructor_java.c): a
# library that calls Java from its constructor.
set(_tb32_constructor_so "${_guest_lib_dir}/libtb32_constructor.so")
set(_tb32_constructor_apk "${_tb32_bench_dir}/tb32-constructor-java.apk")
armbat_guest_module("${_tb32_constructor_so}" "libtb32_constructor.so"
    "${PROJECT_SOURCE_DIR}/tests/hard/constructor_java.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_LINKED_FLAGS};-ldl")
add_custom_command(
    OUTPUT "${_tb32_constructor_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_constructor_so}" --name "libtb32_constructor.so" --output "${_tb32_constructor_apk}"
    DEPENDS "${_tb32_constructor_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-constructor-java.apk"
    VERBATIM
)
add_custom_target(tb32_constructor_guest ALL DEPENDS "${_tb32_constructor_apk}")

# tb32-newer (tests/hard/newer.c): a library built for API 35. The calls newer
# than Android 7 work, or answer an error to a strong import and are absent for
# dlsym, dlopen and weak imports. libguesttest_dep.so is the application's own
# iconv, which must win. Headless under throwback32-run.
set(_tb32_newer_own "${_guest_lib_dir}/libtb32_newer_own.so")  # its name in the APK is the soname
set(_tb32_newer_so "${_guest_lib_dir}/libtb32_newer.so")
set(_tb32_newer_apk "${_tb32_bench_dir}/tb32-newer.apk")
armbat_guest_module("${_tb32_newer_own}" "libguesttest_dep.so"
    "${PROJECT_SOURCE_DIR}/tests/hard/newer_own.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_LINKED_FLAGS}")
armbat_guest_module("${_tb32_newer_so}" "libtb32_newer.so"
    "${PROJECT_SOURCE_DIR}/tests/hard/newer.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_LINKED_FLAGS};--target=armv7a-linux-androideabi35;-funwind-tables;-Wno-deprecated-declarations;-Wno-nonnull;-Wl,--no-as-needed;-llog;-landroid;-ljnigraphics;-lneuralnetworks;-lbinder_ndk;-lOpenMAXAL;-licu;-ldl"
    "${_tb32_newer_own}")
add_custom_command(
    OUTPUT "${_tb32_newer_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_newer_so}" --name "libtb32_newer.so"
            --extra-library "${_tb32_newer_own}" --output "${_tb32_newer_apk}"
    DEPENDS "${_tb32_newer_so}" "${_tb32_newer_own}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-newer.apk"
    VERBATIM
)
add_custom_target(tb32_newer_guest ALL DEPENDS "${_tb32_newer_apk}")

# tb32-oldmedia (tests/hard/oldmedia.cpp): a library that needs libstagefright,
# libutils and libui by name, like Adobe AIR's. It links against copies of our
# three that carry those names. Headless under throwback32-run.
set(_tb32_oldmedia_so "${_guest_lib_dir}/libtb32_oldmedia.so")
set(_tb32_oldmedia_apk "${_tb32_bench_dir}/tb32-oldmedia.apk")
set(_tb32_oldmedia_links "")
foreach(_library IN ITEMS stagefright utils ui)
    set(_link "${_guest_lib_dir}/libtb32_link_${_library}.so")
    armbat_guest_module("${_link}" "lib${_library}.so"
        "${PROJECT_SOURCE_DIR}/runtime/guest/oldmedia.cpp" "${ARMBAT_GUEST_CXX}" "${_oldmedia_flags}")
    list(APPEND _tb32_oldmedia_links "${_link}")
endforeach()
armbat_guest_module("${_tb32_oldmedia_so}" "libtb32_oldmedia.so"
    "${PROJECT_SOURCE_DIR}/tests/hard/oldmedia.cpp" "${ARMBAT_GUEST_CXX}"
    "${ARMBAT_GUEST_LINKED_CXX_FLAGS};-std=c++17;-nostdlib++;-Wl,--no-as-needed;-ldl"
    ${_tb32_oldmedia_links})
add_custom_command(
    OUTPUT "${_tb32_oldmedia_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_oldmedia_so}" --name "libtb32_oldmedia.so" --output "${_tb32_oldmedia_apk}"
    DEPENDS "${_tb32_oldmedia_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-oldmedia.apk"
    VERBATIM
)
add_custom_target(tb32_oldmedia_guest ALL DEPENDS "${_tb32_oldmedia_apk}")

# tb32-vkclear (tests/vulkan/tb32vk.c): the Vulkan bridge's end-to-end test.
# One library: its main() runs headless under throwback32-run, and its
# ANativeActivity_onCreate adds a swapchain when the library is packaged as a
# NativeActivity app (tools/make_native_activity_apk.py). There is no arm32
# executable: the reference is any 64-bit Vulkan app on the same phone.
set(_tb32_vk_so "${_guest_lib_dir}/libtb32_vkclear.so")
set(_tb32_vk_apk "${_tb32_bench_dir}/tb32-vkclear.apk")
armbat_guest_module("${_tb32_vk_so}" "libtb32_vkclear.so"
    "${PROJECT_SOURCE_DIR}/tests/vulkan/tb32vk.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_LINKED_FLAGS};-ldl;-llog;-landroid")
add_custom_command(
    OUTPUT "${_tb32_vk_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_vk_so}" --name "libtb32_vkclear.so" --output "${_tb32_vk_apk}"
    DEPENDS "${_tb32_vk_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-vkclear.apk"
    VERBATIM
)
add_custom_target(tb32_vulkan_guests ALL DEPENDS "${_tb32_vk_apk}")

# tb32-gl (tests/gles/tb32gl.c): the GLES/EGL layer's end-to-end test, headless
# under throwback32-run on a pbuffer (ES 3 then ES 1 context).
set(_tb32_gl_so "${_guest_lib_dir}/libtb32_gl.so")
set(_tb32_gl_apk "${_tb32_bench_dir}/tb32-gl.apk")
armbat_guest_module("${_tb32_gl_so}" "libtb32_gl.so"
    "${PROJECT_SOURCE_DIR}/tests/gles/tb32gl.c" "${ARMBAT_GUEST_CC}"
    "${ARMBAT_GUEST_LINKED_FLAGS};-llog;-lEGL;-lGLESv3")
add_custom_command(
    OUTPUT "${_tb32_gl_apk}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_tb32_bench_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
            --library "${_tb32_gl_so}" --name "libtb32_gl.so" --output "${_tb32_gl_apk}"
    DEPENDS "${_tb32_gl_so}" "${PROJECT_SOURCE_DIR}/tools/make_test_apk.py"
    COMMENT "Packaging tb32-gl.apk"
    VERBATIM
)
add_custom_target(tb32_gl_guests ALL DEPENDS "${_tb32_gl_apk}")

# --- Guest bundle (Throwback32) -------------------------------------------------
# tb32-guest.tar.gz: every file the NDK's tools made for this build, for a host
# build on a machine that cannot run them (ARMBAT_GUEST_PREBUILT). Building it
# compiles no host code. Keep this block last: it packs what the commands above
# registered.
if(ARMBAT_HOST_BUILD AND NOT ARMBAT_GUEST_PREBUILT)
    get_property(_guest_files GLOBAL PROPERTY TB32_GUEST_OUTPUTS)
    set(_guest_names "tb32-guest-files.txt")
    foreach(_file IN LISTS _guest_files _icu_files)
        file(RELATIVE_PATH _name "${CMAKE_BINARY_DIR}" "${_file}")
        list(APPEND _guest_names "${_name}")
    endforeach()
    list(JOIN _guest_names "\n" _guest_names)
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/tb32-guest-files.txt" CONTENT "${_guest_names}\n" @ONLY)
    set(_guest_bundle "${CMAKE_BINARY_DIR}/tb32-guest.tar.gz")
    add_custom_command(
        OUTPUT "${_guest_bundle}"
        COMMAND "${CMAKE_COMMAND}" -E tar czf "${_guest_bundle}"
                "--files-from=${CMAKE_BINARY_DIR}/tb32-guest-files.txt"
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        DEPENDS ${_guest_files} icu_guest "${CMAKE_BINARY_DIR}/tb32-guest-files.txt"
        COMMENT "Packing the guest files"
        VERBATIM
    )
    add_custom_target(tb32_guest_bundle DEPENDS "${_guest_bundle}")
endif()

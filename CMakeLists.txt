# Modified for Throwback32: applies patches/dynarmic/*.patch before adding Dynarmic; a tree that already holds the whole series, or its first part, is recognised as such. Also configures as an x86_64 or aarch64 Linux host build (tools/host/README.md; aarch64 takes its guest files prebuilt), and adds the root module's native parts (module/src) to Android builds. Also builds the vendored LZ4 (third_party/lz4) for Dynarmic's saved translations.
cmake_minimum_required(VERSION 3.22)
project(armbat LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# CMake's Debug flags are "-g" alone, and this project is an emulator: with -O0
# the JIT, the ELF loader and the inflate of the guest libraries run ten to
# twenty times slower, so a debug build reads as a hang instead of a build with
# symbols. Keep the symbols, keep the optimisation.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CMAKE_C_FLAGS_DEBUG "-O2 -g")
    set(CMAKE_CXX_FLAGS_DEBUG "-O2 -g")
endif()

# Throwback32: besides Android arm64, a Linux host build runs the headless
# tests at full speed, plain or under ASan+UBSan or TSan: on x86_64 on
# Dynarmic's x64 backend, on aarch64 on the arm64 backend the phones use
# (presets host-x64-* and host-arm64-*, tools/host/run-tests.sh,
# tools/host/README.md). The guest side (the ARMv7 libraries, the sysroot, the
# test APKs) still comes from the NDK, which ANDROID_NDK names; the
# Android-only calls go to runtime/host. The NDK's Linux tools are x86_64
# programs, so an aarch64 machine takes the guest side from an x86_64 one:
# there the target tb32_guest_bundle packs every file those tools made, and
# here ARMBAT_GUEST_PREBUILT names the folder it was unpacked in.
set(ARMBAT_GUEST_PREBUILT "" CACHE PATH "Host build: folder with the unpacked tb32-guest.tar.gz")
if(ANDROID)
    set(ARMBAT_HOST_BUILD OFF)
    if(ARMBAT_GUEST_PREBUILT)
        message(FATAL_ERROR "ARMBAT_GUEST_PREBUILT is for the host build: Android builds have the NDK.")
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|aarch64|arm64)$")
    set(ARMBAT_HOST_BUILD ON)
    if(ARMBAT_GUEST_PREBUILT)
        if(NOT EXISTS "${ARMBAT_GUEST_PREBUILT}/tb32-guest-files.txt")
            message(FATAL_ERROR "${ARMBAT_GUEST_PREBUILT} holds no unpacked tb32-guest.tar.gz "
                "(target tb32_guest_bundle of an x86_64 host build).")
        endif()
    elseif(NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
        message(FATAL_ERROR "The NDK's Linux tools run on x86_64 only: build tb32_guest_bundle there "
            "and set ARMBAT_GUEST_PREBUILT to the folder it is unpacked in (tools/host/README.md).")
    elseif(NOT ANDROID_NDK OR NOT EXISTS "${ANDROID_NDK}/build/cmake/android.toolchain.cmake")
        message(FATAL_ERROR "The host build builds its guest side with the NDK: set ANDROID_NDK.")
    endif()
    set(ARMBAT_HOST_SANITIZE "address" CACHE STRING
        "Host build sanitizers: address (ASan+UBSan), thread (TSan) or none")
    set_property(CACHE ARMBAT_HOST_SANITIZE PROPERTY STRINGS address thread none)
    # Every target, Dynarmic included, so a report can point into the JIT too.
    if(ARMBAT_HOST_SANITIZE STREQUAL "address")
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    elseif(ARMBAT_HOST_SANITIZE STREQUAL "thread")
        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
        add_link_options(-fsanitize=thread)
    elseif(ARMBAT_HOST_SANITIZE STREQUAL "none")
        # Function names and line numbers only: each of about 75 test programs links
        # its own copy of the debug data, 110 MB with -g. The sanitizer builds keep it.
        add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-g1>")
    else()
        message(FATAL_ERROR "ARMBAT_HOST_SANITIZE must be address, thread or none")
    endif()
else()
    message(FATAL_ERROR "armbat targets Android arm64 (configure with the NDK toolchain file) "
        "or, for the host test build, x86_64 or aarch64 Linux.")
endif()

# --- Shared warning set ------------------------------------------------------
# Only the project's own targets: the vendored Dynarmic builds with its own flags.
add_library(armbat_warnings INTERFACE)
target_compile_options(armbat_warnings INTERFACE -Wall -Wextra -Wno-unused-parameter)

# --- Dynarmic (pinned fork, A32 frontend, arm64 backend) ---------------------
set(DYNARMIC_FRONTENDS "A32" CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(Boost_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/boost" CACHE PATH "" FORCE)
set(Boost_NO_SYSTEM_PATHS ON CACHE BOOL "" FORCE)

# Throwback32's own Dynarmic changes are patch files (patches/dynarmic/), applied
# to the submodule's working tree here, so a clean checkout builds the patched
# JIT. A patch that applies in reverse is already in; one that applies neither
# way stops the configure rather than building an unpatched JIT.
#
# Later patches may edit lines next to an earlier one, and then the earlier
# patch no longer applies in reverse on the finished tree. So first build every
# prefix of the series in a scratch index (pinned commit + the patches up to
# each one, in order). A working tree equal to one of those trees gets only the
# patches after it: nothing when it holds the whole series, the new ones when a
# checkout configured before gained patches.
find_package(Git REQUIRED)
file(GLOB _tb32_dynarmic_patches "${CMAKE_CURRENT_SOURCE_DIR}/patches/dynarmic/*.patch")
list(SORT _tb32_dynarmic_patches)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_tb32_dynarmic_patches})
set(_tb32_dynarmic_dir "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dynarmic")
set(_tb32_index "${CMAKE_CURRENT_BINARY_DIR}/tb32-dynarmic-series.index")
file(REMOVE "${_tb32_index}")
set(ENV{GIT_INDEX_FILE} "${_tb32_index}")
set(_tb32_prefix_trees "")
execute_process(COMMAND "${GIT_EXECUTABLE}" read-tree HEAD
    WORKING_DIRECTORY "${_tb32_dynarmic_dir}" RESULT_VARIABLE _tb32_series_ok OUTPUT_QUIET ERROR_QUIET)
foreach(_tb32_patch IN LISTS _tb32_dynarmic_patches)
    if(_tb32_series_ok EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply --cached "${_tb32_patch}"
            WORKING_DIRECTORY "${_tb32_dynarmic_dir}" RESULT_VARIABLE _tb32_series_ok OUTPUT_QUIET ERROR_QUIET)
    endif()
    if(_tb32_series_ok EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" write-tree
            WORKING_DIRECTORY "${_tb32_dynarmic_dir}" RESULT_VARIABLE _tb32_series_ok
            OUTPUT_VARIABLE _tb32_series_tree OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(_tb32_series_ok EQUAL 0)
        list(APPEND _tb32_prefix_trees "${_tb32_series_tree}")
    endif()
endforeach()
# The longest prefix the working tree equals; -1 for none. Compared through the
# scratch index: the submodule's own does not know the files the series adds,
# and a tree that holds them would never equal any prefix.
list(LENGTH _tb32_prefix_trees _tb32_i)
math(EXPR _tb32_i "${_tb32_i} - 1")
set(_tb32_held -1)
while(_tb32_i GREATER_EQUAL 0 AND _tb32_held LESS 0)
    list(GET _tb32_prefix_trees ${_tb32_i} _tb32_series_tree)
    execute_process(COMMAND "${GIT_EXECUTABLE}" read-tree "${_tb32_series_tree}"
        WORKING_DIRECTORY "${_tb32_dynarmic_dir}" RESULT_VARIABLE _tb32_series_ok OUTPUT_QUIET ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" diff --quiet -- .
        WORKING_DIRECTORY "${_tb32_dynarmic_dir}" RESULT_VARIABLE _tb32_differs OUTPUT_QUIET ERROR_QUIET)
    if(_tb32_series_ok EQUAL 0 AND _tb32_differs EQUAL 0)
        set(_tb32_held ${_tb32_i})
    endif()
    math(EXPR _tb32_i "${_tb32_i} - 1")
endwhile()
unset(ENV{GIT_INDEX_FILE})
file(REMOVE "${_tb32_index}")
if(_tb32_held GREATER_EQUAL 0)
    math(EXPR _tb32_i "${_tb32_held} + 1")
    list(LENGTH _tb32_dynarmic_patches _tb32_n)
    if(_tb32_i LESS _tb32_n)
        list(SUBLIST _tb32_dynarmic_patches ${_tb32_i} -1 _tb32_dynarmic_patches)
        message(STATUS "Dynarmic holds the first ${_tb32_i} patches of the series")
    else()
        set(_tb32_dynarmic_patches "")
        message(STATUS "Dynarmic already holds the whole patch series")
    endif()
endif()
foreach(_tb32_patch IN LISTS _tb32_dynarmic_patches)
    get_filename_component(_tb32_patch_name "${_tb32_patch}" NAME)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${_tb32_patch}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dynarmic"
        RESULT_VARIABLE _tb32_applied OUTPUT_QUIET ERROR_QUIET)
    if(_tb32_applied EQUAL 0)
        continue()
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply "${_tb32_patch}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/dynarmic"
        RESULT_VARIABLE _tb32_result ERROR_VARIABLE _tb32_error)
    if(NOT _tb32_result EQUAL 0)
        message(FATAL_ERROR "dynarmic patch ${_tb32_patch_name} does not apply: ${_tb32_error}")
    endif()
    message(STATUS "Applied dynarmic patch ${_tb32_patch_name}")
endforeach()
# LZ4 (third_party/lz4, BSD-2-Clause): Dynarmic's saved translations compress
# each block with it (patches/dynarmic/0031).
add_library(tb32_lz4 STATIC third_party/lz4/lz4.c)
target_include_directories(tb32_lz4 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lz4")
set_target_properties(tb32_lz4 PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_subdirectory(third_party/dynarmic EXCLUDE_FROM_ALL)

# The selftest binary is cross-compiled for the device, so CTest cannot run it;
# the suites are driven by the CLI over adb (see README). Keep the targets, drop
# the testing machinery that would only ever report "exec format error".
add_subdirectory(runtime)
add_subdirectory(tests)

# Throwback32 root module (module/README.md): native bridge, zygote launcher and translator of the KernelSU
# module. Android only, and never part of "all": build the targets by name
# (ninja -C build/arm64 tb32nb tb32_launcher tb32_runtime), then module/build-zip.sh.
if(ANDROID)
    add_subdirectory(module/src tb32-module EXCLUDE_FROM_ALL)
endif()

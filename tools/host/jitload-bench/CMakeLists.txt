# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# jitload-bench: Dynarmic's arm64 backend compiled for the x86-64 build machine,
# where it writes arm64 code and never runs it (README in jitload_bench.cpp).
# Not part of the main build: configure this folder on its own. The Dynarmic
# tree must already hold the patch series (any main configure applies it).
cmake_minimum_required(VERSION 3.22)
project(jitload_bench LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(JITLOAD_SANITIZE "" CACHE STRING "address,undefined or thread")

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(DYNARMIC_DIR "${root}/third_party/dynarmic" CACHE PATH "Dynarmic tree with the patch series applied")
set(src "${DYNARMIC_DIR}/src/dynarmic")

# The files under test, built into the program; everything else goes into a
# library, so a second tree (JITLOAD_BASE_DIR, a copy of src/ from before a
# change) needs only these again: jitload-bench-base, for before and after.
set(tested backend/arm64/address_space.cpp backend/arm64/a32_address_space.cpp backend/arm64/code_image.cpp
    common/shared_code.cpp common/saved_code.cpp)
set(JITLOAD_BASE_DIR "" CACHE PATH "Older Dynarmic tree to compare with (optional)")

file(GLOB_RECURSE sources CONFIGURE_DEPENDS
    "${src}/common/*.cpp" "${src}/ir/*.cpp" "${src}/frontend/A32/*.cpp" "${src}/backend/arm64/*.cpp"
    "${src}/frontend/*.cpp")
list(FILTER sources EXCLUDE REGEX "/frontend/A64/translate/")
list(FILTER sources EXCLUDE REGEX "x64_|_x64|_interface|address_space|code_image|shared_code|saved_code|/a64_.*_pass")
add_library(translator STATIC ${sources} "${root}/third_party/lz4/lz4.c"
    "${DYNARMIC_DIR}/externals/fmt/src/format.cc" "${DYNARMIC_DIR}/externals/mcl/src/assert.cpp")

find_package(Threads REQUIRED)
function(jitload_setup target dir)
    target_include_directories(${target} BEFORE PRIVATE shim)
    target_include_directories(${target} PRIVATE "${dir}/src"
        "${DYNARMIC_DIR}/externals/mcl/include" "${DYNARMIC_DIR}/externals/oaknut/include"
        "${DYNARMIC_DIR}/externals/fmt/include" "${DYNARMIC_DIR}/externals/robin-map/include"
        "${root}/third_party/boost" "${root}/third_party/lz4")
    target_compile_definitions(${target} PRIVATE FMT_USE_USER_DEFINED_LITERALS=1)
    target_compile_options(${target} PRIVATE -w)
    if(JITLOAD_SANITIZE)
        target_compile_options(${target} PRIVATE -fsanitize=${JITLOAD_SANITIZE} -fno-omit-frame-pointer)
        target_link_options(${target} PUBLIC -fsanitize=${JITLOAD_SANITIZE})
    endif()
endfunction()
function(jitload_program name dir)
    set(files)
    foreach(file IN LISTS tested)
        if(EXISTS "${dir}/src/dynarmic/${file}")  # an older tree may not have it
            list(APPEND files "${dir}/src/dynarmic/${file}")
        endif()
    endforeach()
    add_executable(${name} jitload_bench.cpp ${files} "${dir}/src/dynarmic/backend/block_range_information.cpp")
    jitload_setup(${name} "${dir}")
    target_link_libraries(${name} PRIVATE translator z Threads::Threads)
endfunction()

jitload_setup(translator "${DYNARMIC_DIR}")
jitload_program(jitload-bench "${DYNARMIC_DIR}")
if(JITLOAD_BASE_DIR)
    jitload_program(jitload-bench-base "${JITLOAD_BASE_DIR}")
    target_compile_definitions(jitload-bench-base PRIVATE JITLOAD_BASE=1)
endif()

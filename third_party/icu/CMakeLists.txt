# Throwback32 file, GPL-3; see COPYING.
#
# Builds ICU 76.1's libicuuc.so and libicui18n.so for armeabi-v7a from the
# upstream icu4c source (ICU_SOURCE_DIR = icu/source of icu4c-76_1-src.tgz; see
# PROVENANCE.md). runtime/CMakeLists.txt runs this as an ExternalProject with
# the NDK's own toolchain file and embeds the two libraries as the guest's
# /system/lib/libicuuc.so and libicui18n.so.
#
# The file list is ICU's own (common/sources.txt, i18n/sources.txt), the
# defines are its Makefiles' (U_COMMON_IMPLEMENTATION, U_I18N_IMPLEMENTATION).
# Exported names keep ICU's version suffix (ucol_open_76), as on a device.
# The data library is ICU's stub (stubdata/stubdata.cpp, linked into
# libicuuc.so the way AOSP does): the real data is the phone's own
# icudt76l.dat, found through ICU_DATA. libc++ is linked statically and kept
# private, so the guest's Android 7 libc++ never meets ICU's.

cmake_minimum_required(VERSION 3.22)
project(throwback32_icu CXX)

if(NOT ICU_SOURCE_DIR)
    message(FATAL_ERROR "ICU_SOURCE_DIR must point at icu4c's source/ folder")
endif()

function(icu_sources out folder)
    file(STRINGS "${ICU_SOURCE_DIR}/${folder}/sources.txt" _names)
    set(_files "")
    foreach(_name IN LISTS _names)
        list(APPEND _files "${ICU_SOURCE_DIR}/${folder}/${_name}")
    endforeach()
    set(${out} ${_files} PARENT_SCOPE)
endfunction()

icu_sources(_common_sources common)
icu_sources(_i18n_sources i18n)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(_icu_link_options -Wl,--exclude-libs,ALL -Wl,--build-id=none -Wl,-z,max-page-size=4096
    -Wl,--strip-all)
set(_icu_options -O2 -fno-exceptions -Wno-deprecated-declarations)

add_library(icuuc SHARED ${_common_sources} "${ICU_SOURCE_DIR}/stubdata/stubdata.cpp")
target_include_directories(icuuc PRIVATE "${ICU_SOURCE_DIR}/common")
target_compile_definitions(icuuc PRIVATE U_COMMON_IMPLEMENTATION U_ATTRIBUTE_DEPRECATED=)
target_compile_options(icuuc PRIVATE ${_icu_options})
target_link_options(icuuc PRIVATE ${_icu_link_options})
target_link_libraries(icuuc PRIVATE dl m)

add_library(icui18n SHARED ${_i18n_sources})
target_include_directories(icui18n PRIVATE "${ICU_SOURCE_DIR}/common" "${ICU_SOURCE_DIR}/i18n")
target_compile_definitions(icui18n PRIVATE U_I18N_IMPLEMENTATION U_ATTRIBUTE_DEPRECATED=)
target_compile_options(icui18n PRIVATE ${_icu_options})
target_link_options(icui18n PRIVATE ${_icu_link_options})
target_link_libraries(icui18n PRIVATE icuuc m)

install(TARGETS icuuc icui18n LIBRARY DESTINATION lib)

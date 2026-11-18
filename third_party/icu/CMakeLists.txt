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
# Exported names keep ICU's version suffix (ucol_open_76), as on a device, and
# every C name also answers to the suffixes in ICU_ALIAS_VERSIONS
# (icu_aliases.cmake): each library is linked once plain, its exported names
# are read with llvm-nm, and the final link adds them as --defsym aliases.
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
set(ICU_SUFFIX 76)
# Older version suffixes the exports answer to as well, comma separated.
set(ICU_ALIAS_VERSIONS "70" CACHE STRING "ICU versions whose suffixes alias this build's names")

add_library(icuuc_objects OBJECT ${_common_sources} "${ICU_SOURCE_DIR}/stubdata/stubdata.cpp")
target_include_directories(icuuc_objects PRIVATE "${ICU_SOURCE_DIR}/common")
target_compile_definitions(icuuc_objects PRIVATE U_COMMON_IMPLEMENTATION U_ATTRIBUTE_DEPRECATED=)

add_library(icui18n_objects OBJECT ${_i18n_sources})
target_include_directories(icui18n_objects PRIVATE "${ICU_SOURCE_DIR}/common" "${ICU_SOURCE_DIR}/i18n")
target_compile_definitions(icui18n_objects PRIVATE U_I18N_IMPLEMENTATION U_ATTRIBUTE_DEPRECATED=)

foreach(_objects icuuc_objects icui18n_objects)
    target_compile_options(${_objects} PRIVATE ${_icu_options})
    set_target_properties(${_objects} PROPERTIES POSITION_INDEPENDENT_CODE ON)
endforeach()

# Links <name> from its objects with the alias names. <name>_plain is the same
# link without them, read only for its export list.
function(icu_library name)
    set(_objects "$<TARGET_OBJECTS:${name}_objects>")
    add_library(${name}_plain SHARED ${_objects})
    set_target_properties(${name}_plain PROPERTIES OUTPUT_NAME "${name}-plain")
    target_link_options(${name}_plain PRIVATE ${_icu_link_options})
    target_link_libraries(${name}_plain PRIVATE ${ARGN})

    set(_aliases "${CMAKE_CURRENT_BINARY_DIR}/${name}-aliases.rsp")
    add_custom_command(OUTPUT "${_aliases}"
        COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DLIBRARY=$<TARGET_FILE:${name}_plain>"
            "-DSUFFIX=${ICU_SUFFIX}" "-DALIAS_VERSIONS=${ICU_ALIAS_VERSIONS}" "-DOUT=${_aliases}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/icu_aliases.cmake"
        DEPENDS ${name}_plain "${CMAKE_CURRENT_SOURCE_DIR}/icu_aliases.cmake"
        VERBATIM)
    add_custom_target(${name}_aliases DEPENDS "${_aliases}")

    add_library(${name} SHARED ${_objects})
    target_link_options(${name} PRIVATE ${_icu_link_options} "-Wl,@${_aliases}")
    target_link_libraries(${name} PRIVATE ${ARGN})
    set_property(TARGET ${name} APPEND PROPERTY LINK_DEPENDS "${_aliases}")
    add_dependencies(${name} ${name}_aliases)
endfunction()

icu_library(icuuc dl m)
icu_library(icui18n icuuc m)

install(TARGETS icuuc icui18n LIBRARY DESTINATION lib)

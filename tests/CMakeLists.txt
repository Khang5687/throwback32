# Modified for Throwback32: adds throwback32-run and the native speed tests.
# The binaries below are cross-compiled for the device and run over adb (see
# README), so they are deliberately not registered with ctest: a host-side
# `ctest` could only ever report "exec format error".
add_executable(armbat-selftest runtime/selftest_cli.cpp)
target_link_libraries(armbat-selftest PRIVATE armbat_selftest armbat_warnings)
target_compile_features(armbat-selftest PRIVATE cxx_std_20)

# Headless container: `armbat-apk <application.apk>` maps the APK's ARMv7
# libraries and prints what happened. Same class the shell uses.
add_executable(armbat-apk apk_tool.cpp)
target_link_libraries(armbat-apk PRIVATE armbat_core armbat_warnings)
target_compile_features(armbat-apk PRIVATE cxx_std_20)

# Throwback32: `throwback32-run <application.apk> <cache-directory> [symbol]`
# calls one exported entry point (default `main`) of the APK's ARMv7 libraries
# through the JIT, with the guest's stdout on this process's stdout.
add_executable(throwback32-run run_tool.cpp)
target_link_libraries(throwback32-run PRIVATE armbat_core armbat_warnings)
target_compile_features(throwback32-run PRIVATE cxx_std_20)

# --- Speed tests (Throwback32) -------------------------------------------------
# Native arm64 builds of the ZettaBridge 38620dc `bench` and `fpmicro` and of
# tests/speed (`neonf`, `fastcalls`), the baseline for the translated runs built
# in runtime/CMakeLists.txt. Same -O2, no auto-vectorization and no FP
# contraction, so the only difference is the ISA.
set(TB32_ZB_DIR "${PROJECT_SOURCE_DIR}/tests/third_party/zettabridge-38620dc")
set(TB32_SPEED_DIR "${PROJECT_SOURCE_DIR}/tests/speed")
foreach(_tb32_entry
        "bench=${TB32_ZB_DIR}/bench_dynamic.c"
        "fpmicro=${TB32_ZB_DIR}/fpmicro_dynamic.c"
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

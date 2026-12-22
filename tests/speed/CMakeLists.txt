# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# `tb32-crossing-bench <tb32-crossing.apk> <cache> [calls] [threads]`: what one
# guest call into host code costs (crossing_bench.cpp). Its guest library is
# built with the other tests' (tb32_bench_guests, runtime/CMakeLists.txt).
add_executable(tb32-crossing-bench crossing_bench.cpp)
target_link_libraries(tb32-crossing-bench PRIVATE armbat_core armbat_warnings)
target_compile_features(tb32-crossing-bench PRIVATE cxx_std_20)
add_dependencies(tb32-crossing-bench tb32_bench_guests)
if(ARMBAT_HOST_BUILD)
    # The GLES layer opens "libGLESv2.so"; the bench's own folder answers.
    add_library(tb32_crossing_gl SHARED crossing_gl.c)
    set_target_properties(tb32_crossing_gl PROPERTIES OUTPUT_NAME GLESv2
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/crossing-host")
    add_dependencies(tb32-crossing-bench tb32_crossing_gl)
    target_link_options(tb32-crossing-bench PRIVATE
        "-Wl,-rpath,${CMAKE_CURRENT_BINARY_DIR}/crossing-host")
endif()

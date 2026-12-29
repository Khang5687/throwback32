# Throwback32 file, GPL-3.0-or-later; see LICENSE.
# Throwback32 root module: native bridge, zygote launcher and translator library.
# The top-level CMakeLists.txt adds this folder (EXCLUDE_FROM_ALL) to Android builds; build the three targets
# by name: ninja -C build/arm64 tb32nb tb32_launcher tb32_runtime
if(ARMBAT_HOST_BUILD)
    return()
endif()

# Loaded in the zygote: only libc, libdl, liblog.
add_library(tb32nb SHARED nb/tb32_nb.cpp)
target_link_libraries(tb32nb PRIVATE log dl)
target_compile_options(tb32nb PRIVATE -Wall -Wextra -fvisibility=hidden -fno-exceptions -fno-rtti
    -ffunction-sections -fdata-sections)
target_link_options(tb32nb PRIVATE -Wl,--gc-sections)

# /system/bin/app_process32 of the module.
add_executable(tb32_launcher launcher/tb32_launcher.c)
target_link_libraries(tb32_launcher PRIVATE log)
target_compile_options(tb32_launcher PRIVATE -Wall -Wextra)

# The second zygote's keeper on phones without OnePlus' zygote_tango service. Built with tb32_launcher, so that
# every place that names the module's targets gets it.
add_executable(tb32_slot launcher/tb32_slot.c)
target_link_libraries(tb32_slot PRIVATE log)
target_compile_options(tb32_slot PRIVATE -Wall -Wextra)
add_dependencies(tb32_launcher tb32_slot)

# The Java side of the per-game fixes (fixes/java), compiled into one dex that libtb32_runtime.so carries. The
# files from app/ are the container app's own.
set(TB32_FIXES_DEX ${CMAKE_CURRENT_BINARY_DIR}/tb32_fixes.dex)
set(TB32_APP_JAVA ${PROJECT_SOURCE_DIR}/app/src/main/java/dev/armbat)
file(GLOB TB32_FIXES_JAVA CONFIGURE_DEPENDS fixes/java/dev/armbat/*.java)
add_custom_command(OUTPUT ${TB32_FIXES_DEX}
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/fixes/build.sh ${TB32_FIXES_DEX}
    DEPENDS fixes/build.sh ${TB32_FIXES_JAVA} ${TB32_APP_JAVA}/FpsLimit.java ${TB32_APP_JAVA}/FrameRates.java ${TB32_APP_JAVA}/GuestHttp.java
        ${TB32_APP_JAVA}/GuestSurfaces.java ${TB32_APP_JAVA}/GuestWebView.java
        ${TB32_APP_JAVA}/OfflineNetwork.java ${TB32_APP_JAVA}/RateRetry.java
        ${TB32_APP_JAVA}/SlowGame.java ${TB32_APP_JAVA}/ThreadWindows.java
    VERBATIM)
set_source_files_properties(runtime/fixes_dex.S PROPERTIES
    COMPILE_DEFINITIONS "TB32_FIXES_DEX=\"${TB32_FIXES_DEX}\""
    OBJECT_DEPENDS ${TB32_FIXES_DEX})

# The translator, dlopened by libtb32nb.so in app children only. libandroid: the NativeActivity shim (input queue,
# window, activity calls).
add_library(tb32_runtime SHARED runtime/tb32_runtime.cpp runtime/host_java.cpp runtime/java_fixes.cpp
    runtime/storage_access.cpp runtime/fixes_dex.S)
target_link_libraries(tb32_runtime PRIVATE armbat_core android log nativehelper armbat_warnings)
target_compile_options(tb32_runtime PRIVATE -ffunction-sections -fdata-sections -fvisibility=hidden)
# Only tb32_runtime_v1 is exported (runtime/tb32_runtime.map); armbat_core and Dynarmic stay local.
target_link_options(tb32_runtime PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/runtime/tb32_runtime.map)
set_property(TARGET tb32_runtime APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/tb32_runtime.map)

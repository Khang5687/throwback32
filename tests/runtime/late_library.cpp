// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-late-library <tb32-sysload-late.apk> <cache-directory> <folder>`
//
// An archive library whose DT_NEEDED only appears after launch: Facebook's
// libterminate_handler_manager.so needs libdexload.so, which its SoLoader
// unpacks from a superpack later. LoadApk cannot open it, so its Java_* entry
// points and JNI_OnLoad never reached the bridge and the archive's first call
// into it had no implementation. The container remembers it
// (FailedLibraryPath) and the Java side opens it by that path once it loads
// it (GuestNatives.libraryLoaded).
//
// The archive holds libtb32_sysload.so alone; libtb32_sysload_dep.so, which it
// needs, is copied from <folder> (the build's bench/sysload) into a folder
// under the cache directory and loaded by path, as SoLoader loads its unpacked
// files, from a platform thread, as a Java thread would.
//
// One "LATELIB <name> PASS|FAIL detail" line per check, then "LATELIB DONE
// fails=N"; the exit status is 0 only when nothing failed.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include "armbat/guest_container.h"
#include "armbat/log.h"

namespace {

constexpr const char* kValue = "Java_dev_armbat_test_SysLoad_value";

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr,
                     "usage: tb32-late-library <tb32-sysload-late.apk> <cache-directory> <folder>\n");
        return 2;
    }
    namespace fs = std::filesystem;
    const fs::path cache = argv[2];
    const fs::path unpacked = cache / "late-unpacked";
    std::error_code ignored;
    fs::remove_all(unpacked, ignored);
    fs::create_directories(unpacked);
    fs::copy_file(fs::path(argv[3]) / "libtb32_sysload_dep.so", unpacked / "libtb32_sysload_dep.so");

    int fails = 0;
    const auto check = [&fails](const char* name, bool ok, const std::string& detail) {
        std::printf("LATELIB %s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
        std::fflush(stdout);
        fails += ok ? 0 : 1;
    };

    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    // The archive's only library cannot open, so LoadApk reports it; the
    // launch goes on, as the app's does.
    const std::string report = container.LoadApk(argv[1], argv[2], 0, &error);
    check("launch_reports_failure", report.find("dlopen failed") != std::string::npos,
          error.empty() ? "no error" : error);
    check("the_world_is_there_all_the_same", container.LibrariesLoaded(), "");

    const std::string late = container.FailedLibraryPath("tb32_sysload");
    check("failed_library_remembered",
          !late.empty() && fs::path(late).filename() == "libtb32_sysload.so" &&
              container.FailedLibraryPath("libtb32_sysload.so") == late,
          late.empty() ? "none" : late);
    check("only_failed_libraries", container.FailedLibraryPath("tb32_sysload_dep").empty(),
          container.FailedLibraryPath("tb32_sysload_dep"));

    std::thread java_thread([&] {
        const auto call = [&container](std::uint32_t entry) -> long long {
            std::uint32_t low = 0;
            std::uint32_t high = 0;
            if (entry == 0 || !container.RunOnGuestThread(entry, {0, 0}, &low, &high)) {
                return -1;
            }
            return static_cast<std::int32_t>(low);
        };

        std::string why;
        armbat::GuestContainer::GuestFile early;
        const bool early_opened = container.OpenGuestFile(late, &early, &why);
        check("still_missing_before_dependency",
              !early_opened && why.find("libtb32_sysload_dep.so") != std::string::npos, why);

        armbat::GuestContainer::GuestFile dependency;
        const bool dependency_opened = container.OpenGuestFile(
            (unpacked / "libtb32_sysload_dep.so").string(), &dependency, &why);
        check("dependency_loaded_by_path", dependency_opened,
              dependency_opened ? "handle=" + std::to_string(dependency.handle) : why);

        armbat::GuestContainer::GuestFile file;
        const bool opened = container.OpenGuestFile(late, &file, &why);
        check("opens_once_dependency_is_loaded", opened && file.handle != 0,
              opened ? "handle=" + std::to_string(file.handle) : why);

        std::uint32_t value = 0;
        for (const armbat::GuestContainer::GuestExport& entry : file.exports) {
            if (entry.symbol == kValue) {
                value = entry.address;
            }
        }
        check("entry_points", value != 0 && file.on_load != 0,
              "exports=" + std::to_string(file.exports.size()) +
                  " on_load=" + std::to_string(file.on_load));
        const long long version = call(file.on_load);
        check("on_load", version == 0x10006, std::to_string(version));
        check("value_after_on_load", call(value) == 42, std::to_string(call(value)));
    });
    java_thread.join();

    std::printf("LATELIB DONE fails=%d\n", fails);
    std::fflush(stdout);
    armbat::LogFlush();
    // _Exit, not return: destroying the container would free its kernel and
    // HLE table under the platform threads still parked in guest code (see
    // tests/run_tool.cpp).
    std::_Exit(fails == 0 ? 0 : 1);
}

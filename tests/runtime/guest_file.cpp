// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-guest-file <any-guest.apk> <cache-directory> <folder>`
//
// An ARMv7 library the guest's Java side System.loads by path, from a folder
// that is not the archive's lib/ (Facebook's SoLoader unpacks its superpack
// into one), has to load into the guest: GuestContainer::OpenGuestFile. The
// test copies the libraries from <folder> (the build's bench/sysload) into two
// folders under the cache directory, the way an app writes its files dir:
//   a/ libtb32_sysload.so and its dependency libtb32_sysload_dep.so
//   b/ libtb32_sysload_orphan.so alone, without the dependency
// and loads them from a platform thread, as a Java thread would.
//
// One "GUESTFILE <name> PASS|FAIL detail" line per check, then "GUESTFILE DONE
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
        std::fprintf(stderr, "usage: tb32-guest-file <any-guest.apk> <cache-directory> <folder>\n");
        return 2;
    }
    namespace fs = std::filesystem;
    const fs::path cache = argv[2];
    const fs::path source = argv[3];
    const fs::path a = cache / "guest-file-a";
    const fs::path b = cache / "guest-file-b";
    std::error_code ignored;
    fs::remove_all(a, ignored);
    fs::remove_all(b, ignored);
    fs::create_directories(a);
    fs::create_directories(b);
    for (const char* name : {"libtb32_sysload.so", "libtb32_sysload_dep.so"}) {
        fs::copy_file(source / name, a / name);
    }
    fs::copy_file(source / "libtb32_sysload_orphan.so", b / "libtb32_sysload_orphan.so");

    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    const std::string report = container.LoadApk(argv[1], argv[2], 0, &error);
    if (!error.empty()) {
        std::fputs(report.c_str(), stderr);
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 125;
    }

    int fails = 0;
    const auto check = [&fails](const char* name, bool ok, const std::string& detail) {
        std::printf("GUESTFILE %s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
        std::fflush(stdout);
        fails += ok ? 0 : 1;
    };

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
        // First, while no folder holds the dependency loaded: once a/ loads
        // it, the linker finds it by name and the orphan loads too.
        armbat::GuestContainer::GuestFile orphan;
        const bool orphan_opened =
            container.OpenGuestFile((b / "libtb32_sysload_orphan.so").string(), &orphan, &why);
        check("missing_dependency_reported",
              !orphan_opened && why.find("libtb32_sysload_dep.so") != std::string::npos, why);

        const std::string main_path = (a / "libtb32_sysload.so").string();
        armbat::GuestContainer::GuestFile file;
        const bool opened = container.OpenGuestFile(main_path, &file, &why);
        check("open_with_sibling_dependency", opened && file.handle != 0,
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
        check("value_before_on_load", call(value) == 41, std::to_string(call(value)));
        const long long version = call(file.on_load);
        check("on_load", version == 0x10006, std::to_string(version));
        check("value_after_on_load", call(value) == 42, std::to_string(call(value)));

        armbat::GuestContainer::GuestFile again;
        const bool reopened = container.OpenGuestFile(main_path, &again, &why);
        check("reopen_same_handle", reopened && again.handle == file.handle,
              reopened ? std::to_string(again.handle) : why);

        armbat::GuestContainer::GuestFile host;
        const bool host_opened = container.OpenGuestFile("/proc/self/exe", &host, &why);
        check("arm64_file_refused",
              !host_opened && why.find("not an ARMv7") != std::string::npos, why);

        armbat::GuestContainer::GuestFile missing;
        const bool missing_opened =
            container.OpenGuestFile((a / "libmissing.so").string(), &missing, &why);
        check("missing_file_refused", !missing_opened, why);
    });
    java_thread.join();

    std::printf("GUESTFILE DONE fails=%d\n", fails);
    std::fflush(stdout);
    armbat::LogFlush();
    // _Exit, not return: destroying the container would free its kernel and
    // HLE table under the platform threads still parked in guest code (see
    // tests/run_tool.cpp).
    std::_Exit(fails == 0 ? 0 : 1);
}

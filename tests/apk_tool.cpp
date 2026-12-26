#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "armbat/guest_container.h"

// Headless container: unpacks an APK's ARMv7 libraries, prints the same report
// the shell shows, and opens the libraries it is given, in that order, as the
// application's Java side would. This is how a real application is inspected
// without a UI, and how the runtime is exercised on an emulator or over adb.
int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: armbat-apk <application.apk> [cache-directory] [target-sdk] [library]...\n");
        return 2;
    }

    std::string cache = argc > 2 ? argv[2] : "";
    if (cache.empty()) {
        const char* directory = std::getenv("TMPDIR");
        cache = directory != nullptr ? directory : "/data/local/tmp";
    }

    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 1;
    }

    // The CLI has no manifest reader: the caller can pass the target SDK it read
    // itself, and zero leaves the guest linker at its own default.
    const std::uint32_t target_sdk = argc > 3 ? static_cast<std::uint32_t>(std::atoi(argv[3])) : 0;
    const std::string report = container.LoadApk(argv[1], cache, target_sdk, &error);
    std::fputs(report.c_str(), stdout);
    // On a thread that is not the guest's own main thread, as a Java thread.
    std::thread java([&] {
        for (int index = 4; index < argc && container.LibrariesLoaded(); ++index) {
            const std::string path = container.LibraryPath(argv[index]);
            armbat::GuestContainer::GuestFile file;
            std::string why = "not in the archive";
            if (path.empty() || !container.OpenGuestFile(path, &file, &why)) {
                std::printf("open %s: %s\n", argv[index], why.c_str());
                error = why;
                continue;
            }
            std::printf("open %s: handle=0x%08x %s natives=%zu\n", argv[index], file.handle,
                        file.on_load != 0 ? "JNI_OnLoad" : "-", file.exports.size());
        }
    });
    java.join();
    std::fflush(stdout);
    // _Exit, not return: destroying the container would free it under the
    // platform threads still parked in guest code (see tests/run_tool.cpp).
    if (!error.empty()) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        std::fflush(stderr);
        std::_Exit(1);
    }
    std::_Exit(0);
}

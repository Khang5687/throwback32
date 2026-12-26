// Throwback32: headless runner.
//
// `throwback32-run <application.apk> <cache-directory> [symbol]` boots the
// guest's bionic, opens the APK's ARMv7 library that exports `symbol` (default
// `main`) with the guest linker, calls it as `int symbol(0, NULL)` on the
// container's main machine, flushes the guest's stdio and exits with the
// guest's return value. Guest stdout reaches this process's stdout unchanged;
// everything the runner says itself goes to stderr, so a caller can parse the
// guest's output.
//
// A run ends with _Exit, never by destroying the container: the platform
// threads stay parked in guest code, and a destroyed container under them is
// a use-after-free (the app never destroys its container either).
//
// A guest run that the machine stopped (a fault nobody handled, a nested
// signal it gave up on) is reported as `error: guest stopped: <reason>` on
// stderr and ends with 125; before, it ended with whatever r0 held, often 0.

#include <cstdio>
#include <cstdlib>
#include <string>

#include "armbat/a32_machine.h"
#include "armbat/guest_container.h"
#include "armbat/log.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: throwback32-run <application.apk> <cache-directory> [symbol]\n");
        return 2;
    }
    const std::string apk = argv[1];
    const std::string cache = argv[2];
    const std::string symbol = argc > 3 ? argv[3] : "main";

    armbat::GuestContainer container;
    std::string error;
    if (!container.Start(&error)) {
        std::fprintf(stderr, "container: %s\n", error.c_str());
        return 125;
    }
    const std::string report = container.LoadApk(apk, cache, 0, &error);
    if (!error.empty()) {
        std::fputs(report.c_str(), stderr);
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 125;
    }

    const std::uint32_t entry = container.FindExport(symbol);
    if (entry == 0) {
        std::fputs(report.c_str(), stderr);
        std::fprintf(stderr, "error: no library exports %s\n", symbol.c_str());
        return 125;
    }

    armbat::A32Machine& machine = container.Machine();
    machine.ClearMemoryFault();
    machine.ClearError();
    const std::uint32_t result = machine.CallFunction(entry, {0, 0});
    if (machine.HasMemoryFault()) {
        std::fprintf(stderr, "error: guest memory fault at 0x%08x in %s\n",
                     machine.MemoryFaultAddress(), symbol.c_str());
        return 125;
    }
    const std::string stopped = machine.LastError();
    const std::string halt = machine.LastHaltReasonName();
    machine.ClearError();

    // The guest's stdout is fully buffered when it is not a terminal; without
    // this its last lines would stay in the guest's FILE buffer.
    if (const std::uint32_t flush = container.FindExport("fflush"); flush != 0) {
        machine.CallFunction(flush, {0});
    }
    std::fflush(stdout);
    std::fflush(stderr);
    if (!stopped.empty()) {
        std::fprintf(stderr, "error: guest stopped: %s (halt %s)\n", stopped.c_str(), halt.c_str());
        std::fflush(stderr);
        armbat::LogFlush();
        std::_Exit(125);
    }
    armbat::LogFlush();
    // Not `return`: that destroys the container while its platform threads
    // (parked in libarmbat_attach.so) still make syscalls and HLE calls into
    // it. ASan saw the use-after-free, TSan the race with operator delete, the
    // phone a FORTIFY "destroyed mutex" abort.
    std::_Exit(static_cast<int>(result & 0xff));
}

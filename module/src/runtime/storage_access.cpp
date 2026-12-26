// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "storage_access.h"

#include <android/log.h>
#include <unistd.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <thread>

#include "armbat/guest_kernel.h"
#include "java_fixes.h"

namespace tb32 {
namespace {

JavaVM* g_vm = nullptr;
const void* g_dex = nullptr;
std::size_t g_dex_size = 0;
pid_t g_app = 0;

void OnRefusedCreate(const std::string& path, const std::function<bool()>& retry) {
    // A child the guest forks (a crash dumper) has no Java to ask with.
    if (getpid() != g_app || !OutsideAllowedFolders(path, getuid() / 100000)) {
        return;
    }
    // Root is asked once. A "no, it cannot help" may change (the user grants the permission), so that is looked at
    // again, but not more than once a second.
    static std::mutex mutex;
    static bool asked = false;
    static std::chrono::steady_clock::time_point look_again;
    const std::lock_guard lock(mutex);
    if (asked) {
        retry();  // the access may have come since
        return;
    }
    if (std::chrono::steady_clock::now() < look_again) {
        return;
    }
    if (!MayAskForStorage(g_vm, g_dex, g_dex_size)) {
        look_again = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        return;
    }
    asked = true;
    __android_log_print(ANDROID_LOG_INFO, "tb32nb", "storage: Android refused %s; asking for old-style storage",
                        path.c_str());
    bool saved = false;
    // 3 s: root answers in well under one, and MediaProvider learns of the answer a moment later.
    for (int step = 0; step < 30 && !saved; ++step) {
        if (step % 10 == 0) {
            // The crash buffer is quiet while nothing crashes. The module's watcher reads this there
            // (ksu/crashwatch.sh) and takes only the sender's pid, which logd has from the kernel.
            __android_log_buf_write(LOG_ID_CRASH, ANDROID_LOG_INFO, "tb32storage", "ask");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        saved = retry();
    }
    __android_log_print(ANDROID_LOG_INFO, "tb32nb", "storage: %s", saved ? "granted, saved" : "still refused");
    ShowStorageNote(g_vm, saved, g_dex, g_dex_size);
}

}  // namespace

void WatchRefusedCreates(JavaVM* vm, const void* dex, std::size_t dex_size) {
    g_vm = vm;
    g_dex = dex;
    g_dex_size = dex_size;
    g_app = getpid();
    armbat::SetGuestRefusedCreateHandler(&OnRefusedCreate);
}

}  // namespace tb32

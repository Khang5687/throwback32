// Throwback32 file, GPL-3; see COPYING.
#include "armbat/lent_context.h"

#include <cstddef>
#include <cstring>

#include "armbat/guest_arena.h"

namespace armbat {
namespace {

// Android 7.0 bionic's pthread_internal_t (libc/bionic/pthread_internal.h and
// libc/private/bionic_tls.h at android-7.0.0_r1), 32-bit, as the pinned
// runtime/sysroot libc.so uses it: pthread_getspecific reads key k's sequence at
// thread + 0x74 + 8k and its value 4 bytes later, for k up to 0x8c; __errno
// answers the thread pointer + 8; __cxa_thread_atexit_impl links its list at
// thread + 0x4c. The thread pointer (TPIDRURO) is &thread->tls[0].
constexpr std::uint32_t kCleanupStack = 44;
constexpr std::uint32_t kThreadLocalDtors = 76;
constexpr std::uint32_t kTls = 80;
constexpr std::uint32_t kKeyData = 116;
constexpr std::uint32_t kKeyCount = 141;
constexpr std::uint32_t kKeyDataSize = 8;
constexpr std::uint32_t kDlerrorBuffer = 1244;
constexpr std::uint32_t kDlerrorBufferSize = 512;
constexpr std::uint32_t kBlockSize = kDlerrorBuffer + kDlerrorBufferSize;

// TLS slots: 0 self, 1 thread, 2 errno, 3 OpenGL API (bionic's preinit slot),
// 4 OpenGL, 5 stack guard, 6 dlerror, 7 ART thread, 8 TSan.
constexpr std::uint32_t kSelfSlot = 0;
constexpr std::uint32_t kThreadSlot = 1;
constexpr std::uint32_t kClearedSlots[] = {2, 3, 4, 6, 7, 8};

}  // namespace

bool ClearLentThreadData(GuestArena& arena, std::uint32_t tls) {
    if (tls < kTls || (tls & 3u) != 0) {
        return false;
    }
    const std::uint32_t thread = tls - kTls;
    if (!arena.IsMapped(thread, kBlockSize)) {
        return false;
    }
    std::byte* block = arena.Ptr(thread);
    const auto word = [block](std::uint32_t offset) {
        std::uint32_t value = 0;
        std::memcpy(&value, block + offset, sizeof(value));
        return value;
    };
    if (word(kTls + kSelfSlot * 4) != tls || word(kTls + kThreadSlot * 4) != thread) {
        return false;
    }
    const auto clear = [block](std::uint32_t offset, std::uint32_t size) {
        std::memset(block + offset, 0, size);
    };
    clear(kCleanupStack, 4);
    clear(kThreadLocalDtors, 4);
    for (std::uint32_t slot : kClearedSlots) {
        clear(kTls + slot * 4, 4);
    }
    clear(kKeyData, kKeyCount * kKeyDataSize);
    clear(kDlerrorBuffer, kDlerrorBufferSize);
    return true;
}

}  // namespace armbat

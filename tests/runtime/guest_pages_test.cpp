// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-guest-pages [rounds]`
//
// The guest's 4 KiB pages on 4 KiB and on 16 KiB host pages: GuestArena and
// GuestMemory (mmap, munmap, mprotect, madvise, mremap, msync, brk). Exact
// cases, and random calls against a page table (Pages, below) that print the
// shortest list of calls that still breaks. TB32_PROP_SEEDS runs other lists
// (tests/property/README.md).
//
// A 4 KiB kernel plays the 16 KiB one: the arena takes the host page size as a
// parameter, and the calls it makes inside the arena go through the wrappers
// below, which answer as a 16 KiB kernel does -- an address that is not on a
// host page is EINVAL, and a length is rounded up to host pages. What this
// cannot show is the rest of such a phone: its drivers, its page cache past
// the end of a file, and code that asks the kernel for the page size.
//
// Exit status 0 when every check held for both sizes.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../property/property.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_memory.h"
#include "armbat/log.h"

namespace {

constexpr std::uint32_t kPage = 4096;
constexpr std::uint32_t kArenaSize = 0x08000000;
constexpr std::uint32_t kWindow = 0x01000000;
constexpr std::uint32_t kWindowEnd = 0x01400000;
constexpr std::uint32_t kBrk = 0x04001000;
constexpr std::uint32_t kBrkEnd = 0x04100000;

constexpr int kShared = 0x01;
constexpr int kPrivate = 0x02;
constexpr int kFixed = 0x10;
constexpr int kAnonymous = 0x20;

// The arena under test, for the wrappers.
std::uintptr_t g_base = 0;
std::uintptr_t g_size = 0;
std::uintptr_t g_host = 4096;

int g_failures = 0;
std::uint64_t g_checks = 0;

bool InArena(const void* address) {
    const auto at = reinterpret_cast<std::uintptr_t>(address);
    return g_base != 0 && at >= g_base && at < g_base + g_size;
}
bool OnHostPage(const void* address) { return ((reinterpret_cast<std::uintptr_t>(address) - g_base) & (g_host - 1)) == 0; }
std::size_t HostLength(std::size_t length) { return (length + g_host - 1) & ~(g_host - 1); }

void Check(bool ok, const char* what, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL line %d (host page %zu): %s\n", line, static_cast<std::size_t>(g_host), what);
    }
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

}  // namespace

extern "C" {
void* __real_mmap(void*, std::size_t, int, int, int, off_t);
int __real_mprotect(void*, std::size_t, int);
int __real_madvise(void*, std::size_t, int);
int __real_msync(void*, std::size_t, int);
void* __real_mremap(void*, std::size_t, std::size_t, int, ...);

void* __wrap_mmap(void* address, std::size_t length, int prot, int flags, int fd, off_t offset) {
    if (InArena(address)) {
        if (!OnHostPage(address) || (static_cast<std::uintptr_t>(offset) & (g_host - 1)) != 0) {
            errno = EINVAL;
            return MAP_FAILED;
        }
        length = HostLength(length);
    }
    return __real_mmap(address, length, prot, flags, fd, offset);
}
int __wrap_mprotect(void* address, std::size_t length, int prot) {
    if (InArena(address)) {
        if (!OnHostPage(address)) {
            errno = EINVAL;
            return -1;
        }
        length = HostLength(length);
    }
    return __real_mprotect(address, length, prot);
}
int __wrap_madvise(void* address, std::size_t length, int advice) {
    if (InArena(address)) {
        if (!OnHostPage(address)) {
            errno = EINVAL;
            return -1;
        }
        length = HostLength(length);
    }
    return __real_madvise(address, length, advice);
}
int __wrap_msync(void* address, std::size_t length, int flags) {
    if (InArena(address)) {
        if (!OnHostPage(address)) {
            errno = EINVAL;
            return -1;
        }
        length = HostLength(length);
    }
    return __real_msync(address, length, flags);
}
void* __wrap_mremap(void* from, std::size_t old_length, std::size_t new_length, int flags, ...) {
    va_list args;
    va_start(args, flags);
    void* const to = va_arg(args, void*);
    va_end(args);
    if ((InArena(from) && !OnHostPage(from)) || (InArena(to) && !OnHostPage(to))) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    return __real_mremap(from, HostLength(old_length), HostLength(new_length), flags, to);
}
}

namespace {

// Whether the kernel lets this process read the byte: a fault, without one.
bool Faults(const void* address) {
    static int pipes[2] = {-1, -1};
    if (pipes[0] < 0 && ::pipe(pipes) != 0) {
        std::abort();
    }
    if (::write(pipes[1], address, 1) == 1) {
        char byte;
        (void)!::read(pipes[0], &byte, 1);
        return false;
    }
    return true;
}

// Kernel pages of [address, address + length) that hold memory; both on host
// pages.
std::size_t Resident(void* address, std::size_t length) {
    const auto real = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    std::vector<unsigned char> pages(length / real);
    if (::mincore(address, length, pages.data()) != 0) {
        std::perror("mincore");
        std::exit(2);
    }
    std::size_t count = 0;
    for (const unsigned char page : pages) {
        count += page & 1;
    }
    return count;
}

// The kernel counts a page it is moving as resident, so one look can be wrong;
// memory that was not given back stays.
bool NoneResident(void* address, std::size_t length, int looks = 100) {
    std::size_t count = 0;
    for (int look = 0; look < looks; ++look) {
        count = Resident(address, length);
        if (count == 0) {
            return true;
        }
        ::usleep(2000);
    }
    std::printf("%zu host pages of %zu bytes at %p are still resident\n", count, length, address);
    return false;
}

bool AllAre(const unsigned char* bytes, std::size_t length, unsigned char value) {
    for (std::size_t i = 0; i < length; ++i) {
        if (bytes[i] != value) {
            return false;
        }
    }
    return true;
}

int TemporaryFile(std::size_t size, unsigned char fill) {
    // A phone has no /tmp; the adb shell may write here.
    const char* const folder = std::getenv("TMPDIR");
    std::string name = folder != nullptr ? folder : ::access("/tmp", W_OK) == 0 ? "/tmp" : "/data/local/tmp";
    name += "/tb32-guest-pages-XXXXXX";
    const int fd = ::mkstemp(name.data());
    if (fd < 0) {
        std::perror("mkstemp");
        std::exit(2);
    }
    ::unlink(name.c_str());
    const std::vector<unsigned char> bytes(size, fill);
    if (::write(fd, bytes.data(), size) != static_cast<ssize_t>(size)) {
        std::exit(2);
    }
    return fd;
}

int FileByte(int fd, off_t offset) {
    unsigned char byte = 0;
    return ::pread(fd, &byte, 1, offset) == 1 ? byte : -1;
}

struct World {
    explicit World(std::uint64_t host, std::uint32_t window_end = kWindowEnd, std::uint32_t brk_end = kBrkEnd,
                   std::uint64_t size = kArenaSize)
        : arena(size, host), memory(arena, kWindow, window_end, kBrk, brk_end) {
        g_base = reinterpret_cast<std::uintptr_t>(arena.Base());
        g_size = static_cast<std::uintptr_t>(size);
        g_host = host;
    }
    ~World() { g_base = 0; }

    std::uint32_t Map(std::uint32_t address, std::uint32_t length, int flags = kPrivate | kAnonymous, int fd = -1,
                      std::uint32_t offset = 0, int prot = 3) {
        error = 0;
        return memory.Map(address, length, flags, fd, offset / kPage, &error, prot);
    }
    unsigned char* At(std::uint32_t address) { return reinterpret_cast<unsigned char*>(arena.Ptr(address)); }

    armbat::GuestArena arena;
    armbat::GuestMemory memory;
    std::int32_t error = 0;
};

// What a guest does all day, one page at a time.
void SmallPages(std::uint64_t host) {
    World w(host);
    CHECK(w.arena.Ok());

    // Many small mmaps in a row: the second one used to be refused on 16 KiB.
    std::vector<std::uint32_t> maps;
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t at = w.Map(0, kPage);
        CHECK(at != 0);
        CHECK(at % host == 0);
        if (at != 0) {
            w.At(at)[0] = static_cast<unsigned char>(i + 1);
            maps.push_back(at);
        }
    }
    for (std::size_t i = 0; i < maps.size(); ++i) {
        CHECK(w.At(maps[i])[0] == i + 1);
    }

    // One page of four goes; its neighbours stay readable and keep their bytes.
    const std::uint32_t four = w.Map(0, 4 * kPage);
    std::memset(w.At(four), 0x5a, 4 * kPage);
    CHECK(w.memory.Unmap(four + kPage, kPage));
    CHECK(!w.arena.IsMapped(four + kPage));
    CHECK(w.arena.IsMapped(four, kPage));
    CHECK(w.arena.IsMapped(four + 2 * kPage, 2 * kPage));
    CHECK(w.arena.MappedEnd(four) == four + kPage);
    CHECK(!Faults(w.At(four)) && !Faults(w.At(four + 2 * kPage)));
    CHECK(Faults(w.At(four + kPage)) == (host == kPage));
    CHECK(w.At(four)[0] == 0x5a && w.At(four + 2 * kPage)[0] == 0x5a);
    // Mapped again by address it is a fresh page.
    CHECK(w.Map(four + kPage, kPage, kPrivate | kAnonymous | kFixed) == four + kPage);
    CHECK(w.At(four + kPage)[0] == 0 && w.At(four + 2 * kPage - 1)[0] == 0);
    CHECK(w.At(four + 2 * kPage)[0] == 0x5a);
    // The last page out closes the host page.
    CHECK(w.memory.Unmap(four, 4 * kPage));
    CHECK(Faults(w.At(four)) && Faults(w.At(four + 3 * kPage)));

    // A library: a PROT_NONE reservation, segments on 4 KiB borders over it.
    const int library = TemporaryFile(8 * kPage, 0x11);
    const std::uint32_t image = w.Map(0, 10 * kPage, kPrivate | kAnonymous, -1, 0, 0);
    CHECK(image != 0 && !w.arena.IsMapped(image));
    CHECK(w.Map(image, 3 * kPage, kPrivate | kFixed, library, 0, 5) == image);
    CHECK(w.Map(image + 5 * kPage, 2 * kPage, kPrivate | kFixed, library, 3 * kPage, 3) == image + 5 * kPage);
    CHECK(w.At(image)[0] == 0x11 && w.At(image + 7 * kPage - 1)[0] == 0x11);
    CHECK(!w.arena.IsMapped(image + 3 * kPage) && !w.arena.IsMapped(image + 8 * kPage));
    CHECK(w.arena.IsMapped(image + 5 * kPage, 2 * kPage));
    // RELRO: read-only is recorded, the pages stay readable.
    CHECK(w.memory.Protect(image + 5 * kPage, kPage, 1) == 0);
    CHECK(w.arena.IsMapped(image + 5 * kPage));
    ::close(library);

    // A guard page under a stack.
    const std::uint32_t stack = w.Map(0, 8 * kPage);
    std::memset(w.At(stack), 0x77, 8 * kPage);
    CHECK(w.memory.Protect(stack, kPage, 0) == 0);
    CHECK(!w.arena.IsMapped(stack) && w.arena.IsMapped(stack + kPage, 7 * kPage));
    CHECK(w.At(stack + kPage)[0] == 0x77);
    CHECK(Faults(w.At(stack)) == (host == kPage));
    CHECK(w.memory.Protect(stack, kPage, 3) == 0);
    CHECK(w.At(stack)[0] == 0x77);

    // DONTNEED zeroes exactly its range, also a page that is closed.
    CHECK(w.memory.Advise(stack + kPage, 5 * kPage, 4) == 0);
    CHECK(w.At(stack)[kPage - 1] == 0x77 && w.At(stack + kPage)[0] == 0 && w.At(stack + 6 * kPage - 1)[0] == 0 &&
          w.At(stack + 6 * kPage)[0] == 0x77);
    CHECK(w.memory.Protect(stack, 8 * kPage, 0) == 0);
    CHECK(Faults(w.At(stack + kPage)));
    CHECK(w.memory.Advise(stack + 6 * kPage, kPage, 4) == 0);
    CHECK(Faults(w.At(stack + 6 * kPage)));
    CHECK(w.memory.Protect(stack, 8 * kPage, 3) == 0);
    CHECK(w.At(stack + 6 * kPage)[0] == 0 && w.At(stack + 7 * kPage)[0] == 0x77);

    // brk by a page at a time reads as zero, also after it shrank.
    CHECK(w.memory.Break(0) == kBrk);
    CHECK(w.memory.Break(kBrk + 100) == kBrk + 100);
    w.At(kBrk)[99] = 1;
    CHECK(w.memory.Break(kBrk + 3 * kPage) == kBrk + 3 * kPage);
    w.At(kBrk + 2 * kPage)[0] = 9;
    CHECK(w.memory.Break(kBrk + kPage) == kBrk + kPage);
    CHECK(w.memory.Break(kBrk + 3 * kPage) == kBrk + 3 * kPage);
    CHECK(w.At(kBrk)[99] == 1 && w.At(kBrk + 2 * kPage)[0] == 0);

    // mremap: grow in place, shrink, move.
    const std::uint32_t moving = w.Map(0, kPage);
    w.At(moving)[5] = 42;
    auto grown = w.memory.Remap(moving, kPage, 6 * kPage, 1, 0);
    CHECK(grown.address != 0 && w.At(grown.address)[5] == 42 && w.At(grown.address + 5 * kPage)[0] == 0);
    const std::uint32_t target = w.Map(0, 16 * kPage, kPrivate | kAnonymous, -1, 0, 0);
    auto moved = w.memory.Remap(grown.address, 6 * kPage, 6 * kPage, 3, target + kPage);
    CHECK(moved.address == target + kPage && w.At(target + kPage)[5] == 42);
    CHECK(!w.arena.IsMapped(grown.address));
    auto shrunk = w.memory.Remap(target + kPage, 6 * kPage, kPage, 1, 0);
    CHECK(shrunk.address == target + kPage && !w.arena.IsMapped(target + 2 * kPage));

    // The maps text names guest pages, not host pages.
    char line[32];
    std::snprintf(line, sizeof(line), "%08x-%08x rw-p", target + kPage, target + 2 * kPage);
    CHECK(w.memory.MapsText().find(line) != std::string::npos);
}

// An engine with its own loader asks for the address it was linked at, below the
// window, without MAP_FIXED (七夜HD: 0x12000), and takes no other.
void LowHints(std::uint64_t host) {
    constexpr std::uint32_t kEnd = armbat::GuestMemory::kLowHintEnd;
    constexpr std::uint32_t kLowest = armbat::GuestMemory::kLowestHint;
    World w(host);

    const std::uint32_t engine = w.Map(0x12000, 4 * kPage);
    CHECK(engine == 0x12000);
    CHECK(w.arena.IsMapped(0x12000, 4 * kPage));
    CHECK(w.memory.Unmap(engine, 4 * kPage));
    CHECK(w.Map(0x12000, kPage) == 0x12000);  // free again
    w.At(0x12000)[0] = 7;

    // Taken, or partly taken: it goes to the window, and what is there stays.
    CHECK(w.Map(0x12000, kPage) >= kWindow);
    CHECK(w.Map(0x11000, 2 * kPage) >= kWindow);
    CHECK(w.At(0x12000)[0] == 7);

    // Too low for any process; the first address that is not.
    CHECK(w.Map(kLowest - kPage, kPage) >= kWindow);
    CHECK(w.Map(kLowest, kPage) == kLowest);

    // The container's own page down there (its data cell), with its bytes.
    CHECK(w.arena.Map(0x00500000, kPage));
    w.At(0x00500000)[0] = 0x5a;
    CHECK(w.Map(0x004ff000, 2 * kPage) >= kWindow);
    CHECK(w.At(0x00500000)[0] == 0x5a);
    // The same in the window: taken is a move, not a failure.
    CHECK(w.arena.Map(kWindow + 0x200000, kPage));
    const std::uint32_t moved = w.Map(kWindow + 0x200000, kPage);
    CHECK(moved >= kWindow && moved != kWindow + 0x200000);

    // Nothing at or past the pages the container maps only when it needs them.
    CHECK(w.Map(kEnd, kPage) >= kWindow);
    CHECK(w.Map(kEnd - kPage, 2 * kPage) >= kWindow);
    CHECK(w.Map(kEnd - 2 * kPage, kPage) == kEnd - 2 * kPage);
    // Nor does mremap grow a low range into them: it grows up to them, and
    // past them it moves.
    CHECK(w.memory.Remap(kEnd - 2 * kPage, kPage, 2 * kPage, 0, 0).address == kEnd - 2 * kPage);
    CHECK(w.memory.Remap(kEnd - 2 * kPage, 2 * kPage, 3 * kPage, 0, 0).error == -ENOMEM);
    CHECK(!w.arena.IsMapped(kEnd));
    CHECK(w.memory.Remap(kEnd - 2 * kPage, 2 * kPage, 3 * kPage, 1, 0).address >= kWindow);
    CHECK(!w.arena.IsMapped(kEnd - 2 * kPage) && !w.arena.IsMapped(kEnd));
}

// MAP_SHARED: the file sees what the guest writes there, and nothing else.
void SharedFiles(std::uint64_t host) {
    World w(host);

    // MMKV and SQLite: one 4 KiB page of a file, written back.
    const int small = TemporaryFile(kPage, 0);
    const std::uint32_t view = w.Map(0, kPage, kShared, small);
    CHECK(view != 0);
    w.At(view)[7] = 0x33;
    CHECK(w.memory.Sync(view, kPage, 4) == 0);
    CHECK(FileByte(small, 7) == 0x33);
    CHECK(w.arena.IsMapped(view, kPage) && !w.arena.IsMapped(view + kPage));
    // The next mapping keeps out of that host page.
    const std::uint32_t other = w.Map(0, kPage);
    CHECK(other >= view + host);
    CHECK(w.memory.Unmap(view, kPage));
    CHECK(Faults(w.At(view)));
    ::close(small);

    // Two views of one file.
    const std::uint32_t size = 8 * kPage;
    const int file = TemporaryFile(size, 0x20);
    const std::uint32_t a = w.Map(0, size, kShared, file);
    const std::uint32_t b = w.Map(0, size, kShared, file);
    CHECK(a != 0 && b != 0 && a != b);
    w.At(a)[5 * kPage] = 0x44;
    CHECK(w.At(b)[5 * kPage] == 0x44);

    // Part of a view goes and the place is used again: the file keeps its bytes
    // and the view keeps the rest.
    CHECK(w.memory.Unmap(a + kPage, kPage));
    CHECK(!w.arena.IsMapped(a + kPage) && w.arena.IsMapped(a, kPage));
    w.At(a)[1] = 0x45;
    CHECK(FileByte(file, 1) == 0x45);
    CHECK(w.Map(a + kPage, kPage, kPrivate | kAnonymous | kFixed) == a + kPage);
    std::memset(w.At(a + kPage), 0xee, kPage);
    CHECK(FileByte(file, kPage) == 0x20 && w.At(b)[kPage] == 0x20);
    CHECK(w.At(a)[0] == 0x20 && w.At(a)[1] == 0x45 && w.At(a + 2 * kPage)[0] == 0x20);
    // Whole host pages of the view are still the file.
    w.At(a)[7 * kPage] = 0x46;
    CHECK(FileByte(file, 7 * kPage) == 0x46 && w.At(b)[7 * kPage] == 0x46);

    // The same through a hint: never inside a host page that shows a file.
    CHECK(w.memory.Unmap(b + 3 * kPage, kPage));
    const std::uint32_t hinted = w.Map(b + 3 * kPage, kPage);
    CHECK(hinted != 0 && (hinted == b + 3 * kPage) == (host == kPage));
    std::memset(w.At(hinted), 0xdd, kPage);
    CHECK(FileByte(file, 3 * kPage) == 0x20);

    // Piece by piece until nothing is left: each host page closes.
    for (std::uint32_t page = 0; page < 8; ++page) {
        CHECK(w.memory.Unmap(b + page * kPage, kPage));
    }
    CHECK(Faults(w.At(b)) && Faults(w.At(b + 7 * kPage)));
    const std::uint32_t reuse = w.Map(b, size, kPrivate | kAnonymous | kFixed);
    CHECK(reuse == b && w.At(b)[0] == 0);
    std::memset(w.At(b), 0xcc, size);
    CHECK(FileByte(file, 0) == 0x20 && FileByte(file, 7 * kPage) == 0x46);

    // A shared view that moves is still the file.
    const std::uint32_t c = w.Map(0, size, kShared, file);
    const auto moved = w.memory.Remap(c, size, size, 3, kWindow + 0x200000);
    CHECK(moved.address == kWindow + 0x200000);
    w.At(moved.address)[2 * kPage] = 0x47;
    CHECK(FileByte(file, 2 * kPage) == 0x47);

    // A view that ends exactly where another mapping starts is still the file:
    // a JIT's two views of one page, in the gaps a used address space has.
    const std::uint32_t chunk = static_cast<std::uint32_t>(host);
    const std::uint32_t row = w.Map(0, 5 * chunk);
    std::memset(w.At(row), 0x66, 5 * chunk);
    CHECK(w.memory.Unmap(row + chunk, chunk) && w.memory.Unmap(row + 3 * chunk, chunk));
    const std::uint32_t rw = w.Map(row + chunk, chunk, kShared, file);
    const std::uint32_t rx = w.Map(row + 3 * chunk, chunk, kShared | kFixed, file);
    CHECK(rw == row + chunk && rx == row + 3 * chunk);
    w.At(rw)[9] = 0x48;
    CHECK(w.At(rx)[9] == 0x48 && FileByte(file, 9) == 0x48);
    // Moved up against a neighbour as well.
    CHECK(w.memory.Unmap(rx, chunk));
    const auto beside = w.memory.Remap(rw, chunk, chunk, 3, rx);
    CHECK(beside.address == rx);
    w.At(rx)[9] = 0x49;
    CHECK(FileByte(file, 9) == 0x49 && w.At(row + 4 * chunk)[0] == 0x66);

    // PROT_NONE on a view, then its pages again.
    CHECK(w.memory.Protect(moved.address, size, 0) == 0);
    CHECK(Faults(w.At(moved.address)));
    CHECK(w.memory.Protect(moved.address, size, 3) == 0);
    CHECK(w.At(moved.address)[2 * kPage] == 0x47);
    ::close(file);
}

// Freed memory goes back to the kernel, and whatever is mapped there next reads
// as zero, in every order.
void GivenBack(std::uint64_t host) {
    World w(host);
    constexpr std::uint32_t kBig = 256 * kPage;
    constexpr int kAt = kPrivate | kAnonymous | kFixed;

    // Never mapped, mapped, freed: only the middle one may hold old bytes.
    const std::uint32_t big = kWindow + 0x100000;
    CHECK(w.arena.UsedPages(big, big + kBig).second == 0);
    CHECK(w.Map(big, kBig, kAt) == big);
    CHECK(NoneResident(w.At(big), kBig));
    CHECK(w.arena.UsedPages(big, big + kBig) == std::make_pair(std::uint64_t{big}, std::uint64_t{big + kBig}));
    std::memset(w.At(big), 0x61, kBig);
    CHECK(Resident(w.At(big), kBig) != 0);
    CHECK(w.memory.Unmap(big, kBig));
    CHECK(NoneResident(w.At(big), kBig));
    CHECK(w.arena.UsedPages(big, big + kBig).second == 0);
    CHECK(w.Map(big, kBig, kAt) == big);
    CHECK(AllAre(w.At(big), kBig, 0));

    // Part of it goes, off the host's borders: what stays keeps its bytes.
    std::memset(w.At(big), 0x62, kBig);
    CHECK(w.memory.Unmap(big + kPage, kBig - 3 * kPage));
    CHECK(NoneResident(w.At(big + 4 * kPage), kBig - 8 * kPage));
    CHECK(AllAre(w.At(big), kPage, 0x62) && AllAre(w.At(big + kBig - 2 * kPage), 2 * kPage, 0x62));
    // A small piece beside it, then one map over used and given-back pages.
    CHECK(w.memory.Unmap(big + kBig - 2 * kPage, kPage));
    CHECK(w.Map(big + kPage, kBig - 2 * kPage, kAt) == big + kPage);
    CHECK(AllAre(w.At(big), kPage, 0x62) && AllAre(w.At(big + kPage), kBig - 2 * kPage, 0) &&
          AllAre(w.At(big + kBig - kPage), kPage, 0x62));
    // Mapped over without a munmap.
    std::memset(w.At(big), 0x63, kBig);
    CHECK(w.Map(big + 3 * kPage, kBig - 5 * kPage, kAt) == big + 3 * kPage);
    CHECK(AllAre(w.At(big), 3 * kPage, 0x63) && AllAre(w.At(big + 3 * kPage), kBig - 5 * kPage, 0) &&
          AllAre(w.At(big + kBig - 2 * kPage), 2 * kPage, 0x63));

    // Small pieces one after the other, in both directions, then all at once.
    for (const bool up : {true, false}) {
        std::memset(w.At(big), 0x64, kBig);
        for (std::uint32_t i = 0; i < kBig / kPage; ++i) {
            CHECK(w.memory.Unmap(big + (up ? i : kBig / kPage - 1 - i) * kPage, kPage));
        }
        CHECK(NoneResident(w.At(big), kBig));
        CHECK(w.Map(big, kBig, kAt) == big);
        CHECK(AllAre(w.At(big), kBig, 0));
    }

    // A closed page of the guest's own, and one of the container's, in the host
    // page where the freed range starts: both keep their bytes.
    std::memset(w.At(big), 0x65, kBig);
    CHECK(w.memory.Protect(big, kPage, 0) == 0);
    CHECK(w.memory.Unmap(big + kPage, kBig - kPage));
    CHECK(w.memory.Protect(big, kPage, 3) == 0);
    CHECK(AllAre(w.At(big), kPage, 0x65));
    CHECK(w.memory.Unmap(big, kPage));
    CHECK(w.arena.Map(big, kPage));
    std::memset(w.At(big), 0x66, kPage);
    CHECK(w.memory.Protect(big, kPage, 0) == 0);
    CHECK(w.Map(big + kPage, kBig - kPage, kAt) == big + kPage);
    CHECK(AllAre(w.At(big + kPage), kBig - kPage, 0));
    std::memset(w.At(big + kPage), 0x67, kBig - kPage);
    CHECK(w.memory.Unmap(big + kPage, kBig - kPage));
    CHECK(w.memory.Protect(big, kPage, 3) == 0);
    CHECK(AllAre(w.At(big), kPage, 0x66));
    CHECK(w.arena.Unmap(big, kPage));

    // A stray write on either side of a mapped page, where the host page lets
    // it through; nothing was ever mapped here.
    const std::uint32_t fresh = kWindow + 0x40000;
    CHECK(w.Map(fresh + kPage, kPage, kAt) == fresh + kPage);
    for (const std::uint32_t stray : {fresh, fresh + 2 * kPage}) {
        if (!Faults(w.At(stray))) {
            w.At(stray)[9] = 0x68;
        }
        CHECK(w.Map(stray, kPage, kAt) == stray);
        CHECK(AllAre(w.At(stray), kPage, 0));
    }
    CHECK(w.memory.Unmap(fresh, 3 * kPage));

    // Shared views whose ends are not on host borders: the file keeps its
    // bytes, and none of them show in what comes next.
    const std::uint32_t view_size = 61 * kPage;
    const int file = TemporaryFile(64 * kPage, 0x21);
    for (const std::uint32_t skip : {0u, 5u}) {
        CHECK(w.Map(big, view_size, kShared | kFixed, file) == big);
        CHECK(w.At(big)[view_size - 1] == 0x21);
        CHECK(w.memory.Unmap(big + skip * kPage, view_size - skip * kPage));
        CHECK(w.Map(big + skip * kPage, kBig, kAt) == big + skip * kPage);
        CHECK(AllAre(w.At(big), skip * kPage, 0x21) && AllAre(w.At(big + skip * kPage), kBig, 0));
        std::memset(w.At(big + skip * kPage), 0x69, kBig);
        CHECK(FileByte(file, skip * kPage) == 0x21 && FileByte(file, view_size - 1) == 0x21 &&
              FileByte(file, 64 * kPage - 1) == 0x21);
        CHECK(w.memory.Unmap(big, kBig + skip * kPage));
        CHECK(NoneResident(w.At(big), kBig));
    }
    // A view over private memory, and private memory again.
    CHECK(w.Map(big, kBig, kAt) == big);
    std::memset(w.At(big), 0x6a, kBig);
    CHECK(w.Map(big + 8 * kPage, view_size, kShared | kFixed, file) == big + 8 * kPage);
    CHECK(w.memory.Unmap(big, kBig));
    CHECK(w.Map(big, kBig, kAt) == big);
    CHECK(AllAre(w.At(big), kBig, 0));
    ::close(file);

    // mremap: the tail that goes, the range that is left behind, the growth.
    std::memset(w.At(big), 0x6b, kBig);
    CHECK(w.memory.Remap(big, kBig, 3 * kPage, 1, 0).address == big);
    CHECK(NoneResident(w.At(big + 4 * kPage), kBig - 4 * kPage));
    CHECK(w.memory.Remap(big, 3 * kPage, kBig, 1, 0).address == big);
    CHECK(AllAre(w.At(big), 3 * kPage, 0x6b) && AllAre(w.At(big + 3 * kPage), kBig - 3 * kPage, 0));
    std::memset(w.At(big), 0x6c, kBig);
    const std::uint32_t target = big + 2 * kBig;
    CHECK(w.memory.Remap(big, kBig, kBig, 3, target).address == target);
    CHECK(AllAre(w.At(target), kBig, 0x6c) && NoneResident(w.At(big), kBig));
    CHECK(w.Map(big, kBig, kAt) == big);
    CHECK(AllAre(w.At(big), kBig, 0));

    // brk down and up again.
    const std::uint32_t half = kBrk + 100 * kPage + 7;
    CHECK(w.memory.Break(kBrkEnd) == kBrkEnd);
    std::memset(w.At(kBrk), 0x6d, kBrkEnd - kBrk);
    CHECK(w.memory.Break(half) == half);
    CHECK(NoneResident(w.At(kBrk + 103 * kPage), kBrkEnd - kBrk - 103 * kPage));
    CHECK(w.memory.Break(kBrkEnd) == kBrkEnd);
    CHECK(AllAre(w.At(kBrk), 101 * kPage, 0x6d) &&
          AllAre(w.At(kBrk + 101 * kPage), kBrkEnd - kBrk - 101 * kPage, 0));
}

// Threads that map, check for zero, fill, check and free in one window.
void Together(std::uint64_t host, int rounds) {
    World w(host);
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (unsigned id = 1; id <= 4; ++id) {
        threads.emplace_back([&, id] {
            std::mt19937 random(id);
            for (int i = 0; i < rounds; ++i) {
                const std::uint32_t size = static_cast<std::uint32_t>(1 + random() % 40) * kPage;
                std::int32_t error = 0;
                const std::uint32_t at = w.memory.Map(0, size, kPrivate | kAnonymous, -1, 0, &error);
                if (at == 0 || !AllAre(w.At(at), size, 0)) {
                    bad.fetch_add(1);
                    return;
                }
                std::memset(w.At(at), static_cast<int>(id), size);
                if (!AllAre(w.At(at), size, static_cast<unsigned char>(id)) || !w.memory.Unmap(at, size)) {
                    bad.fetch_add(1);
                    return;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(bad.load() == 0);
}

// ---- random calls against a page table -------------------------------------

// One random call; what the numbers mean is up to Pages::Run.
struct Call {
    int kind;
    std::uint32_t a, b, c, d;
};
enum Kind {
    kMap, kMapFile, kUnmap, kProtect, kAdvise, kRemap, kBreak, kWrite, kFileWrite, kStray, kContainer, kSync, kKeep,
    kWrongFile, kHeldCode, kMapsText
};

// Rules that are asked for on their own, so that one that is broken does not
// hide the others.
struct Rules {
    bool brk = false;     // brk beside other mappings, and pages it gave back
    bool hint = false;    // shared memory with an address that is only a wish
    bool failed = false;  // an mmap of a file that cannot be mapped, MAP_FIXED too
};

constexpr std::uint32_t kFilePages = 24;
constexpr std::uint32_t kFileTail = 1000;  // bytes of the file in its last page
constexpr std::uint32_t kFileSize = (kFilePages - 1) * kPage + kFileTail;

std::string Hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

// The guest's pages as a device has them: what is mapped where, with which
// protection and bytes, and whether it is the file itself. Four pieces of the
// address space: the mmap window, the container's own memory (heap, images,
// stacks), which the guest may close and open but not take, brk, and the end of
// the low memory a wished address may take, with the pages above it that only
// the container and MAP_FIXED do.
class Pages {
public:
    Pages(std::uint64_t host, const Rules& rules, int file, unsigned char* view, std::string* story)
        : host_(static_cast<std::uint32_t>(host / kPage)), rules_(rules), fd_(file), view_(view), story_(story),
          world_(host, kWindow + kAreas[0].count * kPage, kBrk + kAreas[2].count * kPage, 0x05000000),
          pages_(kAll), file_(kFilePages) {
        for (std::uint32_t page = 0; page < kFilePages; ++page) {
            FileWrite(page, static_cast<unsigned char>(100 + page));
        }
    }

    // What broke, or "".
    std::string Run(const std::vector<Call>& calls) {
        for (const Call& call : calls) {
            std::string broke = One(call);
            if (broke.empty()) {
                broke = CheckPages();
            }
            if (!broke.empty()) {
                return broke;
            }
            Tell("\n");
        }
        Tell("    (the end)");
        std::string broke = CheckKernel();
        return broke.empty() ? CheckMaps() : broke;
    }

private:
    enum What : unsigned char {
        kFree,
        kPlain,  // anonymous
        kCopy,   // of a file: a private mapping, or a shared one that could not be the file
        kFile,   // the file's own page
        kOwn,    // the container's
        kHeap,   // brk
        kGone    // given back by brk; still open today, and asked about only with Rules::brk
    };
    struct Page {
        What what = kFree;
        int prot = 3;
        unsigned char byte = 0;       // every byte of it, but for the tail of the file's last page
        std::uint32_t file_page = 0;  // kCopy and kFile
        int map = 0;                  // which mmap made it
        bool ran = false;             // executable since it is at this address
        bool may_have_run = false;    // or before it moved here
    };
    struct Area {
        std::uint32_t start;
        std::uint32_t first;
        std::uint32_t count;
    };
    struct Span {
        std::uint32_t first;
        std::uint32_t count;
        std::uint32_t End() const { return first + count; }
    };
    static constexpr std::uint32_t kLowEnd = armbat::GuestMemory::kLowHintEnd;
    static constexpr std::uint32_t kAll = 160 + 40 + 48 + 32;
    static constexpr Area kAreas[4] = {
        {kWindow, 0, 160}, {0x02001000, 160, 40}, {kBrk, 200, 48}, {kLowEnd - 24 * kPage, 248, 32}};

    static const Area& AreaOf(std::uint32_t index) {
        return index < kAreas[1].first   ? kAreas[0]
               : index < kAreas[2].first ? kAreas[1]
               : index < kAreas[3].first ? kAreas[2]
                                         : kAreas[3];
    }
    static std::uint32_t At(std::uint32_t index) {
        const Area& area = AreaOf(index);
        return area.start + (index - area.first) * kPage;
    }
    static std::string Name(const Span& span) { return Hex(At(span.first)) + ", " + std::to_string(span.count) + " pages"; }

    static bool Live(const Page& page) { return page.what == kPlain || page.what == kCopy || page.what == kFile; }
    static bool Foreign(const Page& page) { return page.what == kOwn || page.what == kHeap || page.what == kGone; }
    static bool Open(const Page& page) { return page.what != kFree && page.what != kGone && page.prot != 0; }
    // A page of a shared view that the file does not reach: open, and SIGBUS.
    static bool PastFile(const Page& page) { return page.what == kFile && page.file_page >= kFilePages; }
    static bool Touchable(const Page& page) { return Open(page) && !PastFile(page); }
    template <typename Test>
    bool Any(const Span& span, Test&& test) const {
        for (std::uint32_t i = span.first; i < span.End(); ++i) {
            if (test(pages_[i])) {
                return true;
            }
        }
        return false;
    }
    bool AnyLive(const Span& span) const { return Any(span, Live); }
    bool AnyForeign(const Span& span) const { return Any(span, Foreign); }
    bool AnyGone(const Span& span) const {
        return Any(span, [](const Page& page) { return page.what == kGone; });
    }
    bool AllFree(const Span& span) const {
        return !Any(span, [](const Page& page) { return page.what != kFree; });
    }

    // The other guest pages of the host pages that `span` reaches into: true
    // when `test` holds for one of them.
    template <typename Test>
    bool Beside(const Span& span, bool before, bool after, Test&& test) const {
        const Area& area = AreaOf(span.first);
        const std::uint32_t skew = (area.start / kPage) % host_;
        const std::uint32_t low = (span.first - area.first + skew) / host_ * host_;
        const std::uint32_t high = (span.End() - area.first + skew + host_ - 1) / host_ * host_;
        for (std::uint32_t at = std::max(low, skew); at < std::min(high, area.count + skew); ++at) {
            const std::uint32_t index = area.first + at - skew;
            if (((before && index < span.first) || (after && index >= span.End())) && test(pages_[index])) {
                return true;
            }
        }
        return false;
    }
    bool BesideFile(const Span& span) const {
        return Beside(span, true, true, [](const Page& page) { return page.what == kFile; });
    }
    bool TailFree(const Span& span) const {
        return !Beside(span, false, true, [](const Page& page) { return page.what != kFree; });
    }
    // Whether the host page shows a file that has ended before this guest page:
    // one of a view, or a free one beside the view's in that host page.
    bool NoFileHere(std::uint32_t index) const {
        return PastFile(pages_[index]) || (pages_[index].what == kFree && Beside({index, 1}, true, true, [&](const Page& page) {
                   const auto at = static_cast<std::uint32_t>(&page - pages_.data());
                   return page.what == kFile && page.file_page + index >= kFilePages + at;
               }));
    }
    bool OnHostPage(std::uint32_t index) const { return (At(index) / kPage) % host_ == 0; }

    // Whether the window has room for `count` pages in host pages of their own.
    bool Room(std::uint32_t count) const {
        const std::uint32_t need = (count + host_ - 1) / host_ * host_;
        for (std::uint32_t first = 0; first + need <= kAreas[0].count; first += host_) {
            if (AllFree({first, need})) {
                return true;
            }
        }
        return false;
    }

    static std::uint32_t Length(const Page& page) {
        return (page.what == kCopy || page.what == kFile) && page.file_page == kFilePages - 1 ? kFileTail : kPage;
    }
    unsigned char Byte(const Page& page) const { return page.what == kFile ? file_[page.file_page] : page.byte; }
    unsigned char NextByte() { return next_ = static_cast<unsigned char>(next_ % 99 + 1); }

    void Tell(const std::string& text) {
        if (story_ != nullptr) {
            *story_ += text;
        }
    }
    void FileWrite(std::uint32_t page, unsigned char byte) {
        file_[page] = byte;
        std::memset(view_ + page * kPage, byte, page == kFilePages - 1 ? kFileTail : kPage);
    }

    // A place for a call: mostly short, half of them on a border of four.
    // `wish` picks among the places a wished address may be.
    Span Pick(std::uint32_t a, std::uint32_t b, bool wish = false) const {
        const std::uint32_t area = wish ? ((a % 16) < 12 ? 0 : 3)
                                   : (a % 16) < 9  ? 0
                                   : (a % 16) < 11 ? 3
                                   : (a % 16) < 14 ? 1
                                                   : 2;
        const std::uint32_t size = kAreas[area].count;
        std::uint32_t first = (a >> 5) % size;
        first = (a & 16) != 0 ? first / 4 * 4 : first;
        const std::uint32_t count = (b & 3) != 0 ? 1 + (b >> 2) % 8 : 4 + 4 * ((b >> 2) % 6);
        return {kAreas[area].first + first, std::min(count, size - first)};
    }
    // A length that rounds up to `count` pages.
    static std::uint32_t Bytes(std::uint32_t count, std::uint32_t random) {
        return count * kPage - ((random & 7) == 0 ? (random >> 3) % kPage : 0);
    }

    void Free(const Span& span) {
        for (std::uint32_t i = span.first; i < span.End(); ++i) {
            pages_[i] = Page{};
        }
    }
    // Something new in part of a host page that shows a file: the rest of that
    // host page is a copy from here on.
    void Unshare(const Span& span) {
        for (std::uint32_t i = 0; i < kAll; ++i) {
            if ((i < span.first || i >= span.End()) && pages_[i].what == kFile && &AreaOf(i) == &AreaOf(span.first)) {
                const std::uint32_t host = At(i) / kPage / host_;
                if (host == At(span.first) / kPage / host_ || host == At(span.End() - 1) / kPage / host_) {
                    pages_[i].byte = PastFile(pages_[i]) ? 0 : file_[pages_[i].file_page];
                    pages_[i].what = kCopy;
                }
            }
        }
    }
    void Fill(std::uint32_t index, unsigned char byte) {
        Page& page = pages_[index];
        std::memset(world_.At(At(index)), byte, Length(page));
        if (page.what == kFile) {
            file_[page.file_page] = byte;
        } else {
            page.byte = byte;
        }
    }

    std::string One(const Call& call) {
        switch (call.kind) {
        case kMap: return Map(call, false, false);
        case kMapFile: return Map(call, true, false);
        case kWrongFile: return Map(call, true, true);
        case kUnmap: return Unmap(call);
        case kProtect: return Protect(call);
        case kAdvise: return Advise(call);
        case kRemap: return Remap(call);
        case kBreak: return Break(call);
        case kSync: return Sync(call);
        case kHeldCode: return HeldCode(call);
        case kMapsText: Tell("    maps"); return CheckMaps();
        case kWrite: {
            const Span span = Pick(call.a, call.b);
            Tell("    write " + Name(span));
            const unsigned char byte = NextByte();
            for (std::uint32_t i = span.first; i < span.End(); ++i) {
                if (Touchable(pages_[i])) {
                    Fill(i, byte);
                }
            }
            return "";
        }
        case kFileWrite: {
            const std::uint32_t page = call.a % kFilePages;
            Tell("    write page " + std::to_string(page) + " of the file");
            FileWrite(page, NextByte());
            return "";
        }
        case kStray: {
            // Guest code reaches a page that is not mapped when another page of
            // its host page is.
            const Span span{Pick(call.a, 1).first, 1};
            if (pages_[span.first].what == kFree && Beside(span, true, true, Open) && !BesideFile(span)) {
                Tell("    stray write at " + Hex(At(span.first)));
                std::memset(world_.At(At(span.first)), NextByte(), kPage);
            }
            return "";
        }
        case kContainer: {
            // Its own memory, or low memory and the pages above it.
            Span span = Pick(call.a / 16 * 16 + ((call.c & 4) != 0 ? 9 : 11), call.b);
            const auto open = [](const Page& page) { return page.what == kOwn && page.prot != 0; };
            if (AllFree(span) && !BesideFile(span)) {
                Tell("    the container maps " + Name(span));
                if (!world_.arena.Map(At(span.first), span.count * kPage)) {
                    return "the container cannot map its memory";
                }
                for (std::uint32_t i = span.first; i < span.End(); ++i) {
                    pages_[i].what = kOwn;
                    held_[i] = true;
                    Fill(i, NextByte());
                }
            } else if ((call.c & 3) == 0 && !Any(span, [&](const Page& page) { return !open(page); })) {
                Tell("    the container unmaps " + Name(span));
                (void)world_.arena.Unmap(At(span.first), span.count * kPage);
                Free(span);
            }
            return "";
        }
        case kKeep: {
            const Span span = Pick(call.a, call.b, true);
            Tell("    keep on unmap " + Name(span));
            world_.memory.KeepOnUnmap(At(span.first), span.count * kPage);
            kept_.push_back(span);
            return "";
        }
        }
        return "";
    }

    std::string Map(const Call& call, bool file, bool wrong) {
        static constexpr int kProts[8] = {3, 3, 3, 3, 0, 1, 5, 7};
        const int prot = kProts[call.d % 8];
        std::uint32_t mode = (call.c >> 1) % 4;  // no address, a wish, MAP_FIXED, MAP_FIXED_NOREPLACE
        if (wrong && !rules_.failed) {
            if (host_ != 1) {
                return "";  // pages cleared for it stay in memory
            }
            mode = 0;
        }
        const bool fixed = mode >= 2;
        const bool shared = (call.c & 1) != 0;
        Span span = Pick(call.a, call.b, !fixed);
        std::uint32_t offset = 0;
        if (file) {
            offset = (call.c >> 8) % kFilePages;
            offset = (call.c & 0x80) != 0 ? offset / 4 * 4 : offset;
            // Either kind may reach past the file: a private mapping is zero
            // there, a shared one is SIGBUS.
        }
        if (fixed && AnyGone(span)) {
            return "";
        }
        constexpr int kNoReplace = 0x100000;
        const bool no_replace = mode == 3;
        const int flags = (shared ? kShared : kPrivate) | (file ? 0 : kAnonymous) |
                          (mode == 2 ? kFixed : no_replace ? kNoReplace | ((call.d & 8) != 0 ? kFixed : 0) : 0);
        const std::uint32_t address = mode == 0 ? 0 : At(span.first);
        const int fd = !file ? -1 : wrong ? WrongFile(call.d) : fd_;
        Tell("    mmap(" + Hex(address) + ", " + std::to_string(span.count) + " pages, prot " + std::to_string(prot) +
             (shared ? ", SHARED" : ", PRIVATE") + (mode == 2 ? "|FIXED" : no_replace ? "|FIXED_NOREPLACE" : "") +
             (wrong ? ", a file that cannot be mapped" : file ? ", file page " + std::to_string(offset) : "") + ")");
        const std::uint32_t got =
            world_.Map(address, Bytes(span.count, call.d >> 8), flags, fd, offset * kPage, prot);
        Tell(got != 0 ? " = " + Hex(got) : " = " + std::to_string(world_.error));
        if (wrong) {
            return got == 0 ? "" : "a file that cannot be mapped was mapped";
        }

        if (fixed) {
            const int refused = AnyForeign(span) ? (no_replace ? EEXIST : ENOMEM)
                                : no_replace && AnyLive(span) ? EEXIST
                                                              : 0;
            if (refused != 0) {
                return got == 0 && world_.error == -refused
                           ? ""
                           : "a fixed mmap over what must stay gave " + Hex(got) + ", error " +
                                 std::to_string(world_.error) + ", not " + std::to_string(-refused);
            }
            if (got != address) {
                return "a fixed mmap is not at its address";
            }
            Free(span);
            Unshare(span);
        } else {
            const bool below = address < kWindow && address + span.count * kPage <= kLowEnd;
            const bool wish = mode == 1 && (address >= kWindow || below) && AllFree(span) && !BesideFile(span) &&
                              (!shared || (!file && rules_.hint) || (OnHostPage(span.first) && TailFree(span)));
            if (got == 0) {
                return world_.error == -ENOMEM && !wish && !Room(span.count) ? "" : "mmap found no room, but there is";
            }
            if (wish && got != address) {
                return "mmap did not take the free address it was given";
            }
            if (mode != 1 || !below || got != address) {
                if (got < kWindow || got + span.count * kPage > At(kAreas[0].count - 1) + kPage || got % kPage != 0 ||
                    (got % (host_ * kPage) != 0 && got != address)) {
                    return "mmap gave an address outside the window or inside a host page";
                }
                span.first = (got - kWindow) / kPage;
            }
            if (!AllFree(span)) {
                return "mmap gave memory that is in use";
            }
        }

        // Whether the view is the file has to be asked: where a 16 KiB host
        // page cannot be the file's, it may be a copy.
        bool is_file = false;
        if (file && shared) {
            if (prot == 0 && world_.memory.Protect(got, span.count * kPage, 3) != 0) {
                return "mprotect of a new view failed";
            }
            unsigned char* const seen = view_ + offset * kPage;
            const unsigned char old = *seen;
            *world_.At(got) = static_cast<unsigned char>(~old);
            is_file = *seen == static_cast<unsigned char>(~old);
            *world_.At(got) = old;
            if (prot == 0) {
                (void)world_.memory.Protect(got, span.count * kPage, 0);
            }
            if (!is_file && offset % host_ == 0 && OnHostPage(span.first) && (mode != 1 || rules_.hint) &&
                (!fixed || TailFree(span))) {
                return "a shared view is a copy: what the guest writes never reaches the file";
            }
        }
        ++maps_;
        for (std::uint32_t i = 0; i < span.count; ++i) {
            Page& page = pages_[span.first + i];
            page.what = !file ? kPlain : is_file ? kFile : kCopy;
            page.prot = prot;
            page.map = maps_;
            page.file_page = file ? offset + i : 0;
            page.byte = file && offset + i < kFilePages ? file_[offset + i] : 0;
            // Code is asked for as the guest's mprotect of a new view was.
            page.ran = page.may_have_run = (prot & 4) != 0;
        }
        const std::string broke = CheckPages();
        if (broke.empty() && !is_file && prot != 0 && (call.d & 0x30) != 0) {
            const unsigned char byte = NextByte();
            for (std::uint32_t i = span.first; i < span.End(); ++i) {
                Fill(i, byte);
            }
        }
        return broke;
    }

    // Descriptors no mapping can be made of.
    int WrongFile(std::uint32_t which) const {
        static const int write_only = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        static const int folder = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        return which % 3 == 0 ? 987654 : which % 3 == 1 ? write_only : folder;
    }

    std::string Unmap(const Call& call) {
        const Span span = Pick(call.a, call.b);
        Tell("    munmap(" + Name(span) + ")");
        if (world_.memory.Unmap(At(span.first) + 8, kPage)) {
            return "munmap took an address that is not on a page";
        }
        std::vector<bool> kept(kAll);
        for (auto keep = kept_.begin(); keep != kept_.end();) {
            if (keep->first < span.End() && span.first < keep->End()) {
                std::fill_n(kept.begin() + keep->first, keep->count, true);
                keep = kept_.erase(keep);
            } else {
                ++keep;
            }
        }
        if (!world_.memory.Unmap(At(span.first), Bytes(span.count, call.c))) {
            return "munmap failed";
        }
        for (std::uint32_t i = span.first; i < span.End(); ++i) {
            if (Live(pages_[i]) && !kept[i]) {
                pages_[i] = Page{};
            }
        }
        return CheckGivenBack();
    }

    std::string Protect(const Call& call) {
        static constexpr int kProts[8] = {0, 0, 0, 3, 3, 3, 1, 5};
        const Span span = Pick(call.a, call.b);
        const int prot = kProts[call.c % 8];
        if (AnyGone(span)) {
            return "";
        }
        Tell("    mprotect(" + Name(span) + ", " + std::to_string(prot) + ")");
        const int want = Any(span, [](const Page& page) { return page.what == kFree; }) ? -ENOMEM : 0;
        const int got = world_.memory.Protect(At(span.first), Bytes(span.count, call.d), prot);
        if (got != want) {
            return "mprotect gave " + std::to_string(got) + ", not " + std::to_string(want);
        }
        for (std::uint32_t i = span.first; want == 0 && i < span.End(); ++i) {
            pages_[i].prot = prot;
            pages_[i].ran = pages_[i].ran || (prot & 4) != 0;
            pages_[i].may_have_run = pages_[i].may_have_run || (prot & 4) != 0;
        }
        return "";
    }

    std::string Advise(const Call& call) {
        // DONTNEED most of the time, then every other advice, a few that a 3.18
        // kernel does not know (8 is MADV_FREE) and REMOVE, for shared memory.
        const int advice = (call.c & 3) != 0 ? 4 : static_cast<int>((call.c >> 2) % 20);
        const bool known = advice <= 4 || (advice >= 10 && advice <= 17);
        const Span span = Pick(call.a, call.b);
        Tell("    madvise(" + Name(span) + ", " + std::to_string(advice) + ")");
        const int want = !known ? -EINVAL : Any(span, [](const Page& page) { return !Live(page); }) ? -ENOMEM : 0;
        const int got = world_.memory.Advise(At(span.first), Bytes(span.count, call.d), advice);
        if (got != want) {
            return "madvise gave " + std::to_string(got) + ", not " + std::to_string(want);
        }
        for (std::uint32_t i = span.first; advice == 4 && i < span.End(); ++i) {
            if (pages_[i].what == kPlain) {
                pages_[i].byte = 0;
            }
        }
        return "";
    }

    std::string Sync(const Call& call) {
        const Span span = Pick(call.a, call.b);
        const int flags = static_cast<int>(call.c % 10);
        Tell("    msync(" + Name(span) + ", " + std::to_string(flags) + ")");
        const int want = flags > 7 || (flags & 5) == 5                                        ? -EINVAL
                         : Any(span, [](const Page& page) { return !Live(page); }) ? -ENOMEM
                                                                                    : 0;
        const int got = world_.memory.Sync(At(span.first), Bytes(span.count, call.d), flags);
        return got == want ? "" : "msync gave " + std::to_string(got) + ", not " + std::to_string(want);
    }

    std::string HeldCode(const Call& call) {
        const Span span = Pick(call.a, call.b);
        Tell("    held code " + Name(span));
        const bool held = world_.memory.HeldCode(At(span.first), Bytes(span.count, call.c));
        if (!held && Any(span, [](const Page& page) { return Live(page) && page.ran; })) {
            return "pages that were executable count as never executable: their translations stay";
        }
        if (held && !Any(span, [](const Page& page) { return Live(page) && page.may_have_run; })) {
            return "pages that were never executable count as code";
        }
        return "";
    }

    // mremap. The old range is one mapping as a device sees it, or EFAULT.
    std::string Remap(const Call& call) {
        constexpr std::uint32_t kMayMove = 1;
        constexpr std::uint32_t kFixedTo = 2;
        const std::uint32_t flags = (call.d & 7) == 7 ? (call.d >> 3) % 8 : (call.d & 3) == 0 ? 3 : (call.d & 3) == 1 ? 0 : 1;
        const bool fixed = (flags & kFixedTo) != 0;
        Span from = Pick(call.a, call.b);
        // Often a whole mapping, as an allocator moves one.
        if ((call.b & 0x100) != 0 && Live(pages_[from.first])) {
            const int map = pages_[from.first].map;
            const Area& area = AreaOf(from.first);
            std::uint32_t end = from.first;
            while (end < area.first + area.count && Live(pages_[end]) && pages_[end].map == map) {
                ++end;
            }
            from.count = end - from.first;
        }
        const Page head = pages_[from.first];
        const bool one = [&] {
            return !Any(from, [&](const Page& page) {
                const std::uint32_t at = static_cast<std::uint32_t>(&page - &pages_[from.first]);
                return !Live(page) || (page.what == kPlain) != (head.what == kPlain) || page.prot != head.prot ||
                       (head.what != kPlain && page.file_page != head.file_page + at);
            });
        }();
        // The same file by two mmaps, or half of it a copy: a device joins
        // some of these, so either answer is right.
        const bool pieces = one && head.what != kPlain && Any(from, [&](const Page& page) {
            return page.map != head.map || page.what != head.what;
        });
        const std::uint32_t old_count = (call.b & 0xe00) == 0 ? 0 : from.count;
        const Area& area = AreaOf(from.first);
        std::uint32_t new_count = (call.c & 1) != 0 ? 1 + (call.c >> 1) % 24 : from.count;
        new_count = std::min(new_count, area.first + area.count - from.first);
        Span to = Pick(call.c >> 6, 1);
        to.count = new_count;
        to.first = std::min(to.first, AreaOf(to.first).first + AreaOf(to.first).count - new_count);
        if (fixed && AnyGone(to)) {
            return "";
        }
        Tell("    mremap(" + Hex(At(from.first)) + ", " + std::to_string(old_count) + " pages, " +
             std::to_string(new_count) + " pages, flags " + std::to_string(flags) +
             (fixed ? ", " + Hex(At(to.first)) : "") + ")");
        const auto result = world_.memory.Remap(At(from.first), old_count == 0 ? 0 : Bytes(old_count, call.d >> 8),
                                                new_count * kPage, static_cast<int>(flags), At(to.first));
        Tell(result.address != 0 ? " = " + Hex(result.address) : " = " + std::to_string(result.error));
        const auto expect = [&](int error) -> std::string {
            return result.address == 0 && result.error == -error
                       ? ""
                       : "mremap gave " + Hex(result.address) + ", error " + std::to_string(result.error) +
                             ", not error " + std::to_string(-error);
        };
        const std::uint32_t old_end = At(from.first) + old_count * kPage;
        const std::uint32_t new_end = At(to.first) + new_count * kPage;
        if (flags > 3 || flags == kFixedTo || (fixed && old_end > At(to.first) && new_end > At(from.first))) {
            return expect(EINVAL);
        }
        if (!Live(head) || (old_count != 0 && !one)) {
            return expect(EFAULT);
        }
        if (old_count == 0 && head.what != kFile) {
            return expect(EINVAL);
        }
        if (result.address == 0 && result.error == -EFAULT && pieces && old_count != 0) {
            return "";
        }
        const bool split = pieces && old_count != 0;
        if (!fixed && old_count != 0 && new_count <= old_count) {
            if (result.address != At(from.first)) {
                return "mremap to fewer pages did not stay in place";
            }
            Free({from.first + new_count, old_count - new_count});
            return CheckGivenBack();
        }
        if (new_count > old_count && head.what == kCopy) {
            return split && result.error == -EFAULT ? "" : expect(ENOMEM);  // the file is no longer at hand
        }

        const Span grown{from.first + old_count, new_count - std::min(old_count, new_count)};
        const bool into_the_containers = At(from.first) + old_count * kPage <= kLowEnd &&
                                         At(from.first) + new_count * kPage > kLowEnd;
        const bool in_place = !fixed && head.what == kPlain && AllFree(grown) && !into_the_containers &&
                              !Beside(grown, true, true, [](const Page& page) { return page.what == kFile; });
        const Span moved{from.first, std::min(old_count, new_count)};
        if (fixed && new_count < old_count) {
            // The tail goes first, and stays gone when the move fails.
            Free({from.first + new_count, old_count - new_count});
        }
        if (result.address == 0) {
            bool must = in_place;
            if ((flags & kMayMove) != 0 && !split) {
                const bool aligned = head.what != kFile || host_ == 1 ||
                                     (OnHostPage(from.first) && (!fixed || (OnHostPage(to.first) && TailFree(to))));
                must = must || (aligned && (fixed ? !AnyForeign(to) : Room(new_count)));
            }
            return result.error == -ENOMEM && !must ? ""
                                                    : "mremap failed with " + std::to_string(result.error) +
                                                          ", but there is room";
        }
        if (in_place != (result.address == At(from.first))) {
            return in_place ? "mremap moved a range that had room to grow" : "mremap grew over what is there";
        }
        if (in_place) {
            for (std::uint32_t i = grown.first; i < grown.End(); ++i) {
                pages_[i] = Page{};
                pages_[i].what = kPlain;
                pages_[i].prot = head.prot;
                pages_[i].map = head.map;
                pages_[i].may_have_run = Any(moved, [](const Page& page) { return page.may_have_run; });
                pages_[i].ran = (head.prot & 4) != 0;
            }
            return "";
        }
        if ((flags & kMayMove) == 0) {
            return "mremap moved a range that may not move";
        }
        if (fixed ? result.address != At(to.first) || AnyForeign(to) : result.address < kWindow) {
            return "mremap moved to the wrong place";
        }
        if (!fixed) {
            to.first = (result.address - kWindow) / kPage;
            if (result.address % (host_ * kPage) != 0 || to.End() > kAreas[0].count || !AllFree(to)) {
                return "mremap moved onto something else";
            }
        }
        std::vector<Page> carried(pages_.begin() + from.first, pages_.begin() + moved.End());
        Free(to);
        if (fixed) {
            Unshare(to);
        }
        const bool may_have_run = Any(moved, [](const Page& page) { return page.may_have_run; }) || head.may_have_run;
        Free(moved);
        for (std::uint32_t i = 0; i < new_count; ++i) {
            Page& page = pages_[to.first + i];
            if (i < carried.size()) {
                page = carried[i];
            } else {
                page = head;
                page.byte = 0;
                page.file_page = head.file_page + i;
            }
            page.may_have_run = may_have_run;
            page.ran = (head.prot & 4) != 0;
        }
        return CheckGivenBack();
    }

    std::string Break(const Call& call) {
        const Area& area = kAreas[2];
        const std::uint32_t size = area.count * kPage;
        std::uint32_t wanted = call.a % 16 == 0 ? 0 : kBrk - kPage + call.b % (size + 2 * kPage);
        wanted = (call.a & 0x100) != 0 ? wanted / kPage * kPage : wanted;
        const std::uint32_t now = (brk_ + kPage - 1) / kPage;  // pages of the heap
        const bool valid = wanted >= kBrk && wanted <= kBrk + size;
        const std::uint32_t then = valid ? (wanted - kBrk + kPage - 1) / kPage : now;
        const Span more{area.first + now, then > now ? then - now : 0};
        const Span less{area.first + then, then < now ? now - then : 0};
        if (!rules_.brk && (AnyLive(more) || Any(less, [](const Page& page) { return page.prot == 0; }))) {
            return "";
        }
        Tell("    brk(" + Hex(wanted) + ")");
        const std::uint32_t got = world_.memory.Break(wanted);
        Tell(" = " + Hex(got));
        // Linux keeps a page between the heap and the next mapping; either
        // answer is right there.
        const bool close = more.count != 0 && more.End() < area.first + area.count && Live(pages_[more.End()]);
        if (!valid || AnyLive(more) || (close && got != wanted)) {
            return got == kBrk + brk_ ? "" : "brk moved to " + Hex(got) + " over what is there";
        }
        if (got != wanted) {
            return "brk did not move";
        }
        brk_ = wanted - kBrk;
        for (std::uint32_t i = more.first; i < more.End(); ++i) {
            pages_[i] = Page{};
            pages_[i].what = kHeap;
        }
        for (std::uint32_t i = less.first; i < less.End(); ++i) {
            pages_[i] = Page{};
            pages_[i].what = rules_.brk ? kFree : kGone;
        }
        return "";
    }

    // After every call: what is mapped, and every byte of it.
    std::string CheckPages() {
        for (std::uint32_t i = 0; i < kAll; ++i) {
            const Page& page = pages_[i];
            if (page.what == kGone) {
                continue;
            }
            if (world_.arena.IsMapped(At(i), kPage) != Open(page)) {
                return "page " + Hex(At(i)) + (Open(page) ? " is not open, but must be" : " is open, but must not be");
            }
            if (Touchable(page)) {
                const unsigned char* const at = world_.At(At(i));
                const std::uint32_t length = Length(page);
                const unsigned char byte = Byte(page);
                if (at[0] != byte || std::memcmp(at, at + 1, length - 1) != 0 ||
                    (length != kPage && !AllAre(at + length, kPage - length, 0))) {
                    return "page " + Hex(At(i)) + " holds " + std::to_string(at[0]) + ", not " + std::to_string(byte) +
                           " in every byte";
                }
            }
        }
        for (std::uint32_t page = 0; page < kFilePages; ++page) {
            const unsigned char* const at = view_ + page * kPage;
            const std::uint32_t length = page == kFilePages - 1 ? kFileTail : kPage;
            if (at[0] != file_[page] || std::memcmp(at, at + 1, length - 1) != 0) {
                return "page " + std::to_string(page) + " of the file holds " + std::to_string(at[0]) + ", not " +
                       std::to_string(file_[page]) + ": a write that was not to the file reached it";
            }
        }
        return "";
    }

    // Host pages the guest maps in, without a guest page, hold no memory;
    // one the container had is its own business (the arena keeps the memory).
    std::string CheckGivenBack() {
        for (const Area& area : {kAreas[0], kAreas[3]}) {
            std::uint32_t run = 0;
            for (std::uint32_t first = 0; first <= area.count; first += host_) {
                const auto held = held_.begin() + area.first + first;
                if (first < area.count && AllFree({area.first + first, host_}) &&
                    std::find(held, held + host_, true) == held + host_) {
                    ++run;
                    continue;
                }
                const std::uint32_t start = area.first + first - run * host_;
                if (run != 0 && !NoneResident(world_.At(At(start)), std::size_t{run} * host_ * kPage, 10)) {
                    return "freed memory at " + Hex(At(start)) + " did not go back to the kernel";
                }
                run = 0;
            }
        }
        return "";
    }

    // The kernel's side: an open page can be read, a host page without one
    // faults; and the arena's list of ranges says the same as its pages.
    std::string CheckKernel() {
        std::string broke = CheckGivenBack();
        std::vector<bool> listed(kAll);
        for (const auto& [start, length] : world_.arena.MappedRanges()) {
            for (std::uint32_t i = 0; i < kAll; ++i) {
                listed[i] = listed[i] || (At(i) >= start && At(i) < start + length);
            }
        }
        for (std::uint32_t i = 0; broke.empty() && i < kAll; ++i) {
            const Page& page = pages_[i];
            if (page.what == kGone || Beside({i, 1}, true, true, [](const Page& other) { return other.what == kGone; })) {
                continue;
            }
            const bool open = !NoFileHere(i) && (Open(page) || Beside({i, 1}, true, true, Open));
            if (Faults(world_.At(At(i))) == open) {
                broke = "page " + Hex(At(i)) + (open ? " faults" : " does not fault");
            } else if (listed[i] != Open(page)) {
                broke = "MappedRanges is wrong about page " + Hex(At(i));
            }
        }
        return broke;
    }

    // /proc/self/maps as the guest reads it: one line for each page, with its
    // protection, its sharing and its place in the file, the name where the
    // kernel puts it.
    std::string CheckMaps() {
        static const std::size_t column = [] {
            std::size_t at = 0;
            if (std::FILE* const maps = std::fopen("/proc/self/maps", "re"); maps != nullptr) {
                char line[1024];
                while (at == 0 && std::fgets(line, sizeof(line), maps) != nullptr) {
                    const char* const slash = std::strchr(line, '/');
                    at = slash != nullptr ? static_cast<std::size_t>(slash - line) : 0;
                }
                std::fclose(maps);
            }
            return at;
        }();
        std::vector<int> seen(kAll);
        const std::string text = world_.memory.MapsText();
        for (std::size_t at = 0; at < text.size();) {
            const std::size_t end = text.find('\n', at);
            const std::string line = text.substr(at, end - at);
            at = end + 1;
            unsigned start = 0;
            unsigned stop = 0;
            char mode[5] = {};
            unsigned long long offset = 0;
            if (std::sscanf(line.c_str(), "%x-%x %4s %llx", &start, &stop, mode, &offset) != 4 || start >= stop) {
                return "maps has the line '" + line + "'";
            }
            const std::size_t slash = line.find('/');
            for (std::uint32_t i = 0; i < kAll; ++i) {
                if (At(i) < start || At(i) >= stop) {
                    continue;
                }
                const Page& page = pages_[i];
                ++seen[i];
                if (page.what == kGone) {
                    continue;
                }
                const bool of_file = page.what == kCopy || page.what == kFile;
                const std::string want = std::string((page.prot & 1) != 0 ? "r" : "-") +
                                         ((page.prot & 2) != 0 ? "w" : "-") + ((page.prot & 4) != 0 ? "x" : "-") +
                                         (page.what == kFile ? "s" : "p");
                const bool container = page.what == kOwn || page.what == kHeap;
                const std::string place = container ? (page.prot != 0 ? "rw-p" : "---p") : want;
                if (page.what == kFree || place != mode || (slash != std::string::npos) != of_file ||
                    (of_file && (slash != column || offset + At(i) - start != std::uint64_t{page.file_page} * kPage))) {
                    return "maps says '" + line + "' of page " + Hex(At(i)) + ", not " + place +
                           (of_file ? " file page " + std::to_string(page.file_page) : "");
                }
            }
        }
        for (std::uint32_t i = 0; i < kAll; ++i) {
            if (pages_[i].what != kGone && seen[i] != (pages_[i].what != kFree ? 1 : 0)) {
                return "maps names page " + Hex(At(i)) + " " + std::to_string(seen[i]) + " times";
            }
        }
        return "";
    }

    const std::uint32_t host_;  // guest pages of a host page
    const Rules rules_;
    const int fd_;
    unsigned char* const view_;  // the file, as another process sees it
    std::string* const story_;
    World world_;
    std::vector<Page> pages_;
    std::vector<unsigned char> file_;  // the byte each page of the file is full of
    std::vector<Span> kept_;
    std::vector<bool> held_ = std::vector<bool>(kAll);  // pages the container ever mapped
    std::uint32_t brk_ = 0;  // the break, from kBrk
    int maps_ = 0;
    unsigned char next_ = 0;
};

// A fault, or the runtime ending the guest, inside a replayed list is what
// broke, not the end of the test.
sigjmp_buf g_jump;
volatile std::sig_atomic_t g_replaying = 0;

void OnFault(int signal) {
    if (g_replaying != 0) {
        siglongjmp(g_jump, signal);
    }
    std::signal(signal, SIG_DFL);
}

std::string g_broke;

std::string Replay(std::uint64_t host, const Rules& rules, const std::vector<Call>& calls, std::string* story) {
    static const int file = TemporaryFile(kFileSize, 0);
    static auto* const view = static_cast<unsigned char*>(
        __real_mmap(nullptr, kFilePages * kPage, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
    Pages* const pages = new Pages(host, rules, file, view, story);
    g_broke.clear();
    g_replaying = 1;
    if (const int code = sigsetjmp(g_jump, 1); code == 0) {
        g_broke = pages->Run(calls);
        g_replaying = 0;
        delete pages;
    } else {
        // Its lock may be held, so the world is left as it is.
        g_replaying = 0;
        g_base = 0;
        g_broke = code < 1000 ? "a page that must be open faults (signal " + std::to_string(code) + ")"
                              : "the runtime ended the guest with exit code " + std::to_string(code - 1000);
    }
    return g_broke;
}

std::string RandomCalls(prop::Random& random, std::uint64_t host, const Rules& rules) {
    // What a list has more of when a rule is asked for on its own.
    std::vector<int> kinds = {kMap, kMap, kMap, kMap, kMapFile, kMapFile, kMapFile, kMapFile, kUnmap, kUnmap, kUnmap,
                              kProtect, kProtect, kProtect, kAdvise, kAdvise, kRemap, kRemap, kRemap, kBreak, kBreak,
                              kWrite, kWrite, kWrite, kFileWrite, kStray, kStray, kContainer, kContainer, kSync, kKeep,
                              kWrongFile, kHeldCode, kMapsText};
    if (rules.brk) {
        kinds.insert(kinds.end(), {kBreak, kBreak, kBreak, kBreak, kBreak, kBreak});
    }
    if (rules.failed) {
        kinds.insert(kinds.end(), {kWrongFile, kWrongFile, kWrongFile});
    }
    const std::uint32_t length = 20 + random.Below(60);
    std::vector<Call> calls;
    for (std::uint32_t i = 0; i < length; ++i) {
        Call call{};
        call.kind = random.Pick(kinds);
        call.a = static_cast<std::uint32_t>(random.Next());
        call.b = static_cast<std::uint32_t>(random.Next());
        call.c = static_cast<std::uint32_t>(random.Next());
        call.d = static_cast<std::uint32_t>(random.Next());
        calls.push_back(call);
    }
    if (Replay(host, rules, calls, nullptr).empty()) {
        return "";
    }
    calls = prop::Shrink(calls, [&](const std::vector<Call>& fewer) { return !Replay(host, rules, fewer, nullptr).empty(); });
    std::string story;
    const std::string broke = Replay(host, rules, calls, &story);
    return broke + "\n" + story + "   <- here\n";
}

void RandomLists(std::uint64_t host, int cases) {
    const std::string size = host == kPage ? "4 KiB host pages" : "16 KiB host pages";
    const auto check = [&](const std::string& name, int count, const Rules& rules) {
        prop::Check((name + ", " + size).c_str(), static_cast<std::uint64_t>(count),
                    [&](prop::Random& random) { return RandomCalls(random, host, rules); });
    };
    check("memory calls against a page table", cases, Rules{});
    Rules brk;
    brk.brk = true;
    check("brk takes no page of another mapping and gives open pages", cases / 4, brk);
    Rules hint;
    hint.hint = true;
    check("shared memory at a wished address is shared, and there", cases / 4, hint);
    Rules failed;
    failed.failed = true;
    check("an mmap that fails changes nothing", cases / 4, failed);
}

// A 32-bit process on an arm64 kernel never owns the last page of its address
// space: whatever ends there is refused, whatever ends before it is not.
std::string TopPages(prop::Random& random, std::uint64_t host) {
    static World* worlds[2] = {};
    World*& world = worlds[host == kPage ? 0 : 1];
    if (world == nullptr) {
        world = new World(host, kWindowEnd, kBrkEnd, armbat::GuestArena::kDefaultSize);
    }
    g_base = reinterpret_cast<std::uintptr_t>(world->arena.Base());
    g_size = static_cast<std::uintptr_t>(world->arena.Size());
    g_host = host;
    const std::uint32_t count = 1 + random.Below(8);
    const std::uint32_t at = 0u - (1 + random.Below(10)) * kPage;
    const std::uint32_t how = random.Below(3);
    const bool fits = std::uint64_t{at} + count * kPage <= 0xfffff000ull;
    std::uint32_t got = 0;
    int error = 0;
    if (how < 2) {
        got = world->Map(at, count * kPage, kPrivate | kAnonymous | (how == 0 ? kFixed : 0x100000));
        error = world->error;
    } else {
        const std::uint32_t from = world->Map(0, count * kPage);
        const auto moved = world->memory.Remap(from, count * kPage, count * kPage, 3, at);
        got = moved.address;
        error = moved.error;
        (void)world->memory.Unmap(from, count * kPage);
    }
    const bool right = fits ? got == at && world->arena.IsMapped(at, count * kPage)
                            : got == 0 && error == (how == 2 ? -EINVAL : -ENOMEM) && !world->arena.IsMapped(0xfffff000u);
    (void)world->memory.Unmap(at, count * kPage);
    g_base = 0;
    return right ? "" : Hex(at) + ", " + std::to_string(count) + " pages, " +
                            (how == 0 ? "MAP_FIXED" : how == 1 ? "MAP_FIXED_NOREPLACE" : "mremap") + " gave " +
                            Hex(got) + ", error " + std::to_string(error);
}

// Four threads, each with its own guest page of one host page: nobody's
// unmap may close the page under another's access.
void Neighbours(std::uint64_t host) {
    World w(host);
    const std::uint32_t base = kWindow + 0x300000;
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (std::uint32_t slot = 0; slot < 4; ++slot) {
        threads.emplace_back([&, slot] {
            const std::uint32_t at = base + slot * kPage;
            for (int i = 0; i < 20000; ++i) {
                if (!w.arena.Map(at, kPage)) {
                    bad.fetch_add(1);
                    return;
                }
                auto* const cell = reinterpret_cast<volatile unsigned char*>(w.At(at));
                cell[0] = static_cast<unsigned char>(i);
                cell[kPage - 1] = static_cast<unsigned char>(i);
                if (cell[0] != static_cast<unsigned char>(i) || !w.arena.Unmap(at, kPage)) {
                    bad.fetch_add(1);
                    return;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(bad.load() == 0);
    CHECK(Faults(w.At(base)));
}

// The signal a read or a write of the byte raises, 0 for none.
int Touch(unsigned char* address, bool write = false) {
    volatile int raised = 0;
    g_replaying = 1;
    if (const int code = sigsetjmp(g_jump, 1); code == 0) {
        volatile unsigned char* const cell = address;
        if (write) {
            *cell = *cell;
        } else {
            (void)*cell;
        }
    } else {
        raised = code;
    }
    g_replaying = 0;
    return raised;
}

bool Truncated(int fd, std::uint32_t size) { return ::ftruncate(fd, static_cast<off_t>(size)) == 0; }

bool Written(int fd, unsigned char byte, std::uint32_t size, std::uint32_t offset) {
    const std::vector<unsigned char> bytes(size, byte);
    return ::pwrite(fd, bytes.data(), size, static_cast<off_t>(offset)) == static_cast<ssize_t>(size);
}

// A shared view longer than its file is the file all the same. LMDB opens its
// database so: 32 MB over a new file of 8 KiB, which then grows by pwrite and is
// read back through the view (The Blockheads lost every saved world to a copy).
void GrowingFiles(std::uint64_t host) {
    World w(host, 0x02000000);
    constexpr std::uint32_t kStep = 16 * 1024;  // a host page of either size
    constexpr std::uint32_t kView = 64 * kStep;

    {  // LMDB: read-only for the guest, written with pwrite.
        const int file = TemporaryFile(2 * kPage, 0x21);
        const std::uint32_t view = w.Map(0, kView, kShared, file, 0, 1);
        CHECK(view != 0);
        CHECK(AllAre(w.At(view), 2 * kPage, 0x21));
        CHECK(Written(file, 0x22, kPage, 0) && AllAre(w.At(view), kPage, 0x22));
        CHECK(Touch(w.At(view + kStep)) == SIGBUS);
        CHECK(Touch(w.At(view + kView - 1)) == SIGBUS);
        // The file grows by a write, over the end and then far away from it.
        CHECK(Written(file, 0x23, 3 * kStep, 2 * kPage));
        CHECK(AllAre(w.At(view + 2 * kPage), 3 * kStep, 0x23));
        CHECK(Touch(w.At(view + 8 * kStep)) == SIGBUS);
        CHECK(Written(file, 0x24, kPage, 20 * kStep));
        CHECK(AllAre(w.At(view + 20 * kStep), kPage, 0x24) && AllAre(w.At(view + 8 * kStep), kStep, 0));
        CHECK(w.memory.Unmap(view, kView));
        CHECK(Touch(w.At(view)) == SIGSEGV);
        ::close(file);
    }

    {  // Written through one view: the file and a second view have it.
        const int file = TemporaryFile(kStep, 0x31);
        const std::uint32_t a = w.Map(0, kView, kShared, file);
        const std::uint32_t b = w.Map(0, 2 * kView, kShared, file);
        CHECK(a != 0 && b != 0);
        w.At(a)[100] = 0x32;
        CHECK(FileByte(file, 100) == 0x32 && w.At(b)[100] == 0x32);
        CHECK(Touch(w.At(a + 4 * kStep), true) == SIGBUS);
        CHECK(FileByte(file, 4 * kStep) == -1);
        // The file grows under both, by ftruncate: zeroes, then what is written.
        CHECK(Truncated(file, 5 * kStep));
        CHECK(AllAre(w.At(a + kStep), 4 * kStep, 0) && AllAre(w.At(b + kStep), 4 * kStep, 0));
        w.At(a)[5 * kStep - 1] = 0x33;
        CHECK(FileByte(file, 5 * kStep - 1) == 0x33 && w.At(b)[5 * kStep - 1] == 0x33);
        CHECK(Touch(w.At(b + 5 * kStep)) == SIGBUS);

        // msync takes the whole view, the part without a file too.
        CHECK(w.memory.Sync(a, kView, 4) == 0);

        // mprotect: closed, opened again, and still the file.
        CHECK(w.memory.Protect(a, kView, 0) == 0);
        CHECK(Touch(w.At(a)) == SIGSEGV && Touch(w.At(a + 6 * kStep)) == SIGSEGV);
        CHECK(w.memory.Protect(a, kView, 3) == 0);
        w.At(a)[7] = 0x34;
        CHECK(FileByte(file, 7) == 0x34 && Touch(w.At(a + 6 * kStep)) == SIGBUS);

        // munmap of a middle part, the end of the file in it; both sides stay.
        CHECK(w.memory.Unmap(a + 4 * kStep, 2 * kStep));
        CHECK(Touch(w.At(a + 4 * kStep)) == SIGSEGV && Touch(w.At(a + 6 * kStep - 1)) == SIGSEGV);
        w.At(a)[4 * kStep - 1] = 0x35;
        CHECK(FileByte(file, 4 * kStep - 1) == 0x35);
        CHECK(Truncated(file, 8 * kStep));
        w.At(a)[7 * kStep] = 0x36;
        CHECK(FileByte(file, 7 * kStep) == 0x36);
        // What is mapped there next is not the file.
        const std::uint32_t hole = w.Map(a + 4 * kStep, 2 * kStep, kPrivate | kAnonymous | kFixed);
        CHECK(hole == a + 4 * kStep && AllAre(w.At(hole), 2 * kStep, 0));
        std::memset(w.At(hole), 0x37, 2 * kStep);
        CHECK(FileByte(file, 4 * kStep) == 0 && FileByte(file, 5 * kStep) == 0);

        // mremap: moved and longer than the file, then the file grows there.
        const auto moved = w.memory.Remap(b, 2 * kView, 3 * kView, 1, 0);
        CHECK(moved.error == 0 && moved.address != 0);
        CHECK(w.At(moved.address)[7 * kStep] == 0x36 && Touch(w.At(moved.address + 2 * kView)) == SIGBUS);
        CHECK(Touch(w.At(b)) == SIGSEGV || moved.address == b);
        CHECK(Truncated(file, 2 * kView + kStep));
        w.At(moved.address)[2 * kView] = 0x38;
        CHECK(FileByte(file, 2 * kView) == 0x38);

        // The file shrinks under the views.
        CHECK(Truncated(file, kStep));
        CHECK(w.At(a)[100] == 0x32 && Touch(w.At(a + 2 * kStep)) == SIGBUS);
        ::close(file);
        CHECK(w.At(a)[100] == 0x32);
    }

    {  // An empty file that is given its size later.
        const int file = TemporaryFile(0, 0);
        const std::uint32_t view = w.Map(0, 4 * kStep, kShared, file);
        CHECK(view != 0);
        CHECK(Touch(w.At(view)) == SIGBUS);
        CHECK(Truncated(file, 2 * kStep));
        CHECK(Touch(w.At(view)) == 0);
        w.At(view)[kStep] = 0x41;
        CHECK(FileByte(file, kStep) == 0x41);
        CHECK(Touch(w.At(view + 2 * kStep)) == SIGBUS);
        ::close(file);
    }

    {  // A view that starts past the end, and one of a file that ends in a page.
        const int file = TemporaryFile(kStep + 100, 0x51);
        const std::uint32_t far = w.Map(0, 2 * kStep, kShared, file, 6 * kStep);
        CHECK(far != 0);
        CHECK(Touch(w.At(far)) == SIGBUS);
        const std::uint32_t view = w.Map(0, 4 * kStep, kShared, file);
        CHECK(AllAre(w.At(view), kStep + 100, 0x51) && AllAre(w.At(view + kStep + 100), kPage - 100, 0));
        CHECK(Written(file, 0x52, 200, 6 * kStep + 50));
        CHECK(w.At(far)[49] == 0 && AllAre(w.At(far + 50), 200, 0x52) && w.At(far)[250] == 0);
        CHECK(w.At(view)[kStep + 100] == 0);
        ::close(file);
    }

    {  // The offset is a guest page and no 16 KiB host page.
        const int file = TemporaryFile(3 * kPage, 0x61);
        const std::uint32_t view = w.Map(0, kView, kShared, file, kPage);
        CHECK(view != 0);
        CHECK(AllAre(w.At(view), 2 * kPage, 0x61));
        w.At(view)[5] = 0x62;
        if (host == kPage) {
            CHECK(FileByte(file, kPage + 5) == 0x62);
            CHECK(Touch(w.At(view + 2 * kPage)) == SIGBUS);
            CHECK(Truncated(file, 9 * kPage));
            w.At(view)[7 * kPage] = 0x63;
            CHECK(FileByte(file, 8 * kPage) == 0x63);
        } else {
            // Still a copy, which has no end to touch and writes nothing back.
            CHECK(FileByte(file, kPage + 5) == 0x61);
            CHECK(Touch(w.At(view + 2 * kPage), true) == 0);
        }
        ::close(file);
    }

    {  // Something new in a part of a 16 KiB host page of the view, past the end.
        const int file = TemporaryFile(kStep, 0x71);
        const std::uint32_t view = w.Map(0, 4 * kStep, kShared, file);
        const std::uint32_t page = view + 2 * kStep + kPage;
        CHECK(w.Map(page, kPage, kPrivate | kAnonymous | kFixed) == page);
        CHECK(AllAre(w.At(page), kPage, 0));
        w.At(page)[0] = 0x72;
        // The rest of that host page is a copy, of nothing, where it had to be.
        CHECK(Touch(w.At(page + kPage)) == (host == kPage ? SIGBUS : 0));
        w.At(view)[3] = 0x73;
        CHECK(FileByte(file, 3) == 0x73 && FileByte(file, kStep) == -1);
        ::close(file);
    }

    {  // Pages that were a view past the end are plain memory afterwards.
        const int file = TemporaryFile(kPage, 0x11);
        const std::uint32_t view = w.Map(0, 8 * kStep, kShared, file);
        CHECK(Touch(w.At(view + 4 * kStep)) == SIGBUS);
        CHECK(w.memory.Unmap(view, 8 * kStep));
        const std::uint32_t plain = w.Map(view, 8 * kStep);
        CHECK(plain == view && AllAre(w.At(plain), 8 * kStep, 0));
        std::memset(w.At(plain), 0x12, 8 * kStep);
        CHECK(FileByte(file, 0) == 0x11 && FileByte(file, kPage) == -1);
        ::close(file);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 4000;
    std::signal(SIGSEGV, OnFault);
    std::signal(SIGBUS, OnFault);
    // A line for each view that is a copy, thousands of them.
    armbat::LogSetLevels(armbat::LogLevel::Error, armbat::LogLevel::Error);
    const auto real = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    for (const std::uint64_t host : {std::uint64_t{4096}, std::uint64_t{16384}}) {
        if (host % real != 0) {
            std::printf("host page %llu: not on this kernel (its page is %llu)\n",
                        static_cast<unsigned long long>(host), static_cast<unsigned long long>(real));
            continue;
        }
        const int before = g_failures;
        const std::uint64_t checks = g_checks;
        const int broken = prop::g_failures;
        RandomLists(host, rounds / 10);
        prop::Check(host == kPage ? "nothing is mapped at the last page, 4 KiB host pages"
                                  : "nothing is mapped at the last page, 16 KiB host pages",
                    200, [&](prop::Random& random) { return TopPages(random, host); });
        SmallPages(host);
        LowHints(host);
        SharedFiles(host);
        GrowingFiles(host);
        GivenBack(host);
        Together(host, rounds / 16);
        Neighbours(host);
        std::printf("host page %llu: %s, %llu checks\n", static_cast<unsigned long long>(host),
                    g_failures == before && prop::g_failures == broken ? "ok" : "FAILED",
                    static_cast<unsigned long long>(g_checks - checks));
    }
    return g_failures == 0 ? prop::Finish() : 1;
}

// The runtime ends the guest with _exit when it cannot keep a file safe.
extern "C" void _exit(int code) {
    if (g_replaying != 0) {
        siglongjmp(g_jump, 1000 + code);
    }
    for (;;) {
        ::syscall(SYS_exit_group, code);
    }
}

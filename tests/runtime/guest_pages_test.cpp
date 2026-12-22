// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-guest-pages [rounds]`
//
// The guest's 4 KiB pages on 4 KiB and on 16 KiB host pages: GuestArena and
// GuestMemory (mmap, munmap, mprotect, madvise, mremap, msync, brk).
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
#include <unistd.h>

#include <atomic>
#include <cerrno>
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

#include "armbat/guest_arena.h"
#include "armbat/guest_memory.h"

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
std::uintptr_t g_host = 4096;

int g_failures = 0;
std::uint64_t g_checks = 0;

bool InArena(const void* address) {
    const auto at = reinterpret_cast<std::uintptr_t>(address);
    return g_base != 0 && at >= g_base && at < g_base + kArenaSize;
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
bool NoneResident(void* address, std::size_t length) {
    std::size_t count = 0;
    for (int look = 0; look < 100; ++look) {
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
    explicit World(std::uint64_t host)
        : arena(kArenaSize, host), memory(arena, kWindow, kWindowEnd, kBrk, kBrkEnd) {
        g_base = reinterpret_cast<std::uintptr_t>(arena.Base());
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

// Random calls against a page table kept beside them. A shared view is written
// only to see that it is the file, and put back: the file must never change.
void Model(std::uint64_t host, int rounds, unsigned seed) {
    World w(host);
    constexpr std::uint32_t kFilePages = 48;
    const int file = TemporaryFile(kFilePages * kPage, 0x99);
    constexpr std::uint32_t kPages = (kWindowEnd - kWindow) / kPage;
    struct Page {
        bool mapped = false;
        bool file = false;
        bool open = true;
        unsigned char byte = 0;
    };
    std::vector<Page> model(kPages);
    std::mt19937 random(seed);
    const auto pick = [&](std::uint32_t below) { return static_cast<std::uint32_t>(random() % below); };
    unsigned char next = 1;
    for (int round = 0; round < rounds && g_failures < 20; ++round) {
        // Mostly small, now and then many host pages at once.
        const std::uint32_t count = pick(4) != 0 ? 1 + pick(12) : 16 + pick(32);
        const std::uint32_t first = pick(kPages - count + 1);
        const std::uint32_t at = kWindow + first * kPage;
        const auto fill = [&](std::uint32_t address) {
            next = static_cast<unsigned char>(next == 0x98 ? 1 : next + 1);
            bool fresh = true;
            for (std::uint32_t i = 0; i < count; ++i) {
                const unsigned char* const page = w.At(address + i * kPage);
                fresh = fresh && page[0] == 0 && page[kPage - 1] == 0;
            }
            CHECK(fresh);
            std::memset(w.At(address), next, count * kPage);
            for (std::uint32_t i = 0; i < count; ++i) {
                model[(address - kWindow) / kPage + i] = Page{true, false, true, next};
            }
        };
        // Maps without an address fill the window in the end; then it starts over.
        const auto full = [&] {
            std::uint32_t used = 0;
            for (const Page& page : model) {
                used += page.mapped ? 1 : 0;
            }
            CHECK(used > kPages / 4);
            CHECK(w.memory.Unmap(kWindow, kWindowEnd - kWindow));
            model.assign(kPages, Page{});
        };
        switch (pick(7)) {
        case 0:
        case 1: {
            const std::uint32_t got = w.Map(pick(2) != 0 ? at : 0, count * kPage);
            if (got == 0) {
                full();
                break;
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                CHECK(!model[(got - kWindow) / kPage + i].mapped);
            }
            fill(got);
            break;
        }
        case 2: {
            const std::uint32_t got = w.Map(at, count * kPage, kPrivate | kAnonymous | kFixed);
            CHECK(got == at);
            fill(at);
            break;
        }
        case 3: {
            const std::uint32_t offset = pick(kFilePages - count + 1);
            const int flags = kShared | (pick(2) != 0 ? kFixed : 0);
            const std::uint32_t got = w.Map((flags & kFixed) != 0 ? at : 0, count * kPage, flags, file, offset * kPage);
            if (got == 0) {
                full();
                break;
            }
            if (host == kPage || (flags & kFixed) == 0) {
                // Never a copy here, whatever its neighbours are.
                w.At(got)[0] = 0x98;
                CHECK(FileByte(file, offset * kPage) == 0x98 || offset % (host / kPage) != 0);
                w.At(got)[0] = 0x99;
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                model[(got - kWindow) / kPage + i] = Page{true, true, true, 0x99};
            }
            break;
        }
        case 4:
            CHECK(w.memory.Unmap(at, count * kPage));
            for (std::uint32_t i = 0; i < count; ++i) {
                model[first + i] = Page{};
            }
            break;
        case 5: {
            const int prot = pick(2) != 0 ? 3 : 0;
            bool whole = true;
            for (std::uint32_t i = 0; i < count; ++i) {
                whole = whole && model[first + i].mapped;
            }
            CHECK((w.memory.Protect(at, count * kPage, prot) == 0) == whole);
            for (std::uint32_t i = 0; whole && i < count; ++i) {
                model[first + i].open = prot != 0;
            }
            break;
        }
        case 6:
            (void)w.memory.Advise(at, count * kPage, 4);
            for (std::uint32_t i = 0; i < count; ++i) {
                if (model[first + i].mapped && !model[first + i].file) {
                    model[first + i].byte = 0;
                }
            }
            break;
        }
        for (std::uint32_t i = 0; i < 1024; ++i) {
            const std::uint32_t address = kWindow + i * kPage;
            const Page& page = model[i];
            const bool open = page.mapped && page.open;
            if (w.arena.IsMapped(address, kPage) != open) {
                CHECK(!"IsMapped differs from the model");
            } else if (open && (w.At(address)[0] != page.byte || w.At(address)[kPage - 1] != page.byte)) {
                CHECK(!"a page lost its bytes");
            }
        }
        if (round % 64 == 0) {
            for (std::uint32_t i = 0; i < kFilePages; ++i) {
                CHECK(FileByte(file, i * kPage) == 0x99 && FileByte(file, i * kPage + kPage - 1) == 0x99);
            }
            // Closed host pages fault, on either size.
            for (std::uint32_t i = 0; i < 1024; i += static_cast<std::uint32_t>(host / kPage)) {
                bool any = false;
                for (std::uint32_t j = 0; j < host / kPage; ++j) {
                    any = any || (model[i + j].mapped && model[i + j].open);
                }
                CHECK(Faults(w.At(kWindow + i * kPage)) == !any);
            }
        }
    }
    ::close(file);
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

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 4000;
    const auto real = static_cast<std::uint64_t>(::sysconf(_SC_PAGESIZE));
    for (const std::uint64_t host : {std::uint64_t{4096}, std::uint64_t{16384}}) {
        if (host % real != 0) {
            std::printf("host page %llu: not on this kernel (its page is %llu)\n",
                        static_cast<unsigned long long>(host), static_cast<unsigned long long>(real));
            continue;
        }
        const int before = g_failures;
        const std::uint64_t checks = g_checks;
        SmallPages(host);
        SharedFiles(host);
        GivenBack(host);
        Together(host, rounds / 8);
        for (unsigned seed = 1; seed <= 4; ++seed) {
            Model(host, rounds, seed);
        }
        Neighbours(host);
        std::printf("host page %llu: %s, %llu checks\n", static_cast<unsigned long long>(host),
                    g_failures == before ? "ok" : "FAILED", static_cast<unsigned long long>(g_checks - checks));
    }
    return g_failures == 0 ? 0 : 1;
}

// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Files as a 32-bit guest sees them: each call answers, moves and writes what
// the machine's own kernel does for a 32-bit program (kernel_guest.h).
#include "kernel_guest.h"

#include <dlfcn.h>
#include <sys/ioctl.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/uio.h>

#include <algorithm>
#include <climits>

using kernel_guest::Both;
using kernel_guest::g_story;
using kernel_guest::kAfter;
using kernel_guest::kAfterSize;
using kernel_guest::kData;
using kernel_guest::kDataSize;
using kernel_guest::kHole;
using kernel_guest::Text;

namespace {

// The most bytes one host read of a file gives, or 0 for no limit. Android's
// shared storage (FUSE) gives a big read in parts; a guest that asks once must
// still get it whole, as from the disk its program was written for.
std::size_t g_most = 0;

std::size_t Capped(int fd, std::size_t count) {
    struct stat status {};
    return g_most != 0 && ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) ? std::min(count, g_most) : count;
}

ssize_t CappedPieces(int fd, const iovec* pieces, int count, const off_t* offset) {
    std::vector<iovec> cut(pieces, pieces + count);
    std::size_t left = Capped(fd, SSIZE_MAX);
    for (iovec& piece : cut) {
        piece.iov_len = std::min(piece.iov_len, left);
        left -= piece.iov_len;
    }
    return offset != nullptr ? ::syscall(SYS_preadv, fd, cut.data(), count, *offset, 0L)
                             : ::syscall(SYS_readv, fd, cut.data(), count);
}

}  // namespace

// The container's own reads go through these.
extern "C" ssize_t read(int fd, void* out, std::size_t count) {
    return ::syscall(SYS_read, fd, out, Capped(fd, count));
}
extern "C" ssize_t pread(int fd, void* out, std::size_t count, off_t offset) {
    return ::syscall(SYS_pread64, fd, out, Capped(fd, count), offset);
}
extern "C" ssize_t pread64(int fd, void* out, std::size_t count, off_t offset) {
    return ::syscall(SYS_pread64, fd, out, Capped(fd, count), offset);
}
extern "C" ssize_t readv(int fd, const iovec* pieces, int count) {
    return CappedPieces(fd, pieces, count, nullptr);
}
extern "C" ssize_t preadv(int fd, const iovec* pieces, int count, off_t offset) {
    return CappedPieces(fd, pieces, count, &offset);
}
extern "C" ssize_t preadv64(int fd, const iovec* pieces, int count, off_t offset) {
    return CappedPieces(fd, pieces, count, &offset);
}

namespace {

std::string g_folder;

Both& Sides() {
    static Both both;
    return both;
}

std::string Contents(const std::string& path) {
    struct stat status {};
    if (::stat(path.c_str(), &status) != 0) {
        return "no file";
    }
    std::string text = Text("%lld bytes ", static_cast<long long>(status.st_size));
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    std::vector<char> bytes(0x40000);
    const ssize_t head = ::syscall(SYS_pread64, fd, bytes.data(), bytes.size(), 0L);
    text.append(bytes.data(), static_cast<std::size_t>(head));
    ::close(fd);
    return text;
}

// A place for `size` bytes: most often whole, else crossing the page that is
// not there or outside the memory.
std::uint32_t Place(prop::Random& random, std::uint32_t size) {
    const std::uint32_t kind = random.Below(20);
    const std::uint32_t near = random.Below(5000);
    const std::uint32_t room = kDataSize - std::min(size, kDataSize);
    if (kind == 0) {
        return 0;
    }
    if (kind == 1) {
        return kHole + near % 0x1000;
    }
    if (kind <= 5) {
        return kHole - near;
    }
    if (kind <= 7) {
        return kAfter + kAfterSize - near;
    }
    return kData + random.Below(room + 1);
}

std::uint32_t Size(prop::Random& random) {
    const std::uint32_t kind = random.Below(20);
    const std::uint32_t small = random.Below(64);
    const std::uint32_t medium = random.Below(9000);
    const std::uint32_t large = random.Below(70000);
    return kind == 0 ? random.Word() : kind == 1 ? 0 : kind < 8 ? small : kind < 17 ? medium : large;
}

std::int64_t Offset(prop::Random& random) {
    const std::uint32_t kind = random.Below(12);
    const std::int64_t near = random.Range(-10, 60000);
    const std::int64_t far = random.Range(-(1ll << 33), 1ll << 33);
    return kind == 0 ? far : near;
}

std::uint32_t Low(std::int64_t value) { return static_cast<std::uint32_t>(value); }
std::uint32_t High(std::int64_t value) { return static_cast<std::uint32_t>(static_cast<std::uint64_t>(value) >> 32); }

// A list of (address, length) pairs in guest memory.
std::uint32_t Pieces(prop::Random& random, std::uint32_t table, std::uint32_t* count, std::string* told) {
    const std::uint32_t kind = random.Below(40);
    *count = kind == 0 ? 0 : kind == 1 ? 1025 : kind == 2 ? 1024 : 1 + random.Below(6);
    for (std::uint32_t i = 0; i < *count; ++i) {
        const std::uint32_t length = *count > 6 ? random.Below(9) : Size(random) % 12000;
        // An empty piece may point anywhere: nothing is read through it.
        const std::uint32_t junk = random.Word();
        const std::uint32_t base = length == 0 ? junk : Place(random, length);
        Sides().Word(table + i * 8, base);
        Sides().Word(table + i * 8 + 4, length);
        if (i < 8) {
            *told += Text(" [%#x %u]", base, length);
        }
    }
    return table;
}

// One file for the guest and one for the kernel's own 32-bit programs, with the
// same bytes: a run of calls gives the same answers, memory, offset and bytes.
std::string ReadsAndWrites(prop::Random& random) {
    Both& both = Sides();
    static const std::string ours = g_folder + "/ours";
    static const std::string theirs = g_folder + "/theirs";
    both.Fill(random);
    // The names and tables lie in the last page, which no buffer aims at.
    const std::uint32_t name = kAfter;
    const std::uint32_t table = kAfter + 0x100;
    const std::uint32_t moved = kAfter + 0x80;
    std::memcpy(both.guest.At(name), ours.c_str(), ours.size() + 1);
    std::memcpy(both.host.At(name), theirs.c_str(), theirs.size() + 1);
    const std::uint32_t created = O_RDWR | O_CREAT | O_TRUNC | (random.Chance(20) ? O_APPEND : 0);
    const std::int32_t fd = both.guest.Call(5, {name, created, 0600});
    const std::int32_t host = both.host.Call(5, {name, created | 0100000 /* its O_LARGEFILE */, 0600});
    if (fd < 0 || host < 0) {
        return Text("open gave %d and %d", fd, host);
    }
    g_most = random.Chance(40) ? 1 + random.Below(3000) : 0;
    std::string story = g_most != 0 ? Text("host reads give %zu at most;", g_most) : "";
    std::string broke;
    const std::uint32_t steps = 2 + random.Below(14);
    for (std::uint32_t step = 0; step < steps && broke.empty(); ++step) {
        const std::uint32_t kind = random.Below(16);
        const std::uint32_t size = Size(random);
        const std::uint32_t place = Place(random, size);
        const std::int64_t offset = Offset(random);
        std::uint32_t count = 0;
        std::string told;
        std::int32_t got = 0;
        std::int32_t want = 0;
        switch (kind) {
        case 0:
        case 1:
            told = Text("read(%#x, %u)", place, size);
            got = both.guest.Call(3, {std::uint32_t(fd), place, size});
            want = both.host.Call(3, {std::uint32_t(host), place, size});
            break;
        case 2:
        case 3:
            told = Text("write(%#x, %u)", place, size);
            got = both.guest.Call(4, {std::uint32_t(fd), place, size});
            want = both.host.Call(4, {std::uint32_t(host), place, size});
            break;
        case 4:
            // The offset is a pair of registers from an even one: r3 is skipped.
            told = Text("pread64(%#x, %u, %lld)", place, size, static_cast<long long>(offset));
            got = both.guest.Call(180, {std::uint32_t(fd), place, size, 0x5EED, Low(offset), High(offset)});
            want = both.host.Call(180, {std::uint32_t(host), place, size, Low(offset), High(offset)});
            break;
        case 5:
            told = Text("pwrite64(%#x, %u, %lld)", place, size, static_cast<long long>(offset));
            got = both.guest.Call(181, {std::uint32_t(fd), place, size, 0x5EED, Low(offset), High(offset)});
            want = both.host.Call(181, {std::uint32_t(host), place, size, Low(offset), High(offset)});
            break;
        case 6:
        case 7: {
            Pieces(random, table, &count, &told);
            const std::uint32_t arm = kind == 6 ? 145 : 146;
            told = (kind == 6 ? "readv" : "writev") + told + Text(" x%u", count);
            got = both.guest.Call(arm, {std::uint32_t(fd), table, count});
            want = both.host.Call(arm, {std::uint32_t(host), table, count});
            break;
        }
        case 8:
        case 9: {
            Pieces(random, table, &count, &told);
            const bool reads = kind == 8;
            told = (reads ? "preadv" : "pwritev") + told + Text(" x%u at %lld", count, static_cast<long long>(offset));
            got = both.guest.Call(reads ? 361 : 362, {std::uint32_t(fd), table, count, Low(offset), High(offset)});
            want = both.host.Call(reads ? 333 : 334, {std::uint32_t(host), table, count, Low(offset), High(offset)});
            break;
        }
        case 10: {
            const std::uint32_t whence = random.Below(8) == 0 ? random.Below(7) : random.Below(3);
            told = Text("lseek(%d, %u)", static_cast<int>(offset), whence);
            got = both.guest.Call(19, {std::uint32_t(fd), Low(offset), whence});
            want = both.host.Call(19, {std::uint32_t(host), Low(offset), whence});
            break;
        }
        case 11: {
            const std::uint32_t whence = random.Below(8) == 0 ? random.Below(7) : random.Below(3);
            told = Text("_llseek(%lld, %u)", static_cast<long long>(offset), whence);
            got = both.guest.Call(140, {std::uint32_t(fd), High(offset), Low(offset), moved, whence});
            want = both.host.Call(140, {std::uint32_t(host), High(offset), Low(offset), moved, whence});
            break;
        }
        case 12:
            told = Text("ftruncate(%d)", static_cast<int>(offset));
            got = both.guest.Call(93, {std::uint32_t(fd), Low(offset)});
            want = both.host.Call(93, {std::uint32_t(host), Low(offset)});
            break;
        case 13:
            told = Text("ftruncate64(%lld)", static_cast<long long>(offset));
            got = both.guest.Call(194, {std::uint32_t(fd), 0x5EED, Low(offset), High(offset)});
            want = both.host.Call(194, {std::uint32_t(host), Low(offset), High(offset)});
            break;
        case 14:
            told = Text("truncate(%d)", static_cast<int>(offset));
            got = both.guest.Call(92, {name, Low(offset)});
            want = both.host.Call(92, {name, Low(offset)});
            break;
        default:
            told = Text("truncate64(%lld)", static_cast<long long>(offset));
            got = both.guest.Call(193, {name, 0x5EED, Low(offset), High(offset)});
            want = both.host.Call(193, {name, Low(offset), High(offset)});
            break;
        }
        story += " " + told + Text(" = %d;", want);
        if (got != want) {
            broke = Text("the last call gave the guest %d", got);
        }
        // The two names differ, and nothing else may.
        std::memcpy(both.guest.At(name), both.host.At(name), theirs.size() + 1);
        if (const std::uint32_t at = both.Differs(); broke.empty() && at != 0) {
            broke = Text("the guest's memory differs at %#x", at);
        }
        std::memcpy(both.guest.At(name), ours.c_str(), ours.size() + 1);
    }
    g_most = 0;
    if (broke.empty()) {
        const std::int32_t at = both.guest.Call(19, {std::uint32_t(fd), 0, SEEK_CUR});
        const std::int32_t wanted = both.host.Call(19, {std::uint32_t(host), 0, SEEK_CUR});
        if (at != wanted) {
            broke = Text("the guest's file offset is %d, not %d", at, wanted);
        } else if (Contents(ours) != Contents(theirs)) {
            broke = "the guest's file holds other bytes";
        }
    }
    both.guest.Call(6, {std::uint32_t(fd)});
    both.host.Call(6, {std::uint32_t(host)});
    return broke.empty() ? "" : story + " " + broke;
}

// A field of a guest structure, by the offset the ARM kernel's header gives it.
template <typename T>
T Field(std::uint32_t address) {
    T value{};
    std::memcpy(&value, Sides().guest.At(address), sizeof(value));
    return value;
}

struct Wanted {
    const char* name;
    std::uint32_t offset;
    std::uint32_t size;
    std::uint64_t value;
};

std::string Fields(std::uint32_t address, const std::vector<Wanted>& fields) {
    for (const Wanted& field : fields) {
        const std::uint64_t got = field.size == 8 ? Field<std::uint64_t>(address + field.offset)
                                                  : Field<std::uint32_t>(address + field.offset);
        const std::uint64_t want = field.size == 8 ? field.value : static_cast<std::uint32_t>(field.value);
        if (got != want) {
            return Text("%s is %#llx, not %#llx", field.name, static_cast<unsigned long long>(got),
                        static_cast<unsigned long long>(want));
        }
    }
    return "";
}

// Bytes of the guest's memory from `address` that are not what they were.
std::string Spilled(std::uint32_t address, std::uint32_t end, const std::vector<std::uint8_t>& before) {
    for (std::uint32_t at = address; at < end; ++at) {
        if (Field<std::uint8_t>(at) != before[at - kData]) {
            return Text("byte %u after the structure was written", at - address);
        }
    }
    return "";
}

std::vector<std::uint8_t> Snapshot() {
    const auto* const bytes = static_cast<const std::uint8_t*>(Sides().guest.At(kData));
    return {bytes, bytes + kDataSize};
}

// stat of a file of any kind, size, mode and age: each field of the old
// 64-byte structure and of the 104-byte one is the host's own.
std::string FileStatus(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    static const std::string path = g_folder + "/status";
    ::unlink(path.c_str());
    ::rmdir(path.c_str());
    const std::uint32_t kind = random.Below(8);
    const std::uint32_t mode = random.Below(01000) | 0400;
    const std::int64_t size = random.Chance(20) ? random.Range(0, 1ll << 34) : random.Range(0, 100000);
    std::string name = path;
    std::string told = "a file";
    if (kind == 0) {
        told = "a folder";
        ::mkdir(path.c_str(), 0700);
    } else if (kind == 1) {
        told = "a FIFO";
        ::mkfifo(path.c_str(), 0600);
    } else if (kind == 2) {
        told = "a link";
        static_cast<void>(::symlink("nothing there", path.c_str()));
    } else if (kind == 3) {
        name = told = random.Chance(50) ? "/dev/null" : "/dev/ptmx";
    } else {
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        static_cast<void>(::ftruncate(fd, size));
        ::close(fd);
    }
    if (kind != 3 && kind != 2) {
        ::chmod(path.c_str(), mode);
    }
    timespec times[2];
    for (timespec& time : times) {
        time.tv_sec = random.Range(0, INT32_MAX);
        time.tv_nsec = random.Range(0, 999999999);
    }
    if (kind != 3) {
        ::utimensat(AT_FDCWD, path.c_str(), times, AT_SYMLINK_NOFOLLOW);
    }
    both.Put(kAfter, name.c_str(), name.size() + 1);
    const std::uint32_t place = kData + random.Below(kDataSize - 200);
    const std::vector<std::uint8_t> before = Snapshot();
    const int fd = kind == 2 ? -1 : ::open(name.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    const std::uint32_t form = random.Below(fd < 0 ? 5 : 7);
    struct stat want {};
    // A descriptor is the file behind a link: /dev/ptmx is one in many containers.
    const bool follows = form == 0 || form == 2 || form >= 5;
    const int answer = (follows ? ::stat : ::lstat)(name.c_str(), &want) == 0 ? 0 : -errno;
    std::pair<std::int32_t, std::int32_t> got{0, answer};
    std::string broke;
    constexpr std::uint32_t kHere = 0xFFFFFF9C;  // AT_FDCWD
    constexpr std::uint32_t kNoFollow = 0x100;
    switch (form) {
    case 0: got = both.Ask(106, 106, {kAfter, place}); break;
    case 1: got = both.Ask(107, 107, {kAfter, place}); break;
    case 2: got.first = both.guest.Call(195, {kAfter, place}); break;
    case 3: got.first = both.guest.Call(196, {kAfter, place}); break;
    case 4: got.first = both.guest.Call(327, {kHere, kAfter, place, kNoFollow}); break;
    case 5: got = both.Ask(108, 108, {std::uint32_t(fd), place}); break;
    default: got.first = both.guest.Call(197, {std::uint32_t(fd), place}); break;
    }
    if (fd >= 0) {
        ::close(fd);
    }
    static const char* const kForms[] = {"stat", "lstat", "stat64", "lstat64", "fstatat64", "fstat", "fstat64"};
    told = Text("%s of %s of %lld bytes at %#x", kForms[form], told.c_str(), static_cast<long long>(want.st_size), place);
    if (got.first != got.second) {
        return Text("%s gave %d, not %d", told.c_str(), got.first, got.second);
    }
    if (form == 0 || form == 1 || form == 5) {
        const std::uint32_t at = both.Differs();
        return at == 0 ? "" : Text("%s: byte %u of the structure differs", told.c_str(), at - place);
    }
    if (got.first == 0) {
        broke = Fields(place, {{"st_dev", 0, 8, want.st_dev},
                               {"the short st_ino", 12, 4, want.st_ino},
                               {"st_mode", 16, 4, want.st_mode},
                               {"st_nlink", 20, 4, want.st_nlink},
                               {"st_uid", 24, 4, want.st_uid},
                               {"st_gid", 28, 4, want.st_gid},
                               {"st_rdev", 32, 8, want.st_rdev},
                               {"st_size", 48, 8, std::uint64_t(want.st_size)},
                               {"st_blksize", 56, 4, std::uint64_t(want.st_blksize)},
                               {"st_blocks", 64, 8, std::uint64_t(want.st_blocks)},
                               {"st_atime", 72, 4, std::uint64_t(want.st_atim.tv_sec)},
                               {"st_atime_nsec", 76, 4, std::uint64_t(want.st_atim.tv_nsec)},
                               {"st_mtime", 80, 4, std::uint64_t(want.st_mtim.tv_sec)},
                               {"st_mtime_nsec", 84, 4, std::uint64_t(want.st_mtim.tv_nsec)},
                               {"st_ctime", 88, 4, std::uint64_t(want.st_ctim.tv_sec)},
                               {"st_ctime_nsec", 92, 4, std::uint64_t(want.st_ctim.tv_nsec)},
                               {"st_ino", 96, 8, want.st_ino}});
    }
    if (broke.empty()) {
        broke = Spilled(place + (got.first == 0 ? 104 : 0), place + 200, before);
    }
    return broke.empty() ? "" : told + ": " + broke;
}

// statfs, as bionic asks: the structure's size, then its address.
std::string FileSystemStatus(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    // File systems whose totals nobody changes while the test runs.
    const std::string path = random.Pick(std::vector<std::string>{"/proc", "/sys", "/dev", "/dev/pts", g_folder});
    both.Put(kAfter, path.c_str(), path.size() + 1);
    struct statfs want {};
    ::statfs(path.c_str(), &want);
    const std::uint32_t sizes[] = {88, 84, random.Below(200)};
    const std::uint32_t size = sizes[random.Below(3)];
    const std::uint32_t place = kData + random.Below(kDataSize - 200);
    const std::vector<std::uint8_t> before = Snapshot();
    const bool by_fd = random.Chance(50);
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    const std::int32_t got = both.guest.Call(by_fd ? 267 : 266, {by_fd ? std::uint32_t(fd) : kAfter, size, place});
    ::close(fd);
    const std::int32_t answer = size == 88 || size == 84 ? 0 : -EINVAL;
    const std::string told = Text("%s(%s, %u, %#x)", by_fd ? "fstatfs64" : "statfs64", path.c_str(), size, place);
    if (got != answer) {
        return Text("%s gave %d, not %d", told.c_str(), got, answer);
    }
    std::string broke;
    if (got == 0) {
        broke = Fields(place, {{"f_bsize", 4, 4, std::uint64_t(want.f_bsize)},
                               {"f_blocks", 8, 8, want.f_blocks},
                               {"f_files", 32, 8, want.f_files},
                               {"f_namelen", 56, 4, std::uint64_t(want.f_namelen)},
                               {"f_frsize", 60, 4, std::uint64_t(want.f_frsize)}});
        if (broke.empty() && Field<std::uint64_t>(place + 24) > Field<std::uint64_t>(place + 8)) {
            broke = "more blocks are free than there are";
        }
    }
    if (broke.empty()) {
        broke = Spilled(place + (got == 0 ? size : 0), place + 200, before);
    }
    return broke.empty() ? "" : told + ": " + broke;
}

// open and fcntl take and give ARM's flag numbers, and each means what the
// host's flag of that name does.
std::string OpenFlags(prop::Random& random) {
    Both& both = Sides();
    struct Flag {
        const char* name;
        std::uint32_t arm;
        int host;
    };
    static const Flag kFlags[] = {{"O_CREAT", 0100, O_CREAT},           {"O_EXCL", 0200, O_EXCL},
                                  {"O_TRUNC", 01000, O_TRUNC},         {"O_APPEND", 02000, O_APPEND},
                                  {"O_NONBLOCK", 04000, O_NONBLOCK},   {"O_DSYNC", 010000, O_DSYNC},
                                  {"O_DIRECTORY", 040000, O_DIRECTORY}, {"O_NOFOLLOW", 0100000, O_NOFOLLOW},
                                  {"O_LARGEFILE", 0400000, 0},         {"O_CLOEXEC", 02000000, O_CLOEXEC}};
    static const std::vector<std::string> kNames = {"file", "folder", "link", "folder link", "loose", "new"};
    const std::string file = g_folder + "/file";
    ::close(::open(file.c_str(), O_CREAT | O_CLOEXEC, 0600));
    static_cast<void>(::truncate(file.c_str(), 5));
    ::mkdir((g_folder + "/folder").c_str(), 0700);
    static_cast<void>(::symlink("file", (g_folder + "/link").c_str()));
    static_cast<void>(::symlink("folder", (g_folder + "/folder link").c_str()));
    static_cast<void>(::symlink("nothing there", (g_folder + "/loose").c_str()));

    const std::string name = random.Pick(kNames);
    const std::string path = g_folder + "/" + name;
    // O_DIRECT is left out: not every file system takes it.
    std::uint32_t arm = random.Below(3);
    int host = static_cast<int>(arm);
    std::string told = "open(" + name + Text(", %u", arm);
    for (const Flag& flag : kFlags) {
        if (random.Chance(25)) {
            arm |= flag.arm;
            host |= flag.host;
            told += Text("|%s", flag.name);
        }
    }
    told += ")";
    both.Put(kAfter, path.c_str(), path.size() + 1);
    const auto remove_new = [&] {
        ::unlink((g_folder + "/new").c_str());
        ::unlink((g_folder + "/nothing there").c_str());
        static_cast<void>(::truncate(file.c_str(), 5));
    };
    remove_new();
    const int mine = ::open(path.c_str(), host, 0600);
    const std::int32_t want = mine < 0 ? -errno : 0;
    struct stat after {};
    ::stat(file.c_str(), &after);
    remove_new();
    const std::int32_t fd = random.Chance(50) ? both.guest.Call(5, {kAfter, arm, 0600})
                                              : both.guest.Call(322, {0xFFFFFF9C, kAfter, arm, 0600});
    struct stat got {};
    ::stat(file.c_str(), &got);
    std::string broke;
    if ((fd < 0 ? fd : 0) != want) {
        broke = Text(" gave %d, not %d", fd, want);
    } else if (got.st_size != after.st_size) {
        broke = Text(" left %lld bytes, not %lld", static_cast<long long>(got.st_size), static_cast<long long>(after.st_size));
    } else if (fd >= 0) {
        // The flags read back, then set to others.
        for (int turn = 0; turn < 2 && broke.empty(); ++turn) {
            const auto read_back = static_cast<std::uint32_t>(both.guest.Call(221, {std::uint32_t(fd), F_GETFL}));
            const int real = ::fcntl(mine, F_GETFL);
            for (const Flag& flag : kFlags) {
                const bool shown = (read_back & flag.arm) == flag.arm;
                if (flag.host != 0 && flag.host != O_CLOEXEC && shown != ((real & flag.host) == flag.host)) {
                    broke = Text(": F_GETFL %s %s", shown ? "shows" : "does not show", flag.name);
                }
            }
            if ((::fcntl(fd, F_GETFL) ^ real) != 0 && broke.empty()) {
                broke = Text(": the host's flags are %#x, not %#x", ::fcntl(fd, F_GETFL), real);
            }
            const bool append = random.Chance(50);
            both.guest.Call(221, {std::uint32_t(fd), F_SETFL, 0400000u | (append ? 02000u : 0u) | 04000u});
            ::fcntl(mine, F_SETFL, (append ? O_APPEND : 0) | O_NONBLOCK);
            told += append ? ", F_SETFL O_APPEND|O_NONBLOCK" : ", F_SETFL O_NONBLOCK";
        }
        const bool closes = (::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0;
        if (broke.empty() && closes != ((host & O_CLOEXEC) != 0)) {
            broke = ": the wrong close-on-exec";
        }
    }
    if (fd >= 0) {
        both.guest.Call(6, {std::uint32_t(fd)});
    }
    if (mine >= 0) {
        ::close(mine);
    }
    return broke.empty() ? "" : told + broke;
}

// fcntl's file locks, in the 32-bit and the 64-bit structure: the guest gets
// and finds the range the kernel does for a 32-bit program. The other owner is
// a lock of another open file, which conflicts inside one process too.
std::string FileLocks(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    static const std::string path = g_folder + "/locks";
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    const int other = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    static_cast<void>(::ftruncate(fd, 1000));
    ::lseek(fd, 100, SEEK_SET);
    struct flock held {};
    held.l_type = static_cast<short>(random.Below(2) == 0 ? F_RDLCK : F_WRLCK);
    held.l_start = random.Chance(20) ? random.Range(0, 1ll << 33) : random.Range(0, 2000);
    held.l_len = random.Range(0, 300);
    const bool holds = random.Chance(70);
    if (holds) {
        ::fcntl(other, F_OFD_SETLK, &held);
    }
    const std::uint32_t command = random.Pick(std::vector<std::uint32_t>{5, 6, 12, 13, 36, 37, 5, 12});
    const bool wide = command > 7;
    const auto type = static_cast<std::int16_t>(random.Below(20) == 0 ? random.Below(6) : random.Below(3));
    const auto whence = static_cast<std::int16_t>(random.Below(20) == 0 ? random.Below(6) : random.Below(3));
    const std::int64_t start = wide && random.Chance(20) ? random.Range(0, 1ll << 33) : random.Range(-20, 2000);
    const std::int64_t length = wide && random.Chance(10) ? random.Range(0, 1ll << 33) : random.Range(-20, 300);
    const std::int32_t pid = command >= 36 && random.Chance(90) ? 0 : static_cast<std::int32_t>(random.Below(3));
    const std::uint32_t place = random.Chance(5) ? kHole - 10 : kData + random.Below(4000) * 4;
    // x86 keeps the 8-byte fields at 4-byte steps, ARM at 8-byte ones.
    const std::uint32_t mirror = kAfter + 0x200;
    const auto put = [&](std::uint32_t address, const void* value, std::size_t size) {
        if (address + size <= kHole || address >= kAfter) {
            both.Put(address, value, size);
        }
    };
    const auto put_lock = [&](std::uint32_t at, std::uint32_t start_at, std::uint32_t length_at, std::uint32_t pid_at,
                              std::size_t width) {
        put(at, &type, 2);
        put(at + 2, &whence, 2);
        put(at + start_at, &start, width);
        put(at + length_at, &length, width);
        put(at + pid_at, &pid, 4);
    };
    std::uint32_t theirs = place;
    if (wide) {
        put_lock(place, 8, 16, 24, 8);
        put_lock(mirror, 4, 12, 20, 8);
        theirs = place > kHole - 40 ? place : mirror;
    } else {
        put_lock(place, 4, 8, 12, 4);
    }
    const std::int32_t got = both.guest.Call(221, {std::uint32_t(fd), command, place});
    // The first lock that bars the other owner is the one the guest now has.
    struct flock seen {};
    seen.l_type = F_WRLCK;
    ::fcntl(other, F_OFD_GETLK, &seen);
    struct flock none {};
    none.l_type = F_UNLCK;
    ::fcntl(fd, F_SETLK, &none);
    ::fcntl(fd, F_OFD_SETLK, &none);
    const std::int32_t want = both.host.Call(221, {std::uint32_t(fd), command, theirs});
    struct flock wanted {};
    wanted.l_type = F_WRLCK;
    ::fcntl(other, F_OFD_GETLK, &wanted);
    ::fcntl(fd, F_SETLK, &none);
    ::fcntl(fd, F_OFD_SETLK, &none);
    ::close(fd);
    ::close(other);
    const std::string told =
        Text("fcntl(%u, {%d, %d, %lld, %lld, pid %d} at %#x) beside %s%d %lld+%lld", command, type, whence,
             static_cast<long long>(start), static_cast<long long>(length), pid, place, holds ? "" : "no ",
             held.l_type, static_cast<long long>(held.l_start), static_cast<long long>(held.l_len));
    if (got != want) {
        return Text("%s gave %d, not %d", told.c_str(), got, want);
    }
    if (seen.l_type != wanted.l_type || seen.l_start != wanted.l_start || seen.l_len != wanted.l_len) {
        return Text("%s locked %d %lld+%lld, not %d %lld+%lld", told.c_str(), seen.l_type,
                    static_cast<long long>(seen.l_start), static_cast<long long>(seen.l_len), wanted.l_type,
                    static_cast<long long>(wanted.l_start), static_cast<long long>(wanted.l_len));
    }
    if (!wide) {
        const std::uint32_t at = both.Differs();
        return at == 0 ? "" : Text("%s: byte %u of the structure differs", told.c_str(), at - place);
    }
    if (got != 0) {
        return "";
    }
    const auto* const answer = static_cast<const std::uint8_t*>(both.host.At(mirror));
    std::int64_t their_start = 0;
    std::int64_t their_length = 0;
    std::uint32_t their_kind = 0;
    std::uint32_t their_pid = 0;
    std::memcpy(&their_kind, answer, 4);
    std::memcpy(&their_start, answer + 4, 8);
    std::memcpy(&their_length, answer + 12, 8);
    std::memcpy(&their_pid, answer + 20, 4);
    const std::string broke = Fields(place, {{"l_type and l_whence", 0, 4, their_kind},
                                             {"l_start", 8, 8, std::uint64_t(their_start)},
                                             {"l_len", 16, 8, std::uint64_t(their_length)},
                                             {"l_pid", 24, 4, their_pid}});
    return broke.empty() ? "" : told + ": " + broke;
}

// The kernel copies from one file into another, and flock says who may.
std::string CopiesAndTurns(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    const std::string from = g_folder + "/copied";
    const std::string to[2] = {g_folder + "/copy_ours", g_folder + "/copy_theirs"};
    std::string content(random.Below(6000), '\0');
    for (char& letter : content) {
        letter = static_cast<char>('a' + random.Below(26));
    }
    int in[2];
    int out[2];
    int rival[2];
    const std::uint32_t start = random.Below(2000);
    for (int side = 0; side < 2; ++side) {
        in[side] = ::open(from.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        static_cast<void>(::write(in[side], content.data(), content.size()));
        ::lseek(in[side], start, SEEK_SET);
        out[side] = ::open(to[side].c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        rival[side] = ::open(to[side].c_str(), O_RDWR | O_CLOEXEC);
    }
    std::string& story = g_story;
    story.clear();
    std::string broke;
    for (int step = 0; step < 5 && broke.empty(); ++step) {
        const std::uint32_t form = random.Below(4);
        const std::uint32_t count = random.Below(random.Chance(80) ? 3000 : 100000);
        const auto place = [&](std::uint32_t at) {
            const std::int64_t offset = random.Chance(5) ? -1 : random.Below(7000);
            both.Put(at, &offset, sizeof(offset));
            return random.Chance(40) ? 0u : random.Chance(5) ? kHole : at;
        };
        const std::uint32_t in_at = place(kData);
        const std::uint32_t out_at = place(kData + 16);
        std::int32_t answers[2];
        for (int side = 0; side < 2; ++side) {
            const auto source = static_cast<std::uint32_t>(in[side]);
            const auto target = static_cast<std::uint32_t>(out[side]);
            const auto ask = [&](std::uint32_t arm, std::uint32_t x86, std::initializer_list<std::uint32_t> args) {
                return side == 0 ? both.guest.Call(arm, args) : both.host.Call(x86, args);
            };
            if (form == 0) {
                answers[side] = ask(187, 187, {target, source, in_at, count});
            } else if (form == 1) {
                answers[side] = ask(239, 239, {target, source, in_at, count});
            } else if (form == 2) {
                answers[side] = ask(391, 377, {source, in_at, target, out_at, count, 0});
            } else {
                // Shared, own or none, never waiting; the rival takes its turn too.
                const std::uint32_t kind = 1u << (count % 3) | 4;
                const int turn = count % 5 == 0 ? rival[side] : out[side];
                answers[side] = ask(143, 143, {static_cast<std::uint32_t>(turn), kind});
            }
        }
        static const char* const kNames[] = {"sendfile", "sendfile64", "copy_file_range", "flock"};
        story += Text(" %s(from %#x, to %#x, %u) = %d;", kNames[form], in_at, form == 2 ? out_at : 0, count, answers[0]);
        if (answers[0] != answers[1]) {
            broke = Text("it should be %d", answers[1]);
        } else if (::lseek(in[0], 0, SEEK_CUR) != ::lseek(in[1], 0, SEEK_CUR) ||
                   ::lseek(out[0], 0, SEEK_CUR) != ::lseek(out[1], 0, SEEK_CUR)) {
            broke = "the files stand elsewhere";
        } else if (const std::uint32_t at = both.Differs(); at != 0) {
            broke = Text("the memory differs at %#x", at);
        }
    }
    if (broke.empty() && Contents(to[0]) != Contents(to[1])) {
        broke = "the copies differ";
    }
    for (int side = 0; side < 2; ++side) {
        ::close(in[side]);
        ::close(out[side]);
        ::close(rival[side]);
    }
    return broke.empty() ? "" : story + " " + broke;
}

}  // namespace

int main(int argc, char** argv) {
    g_folder = argc > 1 ? argv[1] : ".";
    prop::Check("statfs of a file system", 500, FileSystemStatus);
    prop::Check("open and fcntl flags", 1500, OpenFlags);
    if (Sides().host.Ready()) {
        prop::Check("reads and writes of a file", 2000, ReadsAndWrites);
        prop::Check("stat of a file", 1500, FileStatus);
        prop::Check("file locks", 1500, FileLocks);
        prop::Check("copying between files", 1000, CopiesAndTurns);
    } else {
        std::printf("SKIP the calls compared with a 32-bit program's: this kernel runs none\n");
    }
    return prop::Finish();
}

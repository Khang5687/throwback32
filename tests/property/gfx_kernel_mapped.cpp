// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// System calls on mapped Vulkan memory. The bridge keeps such memory page
// protected to see what the game writes (shadow_pages); the host kernel does
// not take those faults, it answers EFAULT. A game's fread into a mapped
// buffer is a read() straight into it, and it failed or came back short.
//
// The rule: a mapped range is plain memory to every system call. Two ranges
// with one layout stand side by side, one tracked, one not. Whatever mix of
// guest writes, GPU writes, submits, waits and system calls runs on both, on
// files, pipes and sockets, the answers and the bytes stay the same, and a
// submit hands the GPU those bytes.
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"
#include "armbat/log.h"
#include "property.h"
#include "shadow_pages.h"

namespace {

using armbat::A32Machine;
namespace pages = armbat::shadow_pages;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kCode = 0x00100000;  // svc 1; svc 0; bx lr
constexpr std::uint32_t kTrap = kCode + 0x20;
constexpr std::uint32_t kStack = 0x00200000;
constexpr std::uint32_t kTables = 0x00300000;  // iovec arrays and message headers
constexpr std::uint32_t kPage = 0x1000;
constexpr std::uint32_t kMapped = 0x01000000;  // the range with tracked parts
constexpr std::uint32_t kPlain = 0x02000000;   // its twin
constexpr std::uint32_t kPages = 18;           // the page after them is not mapped
constexpr std::uint32_t kSize = kPages * kPage;
constexpr int kThreadWaits = 100;  // tries of 1 ms for the reader to be asleep

struct Part {
    std::uint32_t first, count;  // pages
};
// Plain pages before, between and after; two allocations side by side.
constexpr Part kParts[] = {{2, 7}, {10, 4}, {14, 3}};

thread_local std::array<std::uint32_t, 13> t_registers;

struct World {
    armbat::GuestArena arena;
    std::unique_ptr<A32Machine> machine;
    std::unique_ptr<armbat::GuestKernel> kernel;

    bool Build() {
        if (!arena.Map(kCode, kPage) || !arena.Map(kStack, kPage) || !arena.Map(kTables, kPage) ||
            !arena.Map(kMapped, kSize) || !arena.Map(kPlain, kSize)) {
            return false;
        }
        const std::uint32_t code[] = {0xEF000001, 0xEF000000, 0xE12FFF1E};
        const std::uint32_t trap = 0xEFFFFFFF;
        std::memcpy(arena.Ptr(kCode), code, sizeof code);
        std::memcpy(arena.Ptr(kTrap), &trap, 4);
        machine = std::make_unique<A32Machine>(arena);
        machine->SetReturnTrap(kTrap);
        machine->SetSp(kStack + kPage - 0x100);
        machine->AddSvcHandler([](std::uint32_t svc, A32Machine& machine) {
            if (svc != 1) {
                return false;
            }
            A32Machine::GuestContext context = machine.SaveContext();
            std::copy(t_registers.begin(), t_registers.end(), context.regs.begin());
            machine.RestoreContext(context);
            return true;
        });
        kernel = std::make_unique<armbat::GuestKernel>(*machine, arena);
        std::string error;
        return kernel->Prepare(&error);
    }

    std::int32_t Call(std::uint32_t number, std::array<std::uint32_t, 6> args) {
        t_registers = {};
        std::copy(args.begin(), args.end(), t_registers.begin());
        t_registers[7] = number;
        return static_cast<std::int32_t>(machine->CallFunction(kCode, {}));
    }
    std::byte* At(std::uint32_t range, std::uint32_t offset) { return arena.Ptr(range + offset); }
};

enum Way { kOne, kAt, kVector, kVectorAt, kSocket, kSocketAddress, kMessage, kSplice };
constexpr const char* kWayNames[] = {"read/write", "pread/pwrite",      "readv/writev",    "preadv/pwritev",
                                     "recv/send",  "recvfrom/sendto",   "recvmsg/sendmsg", "vmsplice"};
enum Channel { kFile, kPipe, kStream, kDatagram };
constexpr const char* kChannelNames[] = {"file", "pipe", "stream socket", "datagram socket"};

struct Piece {
    std::uint32_t offset, length;
};

// The two ends of one channel; a file is both.
struct Ends {
    int in = -1;   // written to
    int out = -1;  // read from
};

class Case {
public:
    Case(World& world, prop::Random& random, const Ends* channels)
        : world_(world), random_(random), channels_(channels) {
        for (std::uint32_t range : {kMapped, kPlain}) {
            std::memset(world_.At(range, 0), 0, kSize);
        }
        for (std::size_t i = 0; i < std::size(kParts); ++i) {
            gpu_copy_[i].resize(kParts[i].count * kPage);
            for (std::uint8_t& byte : gpu_copy_[i]) {
                byte = static_cast<std::uint8_t>(random_.Next());
            }
            std::vector<std::uint8_t> marks(kParts[i].count);
            for (std::uint8_t& mark : marks) {
                mark = random_.Chance(50);
            }
            const std::uint32_t at = kParts[i].first * kPage;
            std::memcpy(world_.At(kPlain, at), gpu_copy_[i].data(), gpu_copy_[i].size());
            slots_[i] = pages::Track(world_.At(kMapped, at), reinterpret_cast<std::byte*>(gpu_copy_[i].data()),
                                     gpu_copy_[i].size(), marks.data());
            marks_[i] = std::move(marks);
        }
    }
    ~Case() {
        for (const int slot : slots_) {
            if (slot >= 0) {
                pages::Untrack(slot);
            }
        }
    }

    std::string Run() {
        for (const int slot : slots_) {
            if (slot < 0) {
                return "the range could not be tracked";
            }
        }
        std::string broke;
        const std::uint32_t steps = 4 + random_.Below(12);
        for (std::uint32_t i = 0; i < steps && broke.empty(); ++i) {
            switch (random_.Below(10)) {
            case 0:
            case 1: GuestWrite(); break;
            case 2: Submit(); break;
            case 3: GpuWrite(); break;
            case 4: Wait(); break;
            case 5: broke = WaitingRead(); break;
            case 6: broke = Copy(); break;
            case 7: broke = random_.Chance(30) ? RandomBytes() : Fill(); break;
            case 8: broke = Fill(); break;
            default: broke = Drain(); break;
            }
        }
        if (broke.empty()) {
            Wait();
            broke = Compare();
        }
        return broke;
    }

private:
    // --- the app and the GPU ---------------------------------------------------
    void Submit() {
        for (const int slot : slots_) {
            pages::Push(slot);
        }
    }
    void Wait() {
        for (const int slot : slots_) {
            pages::Expire(slot);
        }
        gpu_wrote_.fill(false);
    }
    // The app waits for the GPU before it touches what the GPU writes.
    void BeforeTouch(const Piece& piece) {
        for (std::uint32_t page = piece.offset / kPage; page * kPage < piece.offset + piece.length && page < kPages; ++page) {
            if (gpu_wrote_[page]) {
                Wait();
            }
        }
    }
    void GuestWrite() {
        const Piece piece = AnyPiece(false);
        BeforeTouch(piece);
        const Bytes data = Data(piece.length);
        for (std::uint32_t range : {kMapped, kPlain}) {
            std::memcpy(world_.At(range, piece.offset), data.data(), data.size());
        }
    }
    void GpuWrite() {
        Submit();
        const std::uint32_t part = random_.Below(std::size(kParts));
        const std::uint32_t page = random_.Below(kParts[part].count);
        if (!marks_[part][page]) {
            pages::MarkGpuWritable(slots_[part], page * kPage, kPage);
            marks_[part][page] = 1;
        }
        const Bytes data = Data(1 + random_.Below(kPage));
        std::memcpy(gpu_copy_[part].data() + page * kPage, data.data(), data.size());
        std::memcpy(world_.At(kPlain, (kParts[part].first + page) * kPage), data.data(), data.size());
        gpu_wrote_[kParts[part].first + page] = true;
    }

    // --- system calls ----------------------------------------------------------
    // The kernel fills memory from a channel.
    std::string Fill() {
        const auto channel = static_cast<Channel>(random_.Below(4));
        const Way way = AnyWay(channel);
        const std::vector<Piece> pieces = AnyPieces(way);
        std::uint32_t wanted = 0;
        for (const Piece& piece : pieces) {
            BeforeTouch(piece);
            wanted += piece.length;
        }
        // Less than asked for, as much, or more.
        const Bytes data = Data(random_.Chance(50) ? wanted : 1 + random_.Below(wanted + 100));
        const std::uint32_t offset = random_.Below(5000);
        std::int32_t results[2];
        for (int i = 0; i < 2; ++i) {
            Put(channel, data, offset);
            results[i] = Transfer(channel, way, i == 0 ? kMapped : kPlain, pieces, true, offset);
            Empty(channel);
        }
        Settle(results, pieces, std::min(wanted, static_cast<std::uint32_t>(data.size())));
        return Same(results, std::string(kWayNames[way]) + " from a " + kChannelNames[channel], pieces);
    }

    // The kernel takes memory to a channel.
    std::string Drain() {
        const auto channel = static_cast<Channel>(random_.Below(4));
        const Way way = AnyWay(channel);
        const std::vector<Piece> pieces = AnyPieces(way);
        for (const Piece& piece : pieces) {
            BeforeTouch(piece);
        }
        const std::uint32_t offset = random_.Below(5000);
        std::int32_t results[2];
        Bytes arrived[2];
        for (int i = 0; i < 2; ++i) {
            Put(channel, {}, offset);
            results[i] = Transfer(channel, way, i == 0 ? kMapped : kPlain, pieces, false, offset);
            arrived[i] = Empty(channel);
        }
        const std::string what = std::string(kWayNames[way]) + " to a " + kChannelNames[channel];
        std::string broke = Same(results, what, pieces);
        if (broke.empty() && arrived[0] != arrived[1]) {
            broke = what + " of" + Text(pieces) + " wrote other bytes than from plain memory";
        }
        return broke;
    }

    // A read that waits while another thread submits and waits for the GPU:
    // the pages change their protection under the call. Only then data comes.
    std::string WaitingRead() {
        const auto channel = random_.Chance(50) ? kPipe : kStream;
        const Way way = channel == kPipe ? (random_.Chance(50) ? kOne : kVector) : AnyWay(channel);
        const std::vector<Piece> pieces = AnyPieces(way);
        std::uint32_t wanted = 0;
        for (const Piece& piece : pieces) {
            BeforeTouch(piece);
            wanted += piece.length;
        }
        const Bytes data = Data(1 + random_.Below(wanted));
        std::int32_t results[2];
        const auto reader = static_cast<int>(::gettid());
        std::thread submitter([&] {
            WaitUntilAsleep(reader);
            Submit();
            for (const int slot : slots_) {
                pages::Expire(slot);
            }
            Put(channel, data, 0);
        });
        results[0] = Transfer(channel, way, kMapped, pieces, true, 0);
        submitter.join();
        Empty(channel);
        Put(channel, data, 0);
        results[1] = Transfer(channel, way, kPlain, pieces, true, 0);
        Empty(channel);
        Settle(results, pieces, static_cast<std::uint32_t>(data.size()));
        return Same(results, std::string(kWayNames[way]) + " that waited on a " + kChannelNames[channel], pieces);
    }

    // process_vm_readv of the guest's own memory: both sides are the guest's.
    std::string Copy() {
        const Piece from = AnyPiece(true);
        Piece to = AnyPiece(true);
        to.length = from.length;
        if (from.offset < to.offset + to.length && to.offset < from.offset + from.length) {
            return "";
        }
        BeforeTouch(from);
        BeforeTouch(to);
        std::int32_t results[2];
        for (int i = 0; i < 2; ++i) {
            const std::uint32_t range = i == 0 ? kMapped : kPlain;
            const std::uint32_t local = Table(range, {to}, 0);
            const std::uint32_t remote = Table(range, {from}, 64);
            results[i] = world_.Call(376, {static_cast<std::uint32_t>(::getpid()), local, 1, remote, 1, 0});
        }
        Settle(results, {to}, to.length);
        return Same(results, "process_vm_readv", {from, to});
    }

    std::string RandomBytes() {
        Piece piece = AnyPiece(false);
        piece.length = std::max(piece.length, 16u);
        piece.offset = std::min(piece.offset, kSize - piece.length);
        BeforeTouch(piece);
        const Bytes before(piece.length, 0);
        for (std::uint32_t range : {kMapped, kPlain}) {
            std::memset(world_.At(range, piece.offset), 0, piece.length);
        }
        Submit();
        const std::int32_t result = world_.Call(384, {kMapped + piece.offset, piece.length, 0});
        if (result != static_cast<std::int32_t>(piece.length)) {
            return "getrandom of" + Text({piece}) + " answered " + std::to_string(result);
        }
        std::memcpy(world_.At(kPlain, piece.offset), world_.At(kMapped, piece.offset), piece.length);
        return std::memcmp(world_.At(kPlain, piece.offset), before.data(), piece.length) == 0
                   ? "getrandom of" + Text({piece}) + " wrote nothing"
                   : "";
    }

    // A call that ran into the page that is not mapped. What it left behind the
    // bytes it owns up to is the kernel's own affair, so the twin takes it over.
    void Settle(const std::int32_t (&results)[2], const std::vector<Piece>& pieces, std::uint32_t whole) {
        if (results[0] != results[1] || results[0] == static_cast<std::int32_t>(whole)) {
            return;
        }
        std::uint32_t moved = results[0] < 0 ? 0 : static_cast<std::uint32_t>(results[0]);
        for (const Piece& piece : pieces) {
            const std::uint32_t skip = std::min(moved, piece.length);
            const std::uint32_t start = piece.offset + skip;
            const std::uint32_t end = std::min(piece.offset + piece.length, kSize);
            moved -= skip;
            if (start < end) {
                std::memcpy(world_.At(kPlain, start), world_.At(kMapped, start), end - start);
            }
        }
    }

    std::int32_t Transfer(Channel channel, Way way, std::uint32_t range, const std::vector<Piece>& pieces, bool fill,
                          std::uint32_t offset) {
        const auto fd = static_cast<std::uint32_t>(fill ? channels_[channel].out : channels_[channel].in);
        const std::uint32_t at = range + pieces[0].offset;
        const std::uint32_t length = pieces[0].length;
        const auto count = static_cast<std::uint32_t>(pieces.size());
        const std::uint32_t table = Table(range, pieces, 0);
        switch (way) {
        case kOne: return world_.Call(fill ? 3 : 4, {fd, at, length});
        case kAt: return world_.Call(fill ? 180 : 181, {fd, at, length, 0, offset, 0});
        case kVector: return world_.Call(fill ? 145 : 146, {fd, table, count});
        case kVectorAt: return world_.Call(fill ? 361 : 362, {fd, table, count, offset, 0});
        case kSocket: return world_.Call(fill ? 291 : 289, {fd, at, length, 0});
        case kSocketAddress: return world_.Call(fill ? 292 : 290, {fd, at, length, 0, 0, 0});
        case kSplice: return world_.Call(343, {fd, table, count, 0});
        case kMessage: break;
        }
        const std::uint32_t message[7] = {0, 0, table, count, 0, 0, 0};
        std::memcpy(world_.arena.Ptr(kTables + 0x100), message, sizeof message);
        return world_.Call(fill ? 297 : 296, {fd, kTables + 0x100, 0});
    }

    // --- input -----------------------------------------------------------------
    Way AnyWay(Channel channel) {
        switch (channel) {
        case kFile: return static_cast<Way>(random_.Below(4));
        case kPipe: {
            const std::uint32_t way = random_.Below(3);
            return way == 0 ? kOne : way == 1 ? kVector : kSplice;
        }
        default: {
            const Way ways[] = {kOne, kVector, kSocket, kSocketAddress, kMessage};
            return ways[random_.Below(std::size(ways))];
        }
        }
    }
    // Starts and ends often beside the edge of a tracked part. `past`: may run
    // into the page behind the range, which is not mapped.
    Piece AnyPiece(bool past) {
        const auto edge = [&] {
            const Part& part = kParts[random_.Below(std::size(kParts))];
            const std::uint32_t page = random_.Chance(50) ? part.first : part.first + part.count;
            const auto beside = static_cast<std::uint32_t>(random_.Range(-3, 3));
            return page * kPage + beside;
        };
        const std::uint32_t start = random_.Chance(40) ? edge() : random_.Below(kSize);
        const std::uint32_t kind = random_.Below(3);
        std::uint32_t length = 1 + random_.Below(kind == 0 ? 40 : kind == 1 ? kPage : 5 * kPage);
        const std::uint32_t end = edge();
        if (random_.Chance(30) && end > start && end - start <= 5 * kPage) {
            length = end - start;
        }
        if (start + length > kSize && !(past && random_.Chance(20))) {
            length = kSize - start;
        }
        return {start, length};
    }
    // Pieces of one call do not overlap.
    std::vector<Piece> AnyPieces(Way way) {
        std::vector<Piece> pieces;
        const bool one = way == kOne || way == kAt || way == kSocket || way == kSocketAddress;
        const std::uint32_t count = one ? 1 : 1 + random_.Below(3);
        while (pieces.size() < count) {
            const Piece piece = AnyPiece(true);
            const bool clash = std::any_of(pieces.begin(), pieces.end(), [&](const Piece& other) {
                return piece.offset < other.offset + other.length && other.offset < piece.offset + piece.length;
            });
            if (!clash) {
                pieces.push_back(piece);
            }
        }
        return pieces;
    }
    Bytes Data(std::uint32_t length) {
        Bytes data(length);
        for (std::uint8_t& byte : data) {
            byte = static_cast<std::uint8_t>(random_.Next());
        }
        return data;
    }

    // --- channels --------------------------------------------------------------
    void Put(Channel channel, const Bytes& data, std::uint32_t offset) {
        const int fd = channels_[channel].in;
        if (channel == kFile) {
            // The same bytes at the place of a plain call and of one with an offset.
            Check(::ftruncate(fd, 0) == 0);
            const auto size = static_cast<ssize_t>(data.size());
            Check(::pwrite(fd, data.data(), data.size(), offset) == size);
            Check(::lseek(fd, offset, SEEK_SET) == static_cast<off_t>(offset));
        } else if (!data.empty()) {
            Check(::write(fd, data.data(), data.size()) == static_cast<ssize_t>(data.size()));
        }
    }
    // What is left in it.
    Bytes Empty(Channel channel) {
        Bytes left(256 * 1024);
        const int fd = channels_[channel].out;
        std::size_t have = 0;
        if (channel == kFile) {
            have = static_cast<std::size_t>(std::max<ssize_t>(::pread(fd, left.data(), left.size(), 0), 0));
        } else if (channel == kPipe) {
            // Until it says so: a failed write leaves a buffer without bytes.
            ::fcntl(fd, F_SETFL, O_NONBLOCK);
            for (ssize_t got = 1; got > 0; have += static_cast<std::size_t>(std::max<ssize_t>(got, 0))) {
                got = ::read(fd, left.data() + have, left.size() - have);
            }
            ::fcntl(fd, F_SETFL, 0);
        } else {
            int waiting = 0;
            while (::ioctl(fd, FIONREAD, &waiting) == 0 && waiting > 0) {
                have += static_cast<std::size_t>(std::max<ssize_t>(::read(fd, left.data() + have, left.size() - have), 0));
            }
        }
        left.resize(have);
        return left;
    }
    static void Check(bool ok) {
        if (!ok) {
            std::printf("FAIL the test's own file or socket: errno %d\n", errno);
            std::exit(1);
        }
    }
    static void WaitUntilAsleep(int thread) {
        const std::string path = "/proc/self/task/" + std::to_string(thread) + "/stat";
        for (int i = 0; i < kThreadWaits; ++i) {
            char text[256] = {};
            const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            const ssize_t got = ::read(fd, text, sizeof text - 1);
            ::close(fd);
            const char* const state = got > 0 ? std::strrchr(text, ')') : nullptr;
            if (state != nullptr && state[1] == ' ' && state[2] == 'S') {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    std::uint32_t Table(std::uint32_t range, const std::vector<Piece>& pieces, std::uint32_t at) {
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            const std::uint32_t entry[2] = {range + pieces[i].offset, pieces[i].length};
            std::memcpy(world_.arena.Ptr(kTables + at + static_cast<std::uint32_t>(i) * 8), entry, 8);
        }
        return kTables + at;
    }

    // --- the answer ------------------------------------------------------------
    static std::string Text(const std::vector<Piece>& pieces) {
        std::string text;
        for (const Piece& piece : pieces) {
            char one[48];
            std::snprintf(one, sizeof one, " [0x%x, %u bytes]", piece.offset, piece.length);
            text += one;
        }
        return text;
    }
    std::string Same(const std::int32_t (&results)[2], const std::string& what, const std::vector<Piece>& pieces) {
        return results[0] == results[1] ? ""
                                        : what + " on" + Text(pieces) + " answered " + std::to_string(results[0]) +
                                              " on mapped memory and " + std::to_string(results[1]) + " on plain memory";
    }
    std::string Compare() {
        for (std::uint32_t at = 0; at < kSize; ++at) {
            if (*world_.At(kMapped, at) != *world_.At(kPlain, at)) {
                return "the guest reads another byte than in plain memory at " + std::to_string(at);
            }
        }
        Submit();
        for (std::size_t i = 0; i < std::size(kParts); ++i) {
            if (std::memcmp(gpu_copy_[i].data(), world_.At(kPlain, kParts[i].first * kPage), gpu_copy_[i].size()) != 0) {
                return "after a submit the GPU reads other bytes than the guest wrote, part " + std::to_string(i);
            }
        }
        return "";
    }

    World& world_;
    prop::Random& random_;
    const Ends* const channels_;
    Bytes gpu_copy_[std::size(kParts)];
    std::vector<std::uint8_t> marks_[std::size(kParts)];
    int slots_[std::size(kParts)] = {-1, -1, -1};
    std::array<bool, kPages> gpu_wrote_{};
};

}  // namespace

int main() {
    armbat::LogSetLevels(armbat::LogLevel::Off, armbat::LogLevel::Off);
    if (pages::PageSize() != kPage) {
        std::printf("SKIP: written for 4 KiB pages\n");
        return 0;
    }
    World world;
    Ends channels[4];
    int ends[2] = {-1, -1};
    const int file = ::memfd_create("prop", MFD_CLOEXEC);
    channels[kFile] = {file, file};
    bool ok = world.Build() && file >= 0 && ::pipe2(ends, O_CLOEXEC) == 0;
    channels[kPipe] = {ends[1], ends[0]};
    ok = ok && ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends) == 0;
    channels[kStream] = {ends[1], ends[0]};
    ok = ok && ::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, ends) == 0;
    channels[kDatagram] = {ends[1], ends[0]};
    if (!ok) {
        std::printf("FAIL no guest, file or socket\n");
        return 1;
    }
    prop::Check("system calls on mapped memory", 400,
                [&](prop::Random& random) { return Case(world, random, channels).Run(); });
    return prop::Finish();
}

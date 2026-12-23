// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Sockets as a 32-bit guest sees them: addresses, messages, control data and
// options come and go as the machine's own kernel has them for a 32-bit
// program (kernel_guest.h), and a socket's file name is a name in the guest's
// folder like any other.
#include "kernel_guest.h"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <filesystem>

using kernel_guest::Both;
using kernel_guest::g_story;
using kernel_guest::kAfter;
using kernel_guest::kData;
using kernel_guest::kHole;
using kernel_guest::Text;

namespace {

std::string g_folder;

Both& Sides() {
    static Both both;
    return both;
}

// Where a call's parts lie: far enough apart that one written past its end
// spoils only bytes the comparison looks at.
constexpr std::uint32_t kHeader = kData;
constexpr std::uint32_t kPieces = kData + 0x400;
constexpr std::uint32_t kName = kData + 0x800;
constexpr std::uint32_t kLength = kData + 0xC00;
constexpr std::uint32_t kControl = kData + 0x1000;
constexpr std::uint32_t kBytes = kData + 0x2000;

std::uint32_t Read32(const void* bytes) {
    std::uint32_t value = 0;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

std::string Holds(int fd) {
    char link[32];
    char target[200];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const ssize_t length = ::readlink(link, target, sizeof(target));
    return length < 0 ? "nothing" : std::string(target, static_cast<std::size_t>(length));
}

int LowestFree() {
    const int fd = ::fcntl(0, F_DUPFD_CLOEXEC, 3);
    ::close(fd);
    return fd;
}

struct Address {
    sockaddr_storage bytes{};
    socklen_t length = 0;
};

Address Abstract(const std::string& name) {
    Address address;
    auto& unix_address = reinterpret_cast<sockaddr_un&>(address.bytes);
    unix_address.sun_family = AF_UNIX;
    std::memcpy(unix_address.sun_path + 1, name.data(), name.size());
    address.length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
    return address;
}

Address Own(int fd) {
    Address address;
    address.length = sizeof(address.bytes);
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&address.bytes), &address.length);
    return address;
}

enum Kind { kDatagram, kStream, kPacket, kUdp4, kUdp6, kKinds };
const char* const kKindNames[] = {"unix datagram", "unix stream", "unix packet", "UDP", "UDP over IPv6"};

// Two receivers of one kind and who sends to each.
struct Line {
    Kind kind;
    int receivers[2] = {-1, -1};
    int senders[2] = {-1, -1};

    explicit Line(prop::Random& random) : kind(static_cast<Kind>(random.Below(kKinds))) {
        if (kind == kStream || kind == kPacket) {
            for (int i = 0; i < 2; ++i) {
                int pair[2];
                ::socketpair(AF_UNIX, (kind == kStream ? SOCK_STREAM : SOCK_SEQPACKET) | SOCK_CLOEXEC, 0, pair);
                receivers[i] = pair[0];
                senders[i] = pair[1];
            }
            return;
        }
        const int family = kind == kDatagram ? AF_UNIX : kind == kUdp4 ? AF_INET : AF_INET6;
        const int sender = ::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        for (int i = 0; i < 2; ++i) {
            receivers[i] = ::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            Bind(receivers[i], family, Text("tb32 %d receiver %d", ::getpid(), i));
            senders[i] = sender;
        }
        // The sender's name: none, or one of any length.
        if (family != AF_UNIX) {
            Bind(sender, family, "");
        } else if (random.Chance(70)) {
            Bind(sender, family, Text("tb32 %d ", ::getpid()) + std::string(random.Below(80), 'n'));
        }
    }
    ~Line() {
        ::close(receivers[0]);
        ::close(receivers[1]);
        ::close(senders[0]);
        if (senders[1] != senders[0]) {
            ::close(senders[1]);
        }
    }
    static void Bind(int fd, int family, const std::string& name) {
        Address address = Abstract(name);
        if (family == AF_INET) {
            auto& inet = reinterpret_cast<sockaddr_in&>(address.bytes);
            inet = {};
            inet.sin_family = AF_INET;
            inet.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.length = sizeof(inet);
        } else if (family == AF_INET6) {
            auto& inet = reinterpret_cast<sockaddr_in6&>(address.bytes);
            inet = {};
            inet.sin6_family = AF_INET6;
            inet.sin6_addr = in6addr_loopback;
            address.length = sizeof(inet);
        }
        ::bind(fd, reinterpret_cast<const sockaddr*>(&address.bytes), address.length);
    }
    bool Paired() const { return kind == kStream || kind == kPacket; }
};

// The descriptors a 32-bit control buffer holds, by the file they stand for;
// each is closed by `close`.
template <typename Close>
std::string Passed(const std::uint8_t* control, std::uint32_t length, Close&& close) {
    std::string text;
    for (std::uint32_t at = 0; at + 12 <= length;) {
        const std::uint32_t size = Read32(control + at);
        if (size < 12 || at + size > length) {
            break;
        }
        if (Read32(control + at + 4) == SOL_SOCKET && Read32(control + at + 8) == SCM_RIGHTS) {
            for (std::uint32_t i = at + 12; i + 4 <= at + size; i += 4) {
                const int fd = static_cast<int>(Read32(control + i));
                text += " " + Holds(fd);
                text += (::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0 ? " closing" : "";
                close(fd);
            }
        }
        at += (size + 3) & ~3u;
    }
    return text;
}

// One message out of the host, twice: to each receiver.
void SendBoth(const Line& line, const std::string& text, const std::vector<int>& fds) {
    for (int i = 0; i < 2; ++i) {
        iovec piece{const_cast<char*>(text.data()), text.size()};
        msghdr message{};
        Address to = Own(line.receivers[i]);
        if (!line.Paired()) {
            message.msg_name = &to.bytes;
            message.msg_namelen = to.length;
        }
        message.msg_iov = &piece;
        message.msg_iovlen = 1;
        alignas(cmsghdr) char control[CMSG_SPACE(8 * sizeof(int))] = {};
        if (!fds.empty()) {
            message.msg_control = control;
            message.msg_controllen = CMSG_SPACE(fds.size() * sizeof(int));
            cmsghdr* const header = CMSG_FIRSTHDR(&message);
            header->cmsg_level = SOL_SOCKET;
            header->cmsg_type = SCM_RIGHTS;
            header->cmsg_len = CMSG_LEN(fds.size() * sizeof(int));
            std::memcpy(CMSG_DATA(header), fds.data(), fds.size() * sizeof(int));
        }
        ::sendmsg(line.senders[i], &message, MSG_DONTWAIT | MSG_NOSIGNAL);
    }
}

// The guest's pieces of a message: `total` bytes at most, in one to five parts.
std::uint32_t Scatter(prop::Random& random, std::string* told) {
    const std::uint32_t count = random.Below(6);
    std::uint32_t at = kBytes;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t length = random.Chance(20) ? 0 : random.Below(60);
        Sides().Word(kPieces + i * 8, at);
        Sides().Word(kPieces + i * 8 + 4, length);
        *told += Text(" %u", length);
        at += length + random.Below(20);
    }
    return count;
}

// How much room an address or control buffer has: a usual size, or any.
std::uint32_t Room(prop::Random& random, std::uint32_t usual) {
    const std::uint32_t any = random.Below(usual + 40);
    const std::uint32_t kind = random.Below(6);
    return kind == 0 ? 0 : kind < 3 ? any : kind == 3 ? 300 : usual;
}

// A receive in any of its forms gives the guest what it gives a 32-bit program.
std::string Receives(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    Line line(random);
    std::string& story = g_story;
    story = Text(" %s", kKindNames[line.kind]);
    const int on = 1;
    const bool credentials = line.kind < kUdp4 && random.Chance(30);
    const bool arrival = line.kind >= kUdp4 && random.Chance(60);
    for (const int fd : line.receivers) {
        if (credentials) {
            ::setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
        }
        if (arrival && line.kind == kUdp4) {
            ::setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &on, sizeof(on));
            ::setsockopt(fd, IPPROTO_IP, IP_RECVTTL, &on, sizeof(on));
        }
        if (arrival && line.kind == kUdp6) {
            ::setsockopt(fd, IPPROTO_IPV6, IPV6_RECVPKTINFO, &on, sizeof(on));
        }
    }
    const std::uint32_t messages = random.Below(4);
    const std::vector<std::string> files = {"/dev/null", "/dev/zero", "/proc/self/maps"};
    for (std::uint32_t i = 0; i < messages; ++i) {
        std::vector<int> fds;
        const std::uint32_t passes = line.kind < kUdp4 && random.Chance(50) ? 1 + random.Below(4) : 0;
        for (std::uint32_t k = 0; k < passes; ++k) {
            fds.push_back(::open(random.Pick(files).c_str(), O_RDONLY | O_CLOEXEC));
        }
        std::string text(line.Paired() ? 1 + random.Below(120) : random.Below(120), '\0');
        for (char& letter : text) {
            letter = static_cast<char>('a' + random.Below(26));
        }
        SendBoth(line, text, fds);
        story += Text(", %zu bytes and %u descriptors sent", text.size(), passes);
        for (const int fd : fds) {
            ::close(fd);
        }
    }
    std::uint32_t flags = MSG_DONTWAIT;
    for (const std::uint32_t flag : {MSG_PEEK, MSG_TRUNC, MSG_CMSG_CLOEXEC}) {
        flags |= random.Chance(20) ? flag : 0;
    }
    const std::uint32_t form = random.Below(6);
    const std::uint32_t room = random.Below(150);
    const std::uint32_t name = random.Chance(20) ? 0 : kName;
    const std::uint32_t name_room = Room(random, 110);
    const std::uint32_t control = random.Chance(20) ? 0 : kControl;
    const std::uint32_t control_room = Room(random, 64);
    const std::uint32_t length_at = random.Chance(15) ? 0 : kLength;
    const auto ours = static_cast<std::uint32_t>(line.receivers[0]);
    const auto theirs = static_cast<std::uint32_t>(line.receivers[1]);
    const int free_before = LowestFree();
    std::int32_t got = 0;
    std::int32_t want = 0;
    std::uint32_t entries = 0;
    std::string pieces;
    std::string our_fds;
    std::string their_fds;
    const auto passed = [&](std::int32_t answer, bool guest) {
        std::string text;
        for (std::uint32_t i = 0; answer >= 0 && i < entries && control != 0; ++i) {
            const auto* const header = static_cast<const std::uint8_t*>(guest ? both.guest.At(kHeader + i * 32)
                                                                               : both.host.At(kHeader + i * 32));
            const std::uint32_t at = Read32(header + 16);
            const auto* const bytes = static_cast<const std::uint8_t*>(guest ? both.guest.At(at) : both.host.At(at));
            text += Passed(bytes, std::min(Read32(header + 20), control_room), [&](int fd) {
                const std::int32_t closed = guest ? both.guest.Call(6, {std::uint32_t(fd)}) : ::close(fd);
                text += closed == 0 ? "" : " which it cannot close";
            });
        }
        return text;
    };
    if (form == 0) {
        story += Text(", recv(%u, %#x)", room, flags);
        got = both.guest.Call(291, {ours, kBytes, room, flags});
        want = both.host.Call(371, {theirs, kBytes, room, flags, 0, 0});
    } else if (form == 1 || form == 2) {
        both.Word(kLength, name_room);
        story += Text(", recvfrom(%u, %#x, name %#x, room %u at %#x)", room, flags, name, name_room, length_at);
        got = both.guest.Call(292, {ours, kBytes, room, flags, name, length_at});
        want = both.host.Call(371, {theirs, kBytes, room, flags, name, length_at});
    } else {
        // recvmsg, or recvmmsg of up to three.
        entries = form == 5 ? 1 + random.Below(3) : 1;
        const std::uint32_t count = Scatter(random, &pieces);
        for (std::uint32_t i = 0; i < entries; ++i) {
            const std::uint32_t words[8] = {name == 0 ? 0 : name + i * 0x100, name_room, kPieces, count,
                                            control == 0 ? 0 : control + i * 0x200, control_room, 0x5EED, 0x5EED};
            both.Put(kHeader + i * 32, words, sizeof(words));
        }
        story += Text(", %s(%u, pieces%s, %#x, name %#x room %u, control %#x room %u)", form == 5 ? "recvmmsg" : "recvmsg",
                      entries, pieces.c_str(), flags, name, name_room, control, control_room);
        got = form == 5 ? both.guest.Call(365, {ours, kHeader, entries, flags, 0}) : both.guest.Call(297, {ours, kHeader, flags});
        our_fds = passed(got, true);
        want = form == 5 ? both.host.Call(337, {theirs, kHeader, entries, flags, 0}) : both.host.Call(372, {theirs, kHeader, flags});
        their_fds = passed(want, false);
    }
    if (got != want) {
        return story + Text(" gave %d, not %d", got, want);
    }
    if (our_fds != their_fds) {
        return story + ": the guest got the descriptors" + our_fds + ", not" + their_fds;
    }
    for (std::uint32_t i = static_cast<std::uint32_t>(std::max(want, 0)); i < entries && got == want; ++i) {
        // The kernel writes credentials even when no message came; nobody looks.
        const std::uint32_t at = kControl + (form == 5 ? i : 0) * 0x200;
        if (form == 5 || want < 0) {
            std::memcpy(both.guest.At(at), both.host.At(at), 0x200);
        }
    }
    if (LowestFree() != free_before) {
        return story + ": a descriptor stayed open that the guest never got";
    }
    const std::uint32_t at = both.Differs();
    return at == 0 ? "" : story + Text(": the memory differs at %#x: %#x, not %#x", at,
                                       *static_cast<std::uint8_t*>(both.guest.At(at)), *static_cast<std::uint8_t*>(both.host.At(at)));
}

// What the host receives: bytes, sender and control data in words.
std::string Received(int fd) {
    char bytes[2000];
    iovec piece{bytes, sizeof(bytes)};
    sockaddr_storage from{};
    alignas(cmsghdr) char control[1000];
    msghdr message{};
    message.msg_name = &from;
    message.msg_namelen = sizeof(from);
    message.msg_iov = &piece;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    const ssize_t length = ::recvmsg(fd, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (length < 0) {
        return Text("error %d", errno);
    }
    std::string text = Text("%zd bytes ", length) + std::string(bytes, static_cast<std::size_t>(length));
    for (cmsghdr* header = CMSG_FIRSTHDR(&message); header != nullptr; header = CMSG_NXTHDR(&message, header)) {
        text += Text(" [%d %d", header->cmsg_level, header->cmsg_type);
        const std::size_t size = header->cmsg_len - CMSG_LEN(0);
        const bool rights = header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS;
        for (std::size_t at = 0; at + 4 <= size; at += 4) {
            const std::uint32_t word = Read32(CMSG_DATA(header) + at);
            text += rights ? " " + Holds(static_cast<int>(word)) : Text(" %#x", word);
            if (rights) {
                ::close(static_cast<int>(word));
            }
        }
        text += "]";
    }
    return text;
}

// A send in any of its forms leaves the receiver what a 32-bit program's does.
std::string Sends(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    Line line(random);
    std::string& story = g_story;
    story = Text(" %s", kKindNames[line.kind]);
    const int on = 1;
    for (const int fd : line.receivers) {
        ::setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
        ::setsockopt(fd, IPPROTO_IP, IP_RECVTTL, &on, sizeof(on));
        ::setsockopt(fd, IPPROTO_IP, IP_RECVTOS, &on, sizeof(on));
    }
    // Whom to: each side its own receiver, at the same address in memory.
    const bool named = !line.Paired() && random.Chance(90);
    std::uint32_t name_length = 0;
    for (int i = 0; i < 2; ++i) {
        const Address to = Own(line.receivers[i]);
        std::memcpy(i == 0 ? both.guest.At(kName) : both.host.At(kName), &to.bytes, to.length);
        name_length = to.length;
    }
    if (named && random.Chance(10)) {
        name_length = random.Below(200);
    }
    const std::uint32_t name = named ? kName : 0;
    name_length = named ? name_length : 0;
    // The control data: one to three messages, now and then one with a bad length.
    std::uint32_t used = 0;
    const int file = ::open("/dev/zero", O_RDONLY | O_CLOEXEC);
    const std::uint32_t parts = random.Chance(40) ? 0 : 1 + random.Below(3);
    std::string controls;
    for (std::uint32_t i = 0; i < parts; ++i) {
        std::vector<std::uint32_t> words;
        std::uint32_t level = SOL_SOCKET;
        std::uint32_t type = 0;
        if (line.kind == kUdp4) {
            level = IPPROTO_IP;
            type = random.Chance(50) ? IP_TTL : IP_TOS;
            words = {4 * (1 + random.Below(30))};
        } else if (random.Chance(60)) {
            type = SCM_RIGHTS;
            words.assign(1 + random.Below(3), static_cast<std::uint32_t>(file));
        } else {
            type = SCM_CREDENTIALS;
            words = {static_cast<std::uint32_t>(::getpid()), ::getuid(), ::getgid()};
        }
        std::uint32_t length = 12 + static_cast<std::uint32_t>(words.size()) * 4;
        const std::uint32_t real = length;
        if (random.Chance(8)) {
            length = random.Below(60);
        }
        controls += Text(" [%u %u, length %u]", level, type, length);
        both.Word(kControl + used, length);
        both.Word(kControl + used + 4, level);
        both.Word(kControl + used + 8, type);
        both.Put(kControl + used + 12, words.data(), words.size() * 4);
        used += real;
    }
    const std::uint32_t control = parts == 0 ? 0 : kControl;
    const std::uint32_t form = random.Below(5);
    const std::uint32_t flags = MSG_DONTWAIT | MSG_NOSIGNAL;
    const auto ours = static_cast<std::uint32_t>(line.senders[0]);
    const auto theirs = static_cast<std::uint32_t>(line.senders[1]);
    const std::uint32_t length = random.Below(200);
    std::int32_t got = 0;
    std::int32_t want = 0;
    if (form == 0 && !named) {
        story += Text(", send(%u)", length);
        got = both.guest.Call(289, {ours, kBytes, length, flags});
        want = both.host.Call(369, {theirs, kBytes, length, flags, 0, 0});
    } else if (form <= 1) {
        story += Text(", sendto(%u, name %#x of %u)", length, name, name_length);
        got = both.guest.Call(290, {ours, kBytes, length, flags, name, name_length});
        want = both.host.Call(369, {theirs, kBytes, length, flags, name, name_length});
    } else {
        std::string pieces;
        const std::uint32_t count = Scatter(random, &pieces);
        const std::uint32_t entries = form == 4 ? 1 + random.Below(3) : 1;
        for (std::uint32_t i = 0; i < entries; ++i) {
            const std::uint32_t words[8] = {name, name_length, kPieces, count, control, used, 0, 0x5EED};
            both.Put(kHeader + i * 32, words, sizeof(words));
        }
        story += Text(", %s(%u, pieces%s, name %#x of %u, control%s)", form == 4 ? "sendmmsg" : "sendmsg", entries,
                      pieces.c_str(), name, name_length, controls.c_str());
        got = form == 4 ? both.guest.Call(374, {ours, kHeader, entries, flags}) : both.guest.Call(296, {ours, kHeader, flags});
        want = form == 4 ? both.host.Call(345, {theirs, kHeader, entries, flags}) : both.host.Call(370, {theirs, kHeader, flags});
    }
    ::close(file);
    if (got != want) {
        return story + Text(" gave %d, not %d", got, want);
    }
    for (int i = 0; i < 4; ++i) {
        const std::string our_message = Received(line.receivers[0]);
        const std::string their_message = Received(line.receivers[1]);
        if (our_message != their_message) {
            return story + ": the receiver got " + our_message + ", not " + their_message;
        }
    }
    std::memcpy(both.guest.At(kName), both.host.At(kName), sizeof(sockaddr_storage));
    const std::uint32_t at = both.Differs();
    return at == 0 ? "" : story + Text(": the memory differs at %#x", at);
}

// Who am I, who is there, who just connected: the address and its length, with
// any room for it.
std::string Addresses(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    const std::uint32_t kind = random.Below(4);
    const int family = kind == 0 ? AF_INET : kind == 1 ? AF_INET6 : AF_UNIX;
    const int listener = ::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    Line::Bind(listener, family, Text("tb32 %d ", ::getpid()) + std::string(random.Below(80), 'l'));
    ::listen(listener, 4);
    const Address there = Own(listener);
    int clients[2];
    for (int& client : clients) {
        client = ::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        ::connect(client, reinterpret_cast<const sockaddr*>(&there.bytes), there.length);
    }
    const std::uint32_t form = random.Below(4);
    const std::uint32_t name = random.Chance(15) ? 0 : kName;
    const std::uint32_t length_at = random.Chance(10) ? 0 : random.Chance(5) ? kHole - 2 : kLength;
    const std::uint32_t room = Room(random, 110);
    both.Word(kLength, room);
    const auto fd = static_cast<std::uint32_t>(random.Chance(5) ? 0 : form == 1 ? clients[0] : listener);
    std::pair<std::int32_t, std::int32_t> got;
    static const char* const kForms[] = {"getsockname", "getpeername", "accept", "accept4"};
    g_story = Text(" family %d, %s(%u, %#x, room %u at %#x)", family, kForms[form], fd, name, room, length_at);
    std::string broke;
    if (form < 2) {
        got = both.Ask(form == 0 ? 286 : 287, form == 0 ? 367 : 368, {fd, name, length_at});
        // A name that cannot be written: Linux 6.18 has written its length by
        // then, older ones have not. Both are right, any other length is not.
        if (got.first == -EFAULT && got.second == -EFAULT && name == 0 && length_at == kLength) {
            for (void* const side : {both.guest.At(kLength), both.host.At(kLength)}) {
                const std::uint32_t left = Read32(side);
                if (left != room && left != there.length) {
                    broke = Text("left the length %u, not %u or %u", left, room, there.length);
                }
            }
            both.Word(kLength, room);
        }
    } else {
        const std::uint32_t flags = form == 3 && random.Chance(50) ? SOCK_NONBLOCK | SOCK_CLOEXEC : 0;
        const std::int32_t ours = both.guest.Call(form == 2 ? 285 : 366, {fd, name, length_at, flags});
        const int descriptor = ours < 0 ? 0 : ::fcntl(ours, F_GETFD);
        const int status = ours < 0 ? 0 : ::fcntl(ours, F_GETFL);
        if (ours >= 0 && both.guest.Call(6, {std::uint32_t(ours)}) != 0) {
            broke = "the guest cannot close it";
        }
        const std::int32_t theirs = both.host.Call(364, {fd, name, length_at, flags});
        if (theirs >= 0) {
            if (ours >= 0 && (descriptor != ::fcntl(theirs, F_GETFD) || status != ::fcntl(theirs, F_GETFL))) {
                broke = "the flags are others";
            }
            ::close(theirs);
        }
        got = {ours, theirs};
        // Two callers, two ports.
        if (kind < 2 && name != 0) {
            const std::uint16_t port = 0;
            both.Put(kName + 2, &port, sizeof(port));
        }
    }
    ::close(listener);
    ::close(clients[0]);
    ::close(clients[1]);
    if (broke.empty() && got.first != got.second) {
        broke = Text("gave %d, not %d", got.first, got.second);
    }
    if (const std::uint32_t at = both.Differs(); broke.empty() && at != 0) {
        broke = Text("the memory differs at %#x", at);
    }
    return broke.empty() ? "" : g_story + ": " + broke;
}

// Options, set and read back, with the sizes a 32-bit program has for them.
std::string Options(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    struct Option {
        const char* name;
        std::uint32_t level;
        std::uint32_t number;
        std::uint32_t size;
        std::uint32_t most;  // of each word
    };
    static const std::vector<Option> kOptions = {
        {"SO_RCVTIMEO", SOL_SOCKET, 20, 8, 999999}, {"SO_SNDTIMEO", SOL_SOCKET, 21, 8, 999999},
        {"SO_RCVTIMEO", SOL_SOCKET, 20, 8, 999999}, {"SO_LINGER", SOL_SOCKET, SO_LINGER, 8, 100},
        {"SO_RCVBUF", SOL_SOCKET, SO_RCVBUF, 4, 200000}, {"SO_SNDBUF", SOL_SOCKET, SO_SNDBUF, 4, 200000},
        {"SO_KEEPALIVE", SOL_SOCKET, SO_KEEPALIVE, 4, 2}, {"SO_REUSEADDR", SOL_SOCKET, SO_REUSEADDR, 4, 2},
        {"SO_BROADCAST", SOL_SOCKET, SO_BROADCAST, 4, 2}, {"SO_TYPE", SOL_SOCKET, SO_TYPE, 4, 2},
        {"SO_ERROR", SOL_SOCKET, SO_ERROR, 4, 2}, {"SO_DOMAIN", SOL_SOCKET, SO_DOMAIN, 4, 2},
        {"SO_PEERCRED", SOL_SOCKET, SO_PEERCRED, 12, 2}, {"SO_TIMESTAMP", SOL_SOCKET, 29, 4, 2},
        {"IP_TTL", IPPROTO_IP, IP_TTL, 4, 300}, {"IP_TOS", IPPROTO_IP, IP_TOS, 4, 255},
        {"IP_MULTICAST_TTL", IPPROTO_IP, IP_MULTICAST_TTL, 1, 255}, {"IP_MULTICAST_LOOP", IPPROTO_IP, IP_MULTICAST_LOOP, 4, 2},
        {"TCP_NODELAY", IPPROTO_TCP, TCP_NODELAY, 4, 2}, {"TCP_KEEPIDLE", IPPROTO_TCP, TCP_KEEPIDLE, 4, 1000},
        {"TCP_USER_TIMEOUT", IPPROTO_TCP, TCP_USER_TIMEOUT, 4, 1000}, {"IPV6_V6ONLY", IPPROTO_IPV6, IPV6_V6ONLY, 4, 2},
        {"SO_ATTACH_FILTER", SOL_SOCKET, SO_ATTACH_FILTER, 8, 0}, {"SO_DETACH_FILTER", SOL_SOCKET, SO_DETACH_FILTER, 4, 0},
        {"MCAST_JOIN_GROUP", IPPROTO_IP, MCAST_JOIN_GROUP, 132, 0}, {"MCAST_LEAVE_GROUP", IPPROTO_IP, MCAST_LEAVE_GROUP, 132, 0},
    };
    const int family = random.Pick(std::vector<int>{AF_INET, AF_INET, AF_INET6, AF_UNIX});
    const int type = random.Chance(50) ? SOCK_STREAM : SOCK_DGRAM;
    const int ours = ::socket(family, type | SOCK_CLOEXEC, 0);
    const int theirs = ::socket(family, type | SOCK_CLOEXEC, 0);
    std::string& story = g_story;
    story = Text(" family %d type %d", family, type);
    std::string broke;
    const Option* option = nullptr;
    for (std::uint32_t step = 0; step < 6 && broke.empty(); ++step) {
        // The same option again more often than not: what was set is read back.
        if (option == nullptr || random.Chance(40)) {
            option = &random.Pick(kOptions);
        }
        const std::uint32_t size = random.Chance(75) ? option->size : random.Below(option->size + 20);
        std::int32_t got = 0;
        std::int32_t want = 0;
        if (random.Chance(50)) {
            std::uint32_t words[40] = {};
            for (std::uint32_t& word : words) {
                word = random.Chance(5) ? random.Word() : random.Below(option->most + 1);
            }
            if (option->size == 132) {
                // struct group_req: the interface, then an address of 128 bytes.
                std::memset(words, 0, sizeof(words));
                words[0] = 1;
                words[1] = AF_INET;
                words[2] = htonl(0xE9000001u + random.Below(3));
            }
            if (option->number == SO_ATTACH_FILTER && option->level == SOL_SOCKET) {
                // struct sock_fprog: one instruction, "take it all", and where it is.
                const std::uint32_t all[2] = {6, 0xFFFFFFFF};
                both.Put(kPieces, all, sizeof(all));
                words[0] = 1;
                words[1] = kPieces;
            }
            both.Put(kBytes, words, sizeof(words));
            story += Text(", set %s to {%u, %u} of %u bytes", option->name, words[0], words[1], size);
            got = both.guest.Call(294, {std::uint32_t(ours), option->level, option->number, kBytes, size});
            want = both.host.Call(366, {std::uint32_t(theirs), option->level, option->number, kBytes, size});
        } else {
            const std::uint32_t room = random.Chance(10) ? 300 : size;
            both.Word(kLength, room);
            story += Text(", get %s in %u bytes", option->name, room);
            got = both.guest.Call(295, {std::uint32_t(ours), option->level, option->number, kBytes, kLength});
            want = both.host.Call(365, {std::uint32_t(theirs), option->level, option->number, kBytes, kLength});
        }
        if (got != want) {
            broke = Text(" gave %d, not %d", got, want);
        } else if (const std::uint32_t at = both.Differs(); at != 0) {
            broke = Text(": the memory differs at %#x", at);
        }
    }
    ::close(ours);
    ::close(theirs);
    return broke.empty() ? "" : story + broke;
}

// The time a message came, in the guest's 8-byte timeval and timespec.
std::string ArrivalTime(prop::Random& random) {
    Both& both = Sides();
    both.Fill(random);
    int pair[2];
    ::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, pair);
    const bool nanoseconds = random.Chance(50);
    const std::uint32_t option = nanoseconds ? 35 : 29;
    both.Word(kBytes, 1);
    const std::int32_t set = both.guest.Call(294, {std::uint32_t(pair[0]), SOL_SOCKET, option, kBytes, 4});
    static_cast<void>(::write(pair[1], "first", 5));
    static_cast<void>(::write(pair[1], "again", 5));
    both.Word(kPieces, kBytes);
    both.Word(kPieces + 4, 100);
    std::uint32_t controls[2][16];
    std::uint32_t lengths[2];
    const std::uint32_t room = random.Chance(70) ? 60 : 12 + random.Below(30);
    const std::uint32_t words[7] = {0, 0, kPieces, 1, kControl, room, 0};
    both.Put(kHeader, words, sizeof(words));
    const std::int32_t got = both.guest.Call(297, {std::uint32_t(pair[0]), kHeader, 0});
    const std::int32_t want = both.host.Call(372, {std::uint32_t(pair[0]), kHeader, 0});
    std::memcpy(controls[0], both.guest.At(kControl), sizeof(controls[0]));
    std::memcpy(controls[1], both.host.At(kControl), sizeof(controls[1]));
    lengths[0] = Read32(both.guest.At(kHeader + 20));
    lengths[1] = Read32(both.host.At(kHeader + 20));
    ::close(pair[0]);
    ::close(pair[1]);
    const std::string told = Text(" %s, room %u:", nanoseconds ? "SO_TIMESTAMPNS" : "SO_TIMESTAMP", room);
    if (set != 0 || got != want) {
        return told + Text(" gave %d and %d, not %d", set, got, want);
    }
    if (lengths[0] != lengths[1] || std::memcmp(controls[0], controls[1], 12) != 0) {
        return told + Text(" %u bytes with a message of %u, not %u with %u", lengths[0], controls[0][0], lengths[1], controls[1][0]);
    }
    if (lengths[1] >= 20) {
        // The two came one after the other.
        const std::int64_t apart = static_cast<std::int64_t>(controls[1][3]) - controls[0][3];
        const std::uint32_t second = nanoseconds ? 1000000000 : 1000000;
        if (apart < 0 || apart > 60 || controls[0][4] >= second) {
            return told + Text(" the time is %u.%u, not %u.%u", controls[0][3], controls[0][4], controls[1][3], controls[1][4]);
        }
    }
    return "";
}

// Sockets with file names: who binds, who connects to whom, what the guest
// sees of the node and what is left when a listener is gone, as in a folder of
// the host's own. The guest's names pass the 108 bytes of sun_path by far once
// mapped; the reference's stay short, so that the kernel takes them.
struct Folder {
    std::string ours;    // the folder the guest's /g and /h are
    std::string theirs;  // the reference's, which is also the working directory
};
Folder g_names;
// A record bionic writes to logd comes out as one log line with its priority,
// tag and text, in however many pieces it was written.
std::string LogRecord(prop::Random& random) {
    Both& both = Sides();
    const auto word = [&](std::uint32_t most) {
        std::string text;
        for (std::uint32_t left = random.Below(most); left != 0; --left) {
            text += static_cast<char>(' ' + random.Below(95));
        }
        return text;
    };
    const std::uint32_t priority = 4 + random.Below(4);
    const std::string tag = word(20);
    const std::string message = word(120);
    // Main, radio, system and crash are text; events, stats and security are not.
    const std::uint32_t log = random.Below(7);
    const bool binary = log == 2 || log == 5 || log == 6;
    std::string record(11, '\0');
    record[0] = static_cast<char>(log);
    for (std::size_t i = 1; i < record.size(); ++i) {
        record[i] = static_cast<char>(random.Next());
    }
    record += static_cast<char>(priority);
    record += tag + '\0' + message;
    if (random.Chance(80)) {
        record += '\0';
    }

    const std::int32_t fd = both.guest.Call(281, {AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0});
    sockaddr_un name {};
    name.sun_family = AF_UNIX;
    std::strcpy(name.sun_path, "/dev/socket/logdw");
    std::memcpy(both.guest.At(kAfter), &name, sizeof(name));
    const std::int32_t connected = both.guest.Call(283, {std::uint32_t(fd), kAfter, sizeof(name)});

    std::memcpy(both.guest.At(kData), record.data(), record.size());
    std::vector<std::uint32_t> pieces;
    for (std::uint32_t done = 0; done < record.size();) {
        const std::uint32_t piece = random.Below(static_cast<std::uint32_t>(record.size()) - done + 1);
        pieces.insert(pieces.end(), {kData + done, piece});
        done += piece;
    }
    std::memcpy(both.guest.At(kAfter), pieces.data(), pieces.size() * 4);

    const int lines = ::memfd_create("lines", MFD_CLOEXEC);
    const int screen = ::fcntl(2, F_DUPFD_CLOEXEC, 100);
    ::dup2(lines, 2);
    const std::int32_t wrote = both.guest.Call(146, {std::uint32_t(fd), kAfter, std::uint32_t(pieces.size() / 2)});
    ::dup2(screen, 2);
    ::close(screen);
    char out[1000];
    const ssize_t length = ::pread(lines, out, sizeof(out), 0);
    ::close(lines);
    const std::int32_t closed = both.guest.Call(6, {std::uint32_t(fd)});

    // The container's own lines about the calls stand between.
    std::string got;
    for (std::string rest(out, static_cast<std::size_t>(std::max<ssize_t>(length, 0))); !rest.empty();) {
        const std::string line = rest.substr(0, rest.find('\n') + 1);
        got += line.compare(0, 9, "I/Armbat(") == 0 ? "" : line;
        rest.erase(0, line.empty() ? rest.size() : line.size());
    }
    const std::string want = binary ? "" : Text("%c/%s(%d): %s\n", "IWEE"[priority - 4], tag.empty() ? "guest" : tag.c_str(),
                                                static_cast<int>(::gettid()), message.c_str());
    if (connected != 0 || wrote != static_cast<std::int32_t>(record.size()) || closed != 0 || got != want) {
        return Text(" log %u, priority %u, tag \"%s\", text \"%s\" in %zu pieces: connect %d, writev %d, close %d, the line is \"",
                    log, priority, tag.c_str(), message.c_str(), pieces.size() / 2, connected, wrote, closed) + got + "\"";
    }
    return "";
}

std::string g_sockets;

std::string SocketNames(prop::Random& random) {
    Both& both = Sides();
    std::error_code ignored;
    for (const std::string& root : {g_names.ours, g_names.theirs}) {
        std::filesystem::remove_all(root, ignored);
        std::filesystem::create_directories(root + "/keep");
    }
    static_cast<void>(::chdir(g_names.theirs.c_str()));
    std::filesystem::remove_all(g_sockets, ignored);
    std::filesystem::create_directories(g_sockets);
    struct Listener {
        int ours;
        int theirs;
        std::string name;  // as the guest bound it
        std::string node;  // the one it holds, "" once that is removed
    };
    std::vector<Listener> listeners;
    std::string& story = g_story;
    story.clear();
    std::string broke;
    const bool stream = random.Chance(60);
    const int type = (stream ? SOCK_STREAM : SOCK_DGRAM) | SOCK_CLOEXEC | SOCK_NONBLOCK;
    static const std::vector<std::string> kNodes = {"s", "t", "keep/s", "a name of some length, as an app's own are"};
    std::string cwd;
    std::memcpy(both.guest.At(kAfter), "/g", 3);
    both.guest.Call(12, {kAfter});
    const auto put = [&](const std::string& name) {
        std::uint8_t bytes[2 + 200] = {AF_UNIX, 0};
        std::memcpy(bytes + 2, name.data(), name.size());
        std::memcpy(both.guest.At(kName), bytes, sizeof(bytes));
        // With the end of the string or without, or the whole structure.
        const std::uint32_t kind = random.Below(3);
        const auto length = static_cast<std::uint32_t>(2 + name.size());
        return kind == 0 ? length : kind == 1 ? length + 1 : std::max<std::uint32_t>(110, length);
    };
    const auto close_one = [&](std::size_t index) {
        both.guest.Call(6, {std::uint32_t(listeners[index].ours)});
        ::close(listeners[index].theirs);
        listeners.erase(listeners.begin() + static_cast<std::ptrdiff_t>(index));
    };
    const std::uint32_t steps = 3 + random.Below(12);
    for (std::uint32_t step = 0; step < steps && broke.empty(); ++step) {
        const std::string node = random.Pick(kNodes);
        std::string spelled;
        if (random.Chance(20)) {
            spelled = "keep/../";
        }
        for (const char letter : node) {
            spelled += letter;
            spelled += letter == '/' && random.Chance(20) ? "./" : "";
        }
        const std::uint32_t root = random.Below(8);
        const std::string relative = (cwd.empty() ? "" : "../") + spelled;
        const std::string name = root < 2 ? relative : (root == 2 ? "/h/" : root == 3 ? "/g//" : "/g/") + spelled;
        sockaddr_un host{};
        host.sun_family = AF_UNIX;
        std::memcpy(host.sun_path, spelled.data(), spelled.size());
        const auto* const host_address = reinterpret_cast<const sockaddr*>(&host);
        const std::uint32_t op = random.Below(12);
        if (op < 4 && listeners.size() < 6) {
            Listener one{both.guest.Call(281, {AF_UNIX, std::uint32_t(type), 0}), ::socket(AF_UNIX, type, 0), name, node};
            const std::uint32_t length = put(name);
            std::int32_t got = both.guest.Call(282, {std::uint32_t(one.ours), kName, length});
            std::int32_t want = ::bind(one.theirs, host_address, sizeof(host)) == 0 ? 0 : -errno;
            story += Text(" bind(%s) = %d;", name.c_str(), got);
            // A node nobody answers at is replaced, where a kernel refuses:
            // the guest may have removed the name in an earlier run.
            const bool held = std::any_of(listeners.begin(), listeners.end(), [&](const Listener& other) { return other.node == node; });
            if (want == -EADDRINUSE && !held) {
                ::unlink(spelled.c_str());
                want = ::bind(one.theirs, host_address, sizeof(host)) == 0 ? 0 : -errno;
            }
            listeners.push_back(one);
            if (got != want) {
                broke = Text("it should be %d", want);
            } else if (got != 0) {
                close_one(listeners.size() - 1);
            } else {
                if (stream) {
                    both.guest.Call(284, {std::uint32_t(one.ours), 5});
                    ::listen(one.theirs, 5);
                }
                const std::uint32_t room = 110;
                std::memcpy(both.guest.At(kLength), &room, 4);
                std::memset(both.guest.At(kName), 0, 200);
                both.guest.Call(286, {std::uint32_t(one.ours), kName, kLength});
                const std::string told(static_cast<const char*>(both.guest.At(kName + 2)));
                if (told != name) {
                    broke = "its own name reads " + told;
                } else if (Read32(both.guest.At(kLength)) != 2 + name.size() + 1) {
                    broke = Text("its name's length reads %u", Read32(both.guest.At(kLength)));
                }
            }
        } else if (op < 8) {
            // Connect, and see whom it reached.
            const std::int32_t ours = both.guest.Call(281, {AF_UNIX, std::uint32_t(type), 0});
            const int theirs = ::socket(AF_UNIX, type, 0);
            const std::uint32_t length = put(name);
            const std::int32_t got = both.guest.Call(283, {std::uint32_t(ours), kName, length});
            const std::int32_t want = ::connect(theirs, host_address, sizeof(host)) == 0 ? 0 : -errno;
            story += Text(" connect(%s) = %d;", name.c_str(), got);
            if (got != want) {
                broke = Text("it should be %d", want);
            } else if (got == 0) {
                static_cast<void>(::send(ours, "x", 1, MSG_DONTWAIT | MSG_NOSIGNAL));
                static_cast<void>(::send(theirs, "x", 1, MSG_DONTWAIT | MSG_NOSIGNAL));
                for (const Listener& one : listeners) {
                    int reached[2] = {0, 0};
                    for (int side = 0; side < 2; ++side) {
                        const int fd = side == 0 ? one.ours : one.theirs;
                        char byte = 0;
                        if (stream) {
                            const int peer = ::accept(fd, nullptr, nullptr);
                            reached[side] = peer >= 0;
                            ::close(peer);
                        } else {
                            reached[side] = ::recv(fd, &byte, 1, MSG_DONTWAIT) == 1;
                        }
                    }
                    if (broke.empty() && reached[0] != reached[1]) {
                        broke = "it " + std::string(reached[0] != 0 ? "reached" : "did not reach") + " the one bound to " + one.name;
                    }
                }
            }
            both.guest.Call(6, {std::uint32_t(ours)});
            ::close(theirs);
        } else if (op == 8 && !listeners.empty()) {
            const std::size_t index = random.Below(static_cast<std::uint32_t>(listeners.size()));
            story += " close(" + listeners[index].name + ");";
            close_one(index);
        } else if (op == 9) {
            cwd = cwd.empty() ? "keep" : "";
            const std::string folder = "/g/" + cwd;
            std::memcpy(both.guest.At(kAfter), folder.c_str(), folder.size() + 1);
            both.guest.Call(12, {kAfter});
            story += " chdir(" + folder + ");";
        } else if (op == 10) {
            std::memcpy(both.guest.At(kAfter), name.c_str(), name.size() + 1);
            const std::int32_t got = both.guest.Call(10, {kAfter});
            const std::int32_t want = ::unlink(spelled.c_str()) == 0 ? 0 : -errno;
            story += Text(" unlink(%s) = %d;", name.c_str(), got);
            for (Listener& one : listeners) {
                one.node = one.node == node ? "" : one.node;
            }
            broke = got == want ? "" : Text("it should be %d", want);
        } else {
            std::memcpy(both.guest.At(kAfter), name.c_str(), name.size() + 1);
            const std::int32_t got = both.guest.Call(196, {kAfter, kBytes});
            struct stat status {};
            const std::int32_t want = ::lstat(spelled.c_str(), &status) == 0 ? 0 : -errno;
            const std::uint32_t mode = got == 0 ? Read32(both.guest.At(kBytes + 16)) & S_IFMT : 0;
            story += Text(" lstat(%s) = %d, %o;", name.c_str(), got, mode);
            broke = got != want                          ? Text("it should be %d", want)
                    : got == 0 && mode != (status.st_mode & S_IFMT) ? "that is no socket"
                                                                    : "";
        }
    }
    while (!listeners.empty()) {
        close_one(listeners.size() - 1);
    }
    for (const std::string& node : kNodes) {
        const std::string name = "/g/" + node;
        std::memcpy(both.guest.At(kAfter), name.c_str(), name.size() + 1);
        both.guest.Call(10, {kAfter});
    }
    return broke.empty() ? "" : story + " " + broke;
}

}  // namespace

int main(int argc, char** argv) {
    g_folder = std::filesystem::absolute(argc > 1 ? argv[1] : ".").lexically_normal().string();
    // A folder deep enough that no name in it fits a socket address.
    g_names.ours = g_folder + "/" + std::string(100, 'g');
    g_names.theirs = g_folder + "/reference";
    std::filesystem::create_directories(g_names.theirs);
    static_cast<void>(::chdir(g_names.theirs.c_str()));
    if (Sides().host.Ready()) {
        prop::Check("receiving", 2000, Receives);
        prop::Check("sending", 2000, Sends);
        prop::Check("socket addresses", 2000, Addresses);
        prop::Check("socket options", 2000, Options);
        prop::Check("arrival times", 300, ArrivalTime);
    } else {
        std::printf("SKIP the calls compared with a 32-bit program's: this kernel runs none\n");
    }
    armbat::GuestKernel& kernel = Sides().guest.Kernel();
    kernel.SetPathMapper([](const std::string& path) {
        const bool guest = path.compare(0, 2, "/g") == 0 || path.compare(0, 2, "/h") == 0;
        return guest && (path.size() == 2 || path[2] == '/') ? g_names.ours + path.substr(2) : path;
    });
    // As the container's own socket folder, its path must fit a socket address.
    char sockets[] = "/tmp/tb32-sockets-XXXXXX";
    g_sockets = ::mkdtemp(sockets);
    kernel.SetSocketDirectory(g_sockets);
    prop::Check("log records", 2000, LogRecord);
    prop::Check("socket names", 1000, SocketNames);
    std::filesystem::remove_all(g_sockets);
    return prop::Finish();
}

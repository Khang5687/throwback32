// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-network-off`: SetGuestNetworkOff, the native half of a game's "Play
// offline" switch. The guest's own system calls are made on a GuestKernel: off,
// each one answers what the host answers; on, a name is not found and an
// address outside this phone is unreachable, while loopback keeps working.
//
// One "PASS|FAIL <name> <detail>" line per check; the exit status is 0 only
// when nothing failed. Needs no network: 192.0.2.1 is TEST-NET-1.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"

namespace {

constexpr std::uint32_t kSysSocket = 281;
constexpr std::uint32_t kSysConnect = 283;
constexpr std::uint32_t kSysSendto = 290;
constexpr std::uint32_t kSysSendmsg = 296;
constexpr std::uint32_t kResolve = 0x0f0000 + 0x101;

constexpr std::uint32_t kHaltInstruction = 0xefffffff;  // svc #0xffffff ends the run
constexpr std::uint32_t kTrap = 0x00010000;
constexpr std::uint32_t kCode = 0x00011000;
constexpr std::uint32_t kStackTop = 0x00013000;
constexpr std::uint32_t kData = 0x00100000;
constexpr std::uint32_t kAddress = kData;
constexpr std::uint32_t kText = kData + 0x100;
constexpr std::uint32_t kMessage = kData + 0x200;
constexpr std::uint32_t kRegisters = kData + 0x300;
constexpr std::uint32_t kAnswer = kData + 0x400;

// r0 points at the call's r0-r7.
constexpr std::uint32_t kSyscall[] = {
    0xe92d40f0,  // push {r4-r7, lr}
    0xe89000ff,  // ldm r0, {r0-r7}
    0xef000000,  // svc #0
    0xe8bd80f0,  // pop {r4-r7, pc}
};

int g_fails = 0;

void Check(const char* name, bool ok, long long got) {
    std::printf("%s %s %lld\n", ok ? "PASS" : "FAIL", name, got);
    g_fails += ok ? 0 : 1;
}

sockaddr_in Ipv4(const char* text, std::uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::inet_pton(AF_INET, text, &address.sin_addr);
    return address;
}

sockaddr_in6 Ipv6(const char* text, std::uint16_t port) {
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_port = htons(port);
    ::inet_pton(AF_INET6, text, &address.sin6_addr);
    return address;
}

class Guest {
public:
    Guest() : arena_(0x10000000), machine_(arena_), kernel_(machine_, arena_) {
        ok_ = arena_.Ok() && arena_.Map(kTrap, 0x1000) &&
              arena_.Map(kCode, kStackTop - kCode) && arena_.Map(kData, 0x1000) &&
              kernel_.Prepare(&error_);
        if (ok_) {
            std::memcpy(arena_.Ptr(kTrap), &kHaltInstruction, sizeof(kHaltInstruction));
            std::memcpy(arena_.Ptr(kCode), kSyscall, sizeof(kSyscall));
            machine_.SetSp(kStackTop);
            machine_.SetReturnTrap(kTrap);
        }
    }
    bool Ok() const { return ok_; }

    std::int32_t Call(std::uint32_t number, std::uint32_t a = 0, std::uint32_t b = 0,
                      std::uint32_t c = 0, std::uint32_t d = 0, std::uint32_t e = 0,
                      std::uint32_t f = 0) {
        const std::uint32_t registers[8] = {a, b, c, d, e, f, 0, number};
        std::memcpy(arena_.Ptr(kRegisters), registers, sizeof(registers));
        return static_cast<std::int32_t>(machine_.CallFunction(kCode, {kRegisters}));
    }

    // Each of these opens its own socket, so nothing leaves this computer
    // but, with the switch off, one empty datagram to TEST-NET.
    template <typename Address>
    std::int32_t Connect(const Address& address, int type = SOCK_DGRAM) {
        const int fd = Call(kSysSocket, address_family(address), type | SOCK_CLOEXEC, 0);
        std::memcpy(arena_.Ptr(kAddress), &address, sizeof(address));
        const std::int32_t result = Call(kSysConnect, fd, kAddress, sizeof(address));
        ::close(fd);
        return result;
    }

    template <typename Address>
    std::int32_t SendTo(const Address& address) {
        const int fd = Call(kSysSocket, address_family(address), SOCK_DGRAM | SOCK_CLOEXEC, 0);
        std::memcpy(arena_.Ptr(kAddress), &address, sizeof(address));
        const std::int32_t result =
            Call(kSysSendto, fd, kText, 0, 0, kAddress, sizeof(address));
        ::close(fd);
        return result;
    }

    template <typename Address>
    std::int32_t SendMessage(const Address& address) {
        const int fd = Call(kSysSocket, address_family(address), SOCK_DGRAM | SOCK_CLOEXEC, 0);
        std::memcpy(arena_.Ptr(kAddress), &address, sizeof(address));
        const std::uint32_t message[7] = {kAddress, sizeof(address), 0, 0, 0, 0, 0};
        std::memcpy(arena_.Ptr(kMessage), message, sizeof(message));
        const std::int32_t result = Call(kSysSendmsg, fd, kMessage, 0);
        ::close(fd);
        return result;
    }

    std::int32_t Resolve(const std::string& name) {
        std::memcpy(arena_.Ptr(kText), name.c_str(), name.size() + 1);
        return Call(kResolve, kText, kAnswer, 0x400);
    }

private:
    template <typename Address>
    static int address_family(const Address& address) {
        return reinterpret_cast<const sockaddr&>(address).sa_family;
    }

    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    armbat::GuestKernel kernel_;
    std::string error_;
    bool ok_ = false;
};

// What the host itself answers for the same connect.
std::int32_t HostConnect(const sockaddr_in& address) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    const int result = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
    const int error = errno;
    ::close(fd);
    return result == 0 ? 0 : -error;
}

}  // namespace

int main() {
    Guest guest;
    if (!guest.Ok()) {
        std::puts("FAIL guest 0");
        return 1;
    }

    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in local = Ipv4("127.0.0.1", 0);
    socklen_t length = sizeof(local);
    if (::bind(listener, reinterpret_cast<const sockaddr*>(&local), length) != 0 ||
        ::listen(listener, 4) != 0 ||
        ::getsockname(listener, reinterpret_cast<sockaddr*>(&local), &length) != 0) {
        std::puts("FAIL listener 0");
        return 1;
    }
    const sockaddr_in outside = Ipv4("192.0.2.1", 9);
    const std::int32_t host = HostConnect(outside);
    if (host != 0) {
        std::printf("SKIP this computer has no route out (%d): only the switch's own answers count\n",
                    host);
    }

    // Off, as for every game the user did not switch.
    std::int32_t got = guest.Connect(outside);
    Check("off.connect", got == host, got);
    got = guest.Resolve("localhost");
    Check("off.localhost", got > 0, got);
    got = guest.Connect(local, SOCK_STREAM);
    Check("off.loopback", got == 0, got);

    armbat::SetGuestNetworkOff(true);
    got = guest.Connect(outside);
    Check("on.connect", got == -ENETUNREACH, got);
    got = guest.Connect(outside, SOCK_STREAM);
    Check("on.connect_tcp", got == -ENETUNREACH, got);
    got = guest.SendTo(outside);
    Check("on.sendto", got == -ENETUNREACH, got);
    got = guest.SendMessage(outside);
    Check("on.sendmsg", got == -ENETUNREACH, got);
    got = guest.Connect(Ipv6("2001:db8::1", 9));
    Check("on.ipv6", got == -ENETUNREACH, got);
    got = guest.Connect(Ipv6("::ffff:192.0.2.1", 9));
    Check("on.ipv4_in_ipv6", got == -ENETUNREACH, got);
    got = guest.Resolve("eve.gameloft.com");
    Check("on.name", got == -EHOSTUNREACH, got);
    got = guest.Resolve("localhost");
    Check("on.localhost", got > 0, got);
    got = guest.Connect(local, SOCK_STREAM);
    Check("on.loopback", got == 0, got);
    sockaddr_in6 mapped = Ipv6("::ffff:127.0.0.1", ntohs(local.sin_port));
    got = guest.Connect(mapped);
    Check("on.loopback_in_ipv6", got == 0, got);

    armbat::SetGuestNetworkOff(false);
    got = guest.Connect(outside);
    Check("off_again.connect", got == host, got);

    ::close(listener);
    std::printf("DONE fails=%d\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}

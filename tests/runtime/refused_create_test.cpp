// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-refused-create`: SetGuestRefusedCreateHandler, which the root module
// uses to get a game into its own folder on shared storage. The guest's own
// system calls are made on a GuestKernel, in a folder with no write access that
// stands in for one Android refuses.
//
// One "PASS|FAIL <name> <detail>" line per check; the exit status is 0 only
// when nothing failed. Not for root, which nothing refuses.

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_kernel.h"

namespace {

constexpr std::uint32_t kSysOpen = 5;
constexpr std::uint32_t kSysMkdir = 39;
constexpr std::uint32_t kSysOpenat = 322;
constexpr std::uint32_t kSysMkdirat = 323;
constexpr std::uint32_t kGuestCreate = 0101;  // O_CREAT | O_WRONLY

constexpr std::uint32_t kHaltInstruction = 0xefffffff;  // svc #0xffffff ends the run
constexpr std::uint32_t kTrap = 0x00010000;
constexpr std::uint32_t kCode = 0x00011000;
constexpr std::uint32_t kStackTop = 0x00013000;
constexpr std::uint32_t kText = 0x00100000;
constexpr std::uint32_t kRegisters = kText + 0x800;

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

class Guest {
public:
    Guest() : arena_(0x10000000), machine_(arena_), kernel_(machine_, arena_) {
        ok_ = arena_.Ok() && arena_.Map(kTrap, 0x1000) &&
              arena_.Map(kCode, kStackTop - kCode) && arena_.Map(kText, 0x1000) &&
              kernel_.Prepare(&error_);
        if (ok_) {
            std::memcpy(arena_.Ptr(kTrap), &kHaltInstruction, sizeof(kHaltInstruction));
            std::memcpy(arena_.Ptr(kCode), kSyscall, sizeof(kSyscall));
            machine_.SetSp(kStackTop);
            machine_.SetReturnTrap(kTrap);
        }
    }
    bool Ok() const { return ok_; }

    std::int32_t Call(std::uint32_t number, std::uint32_t a, std::uint32_t b = 0,
                      std::uint32_t c = 0, std::uint32_t d = 0) {
        const std::uint32_t registers[8] = {a, b, c, d, 0, 0, 0, number};
        std::memcpy(arena_.Ptr(kRegisters), registers, sizeof(registers));
        return static_cast<std::int32_t>(machine_.CallFunction(kCode, {kRegisters}));
    }

    std::uint32_t Text(const std::string& text) {
        std::memcpy(arena_.Ptr(kText), text.c_str(), text.size() + 1);
        return kText;
    }

private:
    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    armbat::GuestKernel kernel_;
    std::string error_;
    bool ok_ = false;
};

std::string g_locked;  // the folder nothing may be made in
std::string g_seen;    // the path the handler got last
int g_calls = 0;
bool g_allow = false;  // whether the handler gets the access

void Handler(const std::string& path, const std::function<bool()>& retry) {
    ++g_calls;
    g_seen = path;
    if (retry()) {  // still refused
        g_fails += 1;
    }
    if (g_allow) {
        ::chmod(g_locked.c_str(), 0700);
        retry();
        retry();  // once it worked, the call is not made again
        ::chmod(g_locked.c_str(), 0500);
    }
}

}  // namespace

int main() {
    Guest guest;
    char folder[] = "/tmp/tb32-refused-XXXXXX";
    if (!guest.Ok() || ::mkdtemp(folder) == nullptr) {
        std::puts("FAIL guest 0");
        return 1;
    }
    g_locked = std::string(folder) + "/locked";
    ::mkdir(g_locked.c_str(), 0500);
    const std::string made = g_locked + "/world";
    const auto at = static_cast<std::uint32_t>(::open(g_locked.c_str(), O_RDONLY | O_DIRECTORY));

    std::int32_t got = guest.Call(kSysMkdir, guest.Text(made), 0700);
    Check("unwatched.mkdir", got == -EACCES && g_calls == 0, got);

    armbat::SetGuestRefusedCreateHandler(&Handler);
    got = guest.Call(kSysMkdir, guest.Text(made), 0700);
    Check("refused.mkdir", got == -EACCES && g_calls == 1 && g_seen == made, got);
    got = guest.Call(kSysOpen, guest.Text(made), kGuestCreate, 0600);
    Check("refused.open", got == -EACCES && g_calls == 2 && g_seen == made, got);
    got = guest.Call(kSysOpen, guest.Text(made), O_RDONLY);
    Check("not_a_create", got == -EACCES || got == -ENOENT, got);
    Check("not_a_create.unseen", g_calls == 2, g_calls);
    got = guest.Call(kSysMkdir, guest.Text(std::string(folder) + "/no/such"), 0700);
    Check("missing_folder", got == -ENOENT && g_calls == 2, got);

    g_allow = true;
    got = guest.Call(kSysMkdir, guest.Text(made), 0700);
    struct stat status {};
    Check("granted.mkdir", got == 0 && g_calls == 3 && ::stat(made.c_str(), &status) == 0, got);
    ::chmod(g_locked.c_str(), 0700);
    ::rmdir(made.c_str());
    ::chmod(g_locked.c_str(), 0500);
    got = guest.Call(kSysOpenat, at, guest.Text("save.dat"), kGuestCreate | O_EXCL, 0600);
    Check("granted.openat", got >= 0 && g_calls == 4 && g_seen == g_locked + "/save.dat", got);
    got = guest.Call(kSysMkdirat, at, guest.Text("maps"), 0700);
    Check("granted.mkdirat", got == 0 && g_calls == 5 && g_seen == g_locked + "/maps", got);

    ::chmod(g_locked.c_str(), 0700);
    std::filesystem::remove_all(folder);
    return g_fails == 0 ? 0 : 1;
}

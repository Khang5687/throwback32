// Modified for Throwback32: a SIGBUS on an address inside the guest arena (a shared file mapping whose file shrank under it) is reported as the guest's fault, in the "guest killed by signal" form, instead of as a container crash. The fatal report names the crashing thread's own guest machine (the one running on it, cloned and attached threads included) with its tid, registers and stack words.
// Also: a fatal end leaves a crash record for the app (SetCrashRecord): signal, fault address, guest registers, guest frames as library and offset, and the last log lines; the host's own SIGABRT and SIGTRAP are recorded too and then go to the platform's handler as before.
#include "armbat/crash_handler.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <jni.h>
#include <link.h>
#include <time.h>
#include <unistd.h>
#include <ucontext.h>
#include <unwind.h>
#include <dirent.h>
#include <dlfcn.h>

#include <android/log.h>

#include "armbat/log.h"

#include "armbat/a32_machine.h"

namespace armbat {
namespace {

A32Machine* g_machine = nullptr;
thread_local A32Machine* t_machine = nullptr;
// The crashing thread's own machine: the one running guest code on this host
// thread (set for every thread that runs any, clone()d and attached ones
// included), else the one this thread registered, else the process's.
A32Machine* CurrentMachine() {
    if (A32Machine* running = CurrentGuestMachine(); running != nullptr) {
        return running;
    }
    return t_machine != nullptr ? t_machine : g_machine;
}

// The guest arena, so a fault address can be told apart from the container's.
std::atomic<std::uintptr_t> g_arena_base{0};
std::atomic<std::uint64_t> g_arena_size{0};

char* AppendText(char* out, const char* text) {
    while (*text != '\0') {
        *out++ = *text++;
    }
    return out;
}

char* AppendHex(char* out, std::uintptr_t value) {
    static const char kDigits[] = "0123456789abcdef";
    *out++ = '0';
    *out++ = 'x';
    char digits[16];
    int count = 0;
    do {
        digits[count++] = kDigits[value & 0xF];
        value >>= 4;
    } while (value != 0);
    while (count > 0) {
        *out++ = digits[--count];
    }
    return out;
}

char* AppendDec(char* out, std::uintptr_t value) {
    char digits[20];
    int count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (count > 0) {
        *out++ = digits[--count];
    }
    return out;
}

std::uintptr_t HostPc(const void* context) {
    const auto* uc = static_cast<const ucontext_t*>(context);
#if defined(__aarch64__)
    return static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
#elif defined(__x86_64__)
    return static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
#endif
}

// --- the crash record (SetCrashRecord) ---------------------------------------
//
// Written while the process is dying, from a signal handler or from the guest
// thread that ends it: no allocation, no lock, and every buffer below is static.

char g_record_path[512];
std::atomic<bool> g_record_armed{false};

// The one thread that writes the record; 0 until there is one.
std::atomic<int> g_record_writer{0};
std::atomic<bool> g_record_done{false};

int g_record_fd = -1;
char g_record_buffer[8192];
std::size_t g_record_used = 0;

// The image this code is in, so a host pc says more than an address that is
// different in every process.
std::uintptr_t g_image_start = 0;
std::uintptr_t g_image_end = 0;

void RecordFlush() {
    std::size_t offset = 0;
    while (offset < g_record_used) {
        const ssize_t written =
            ::write(g_record_fd, g_record_buffer + offset, g_record_used - offset);
        if (written > 0) {
            offset += static_cast<std::size_t>(written);
        } else if (written == 0 || errno != EINTR) {
            break;  // a full disk: the report is made from what is there
        }
    }
    g_record_used = 0;
}

void RecordBytes(const char* data, std::size_t length) {
    while (length > 0) {
        const std::size_t part = std::min(length, sizeof(g_record_buffer) - g_record_used);
        std::memcpy(g_record_buffer + g_record_used, data, part);
        g_record_used += part;
        data += part;
        length -= part;
        if (g_record_used == sizeof(g_record_buffer)) {
            RecordFlush();
        }
    }
}

void RecordText(const char* text) { RecordBytes(text, std::strlen(text)); }

void RecordDec(std::uint64_t value) {
    char digits[20];
    RecordBytes(digits, static_cast<std::size_t>(AppendDec(digits, value) - digits));
}

void RecordHex(std::uint64_t value) {
    char digits[18];
    RecordBytes(digits, static_cast<std::size_t>(AppendHex(digits, value) - digits));
}

// Eight digits, as guest registers and addresses are written everywhere else.
void RecordWord(std::uint32_t value) {
    static const char kDigits[] = "0123456789abcdef";
    char digits[8];
    for (int index = 0; index < 8; ++index) {
        digits[index] = kDigits[(value >> (28 - index * 4)) & 0xF];
    }
    RecordBytes(digits, sizeof(digits));
}

// A name from the guest or the platform as one word: it can hold anything.
void RecordName(const char* name) {
    for (; *name != '\0'; ++name) {
        const char c = *name;
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || std::strchr("._+-#:", c) != nullptr;
        RecordBytes(plain ? &c : "_", 1);
    }
}

// A library in guest memory, found by its own ELF header. The module list
// (guest_modules.h) names it by file, but reading that takes a lock and
// allocates, and the thread that crashed may be the one holding the lock.
struct GuestImage {
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    char name[64] = {};
};
GuestImage g_images[24];
int g_image_count = 0;

constexpr std::uint32_t kGuestPage = 0x1000;
// How far below an address its library's header is looked for: twice the
// largest library seen (libxul.so, 100 MB).
constexpr std::uint32_t kImageSearchPages = 200u * 1024 * 1024 / kGuestPage;

std::uint32_t GuestWord(const A32Machine& machine, std::uint32_t address) {
    std::uint32_t value = 0;
    (void)machine.ReadGuestWord(address, &value);
    return value;
}

// Fills `image` from the ELF header at `start`; false when no segment of it
// covers `address`.
bool ReadGuestImage(const A32Machine& machine, std::uint32_t start, std::uint32_t address,
                    GuestImage& image) {
    constexpr std::uint32_t kPtLoad = 1;
    constexpr std::uint32_t kPtDynamic = 2;
    constexpr std::uint32_t kDtStrtab = 5;
    constexpr std::uint32_t kDtSoname = 14;
    const std::uint32_t headers = start + GuestWord(machine, start + 28);  // e_phoff
    const std::uint32_t count = GuestWord(machine, start + 44) & 0xffff;   // e_phnum
    std::uint32_t low = UINT32_MAX;
    std::uint32_t high = 0;
    std::uint32_t dynamic = 0;
    for (std::uint32_t index = 0; index < std::min(count, 32u); ++index) {
        const std::uint32_t header = headers + index * 32;
        const std::uint32_t type = GuestWord(machine, header);
        const std::uint32_t vaddr = GuestWord(machine, header + 8);
        if (type == kPtLoad) {
            low = std::min(low, vaddr & ~(kGuestPage - 1));
            high = std::max(high, vaddr + GuestWord(machine, header + 20));  // p_memsz
        } else if (type == kPtDynamic) {
            dynamic = vaddr;
        }
    }
    if (low >= high || address - start >= high - low) {
        return false;
    }
    image.start = start;
    image.end = start + (high - low);
    const std::uint32_t bias = start - low;
    std::uint32_t strings = 0;
    std::uint32_t soname = 0;
    for (std::uint32_t entry = 0; dynamic != 0 && entry < 128; ++entry) {
        const std::uint32_t tag = GuestWord(machine, bias + dynamic + entry * 8);
        const std::uint32_t value = GuestWord(machine, bias + dynamic + entry * 8 + 4);
        if (tag == 0) {
            break;
        }
        if (tag == kDtStrtab) {
            strings = value;
        } else if (tag == kDtSoname) {
            soname = value;
        }
    }
    image.name[0] = '\0';
    if (strings != 0 && soname != 0) {
        // By aligned words: the name may end with the library's last byte, and
        // a word that crosses into unmapped memory cannot be read.
        for (std::uint32_t at = 0; at + 1 < sizeof(image.name); ++at) {
            const std::uint32_t address = bias + strings + soname + at;
            const std::uint32_t word = GuestWord(machine, address & ~3u);
            image.name[at] = static_cast<char>(word >> (8 * (address & 3)));
            image.name[at + 1] = '\0';
            if (image.name[at] == '\0') {
                break;
            }
        }
    }
    if (image.name[0] == '\0') {
        *AppendHex(AppendText(image.name, "library-at-"), start) = '\0';
    }
    return true;
}

const GuestImage* ImageOf(const A32Machine& machine, std::uint32_t address) {
    for (int index = 0; index < g_image_count; ++index) {
        if (address >= g_images[index].start && address < g_images[index].end) {
            return &g_images[index];
        }
    }
    if (g_image_count == static_cast<int>(std::size(g_images))) {
        return nullptr;
    }
    std::uint32_t page = address & ~(kGuestPage - 1);
    for (std::uint32_t step = 0; step < kImageSearchPages && page != 0;
         ++step, page -= kGuestPage) {
        constexpr std::uint32_t kElfMagic = 0x464c457f;
        if (GuestWord(machine, page) == kElfMagic &&
            ReadGuestImage(machine, page, address, g_images[g_image_count])) {
            return &g_images[g_image_count++];
        }
    }
    return nullptr;
}

// Whether the instruction in front of a return address is a call: what tells a
// frame's return address from any other pointer it holds.
bool FollowsCall(const A32Machine& machine, std::uint32_t address) {
    std::uint32_t before = 0;
    if ((address & 1) != 0) {
        if (!machine.ReadGuestWord((address & ~1u) - 4, &before)) {
            return false;
        }
        const std::uint32_t first = before & 0xffff;
        const std::uint32_t second = before >> 16;
        return ((first & 0xf800) == 0xf000 && (second & 0xc000) == 0xc000) ||  // bl, blx label
               (second & 0xff87) == 0x4780;                                    // blx register
    }
    if ((address & 3) != 0 || !machine.ReadGuestWord(address - 4, &before)) {
        return false;
    }
    return (before & 0x0f000000) == 0x0b000000 ||  // bl
           (before & 0xfe000000) == 0xfa000000 ||  // blx label
           (before & 0x0ffffff0) == 0x012fff30;    // blx register
}

void RecordFrame(const GuestImage* image, std::uint32_t address) {
    RecordText("frame ");
    if (image != nullptr) {
        RecordName(image->name);
        RecordText("+");
        RecordHex(address - image->start);
    } else {
        RecordText("0x");
        RecordWord(address);
    }
    RecordText("\n");
}

// The pc, the caller in lr, and then every return address on the stack.
void RecordFrames(const A32Machine& machine, const std::array<std::uint32_t, 16>& regs) {
    constexpr int kFrames = 32;
    constexpr std::uint32_t kStackBytes = 0x2000;
    // A thread that ran out of stack has its sp in the guard below it.
    constexpr std::uint32_t kGuardBytes = 0x20000;
    RecordFrame(ImageOf(machine, regs[15]), regs[15]);
    int frames = 1;
    std::uint32_t previous = 0;
    const auto take = [&](std::uint32_t address) {
        if (address == previous || !FollowsCall(machine, address)) {
            return;
        }
        if (const GuestImage* const image = ImageOf(machine, address & ~1u); image != nullptr) {
            // With its Thumb bit, as the log's "guest killed" line has it:
            // the app takes the symbol from there.
            RecordFrame(image, address);
            previous = address;
            ++frames;
        }
    };
    take(regs[14]);
    std::uint32_t address = regs[13] & ~3u;
    std::uint32_t skipped = 0;
    for (std::uint32_t read = 0; read < kStackBytes && frames < kFrames;) {
        std::uint32_t word = 0;
        if (machine.ReadGuestWord(address, &word)) {
            take(word);
            address += 4;
            read += 4;
        } else if (read == 0 && skipped < kGuardBytes) {
            const std::uint32_t next = (address | (kGuestPage - 1)) + 1;
            skipped += next - address;
            address = next;
        } else {
            break;
        }
    }
}

// The guard below a thread's stack: the fault is just below the stack pointer,
// or the stack pointer itself has left the stack (a large frame).
bool StackOverflow(const A32Machine& machine, const GuestCrash& crash) {
    const std::uint32_t sp = crash.regs[13];
    std::uint32_t word = 0;
    return crash.fault_signal == SIGSEGV && sp != 0 &&
           !machine.ReadGuestWord(crash.fault_address & ~3u, &word) &&
           (crash.fault_address - (sp - kGuestPage) <= kGuestPage ||
            (!machine.ReadGuestWord(sp & ~3u, &word) &&
             crash.fault_address - (sp - 0x20000) <= 0x40000));
}

// Opens the record for this thread; false when there is none to write, or
// another thread has it. That one is then given the time to finish: the caller
// ends the process.
bool RecordBegin() {
    if (!g_record_armed.load(std::memory_order_acquire)) {
        return false;
    }
    const int self = static_cast<int>(::syscall(SYS_gettid));
    int writer = 0;
    if (!g_record_writer.compare_exchange_strong(writer, self)) {
        for (int tries = 0; writer != self && !g_record_done.load() && tries < 200; ++tries) {
            const timespec wait{0, 10'000'000};
            ::nanosleep(&wait, nullptr);
        }
        return false;
    }
    constexpr int kFlags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
    g_record_fd = ::open(g_record_path, kFlags, 0600);
    if (g_record_fd < 0 && errno == EMFILE) {
        // Out of descriptors, which may well be the crash: a dying process has
        // no more use for its stdin.
        ::close(0);
        g_record_fd = ::open(g_record_path, kFlags, 0600);
    }
    if (g_record_fd < 0) {
        g_record_done.store(true);
        return false;
    }
    return true;
}

// Everything up to the frames; `kind` is "guest" or "host".
void RecordHead(const char* kind, int signal) {
    timespec now{};
    ::clock_gettime(CLOCK_REALTIME, &now);
    char thread[17] = {};
    ::prctl(PR_GET_NAME, thread, 0, 0, 0);
    RecordText("throwback32-crash 1\npid ");
    RecordDec(static_cast<std::uint64_t>(::getpid()));
    RecordText("\ntid ");
    RecordDec(static_cast<std::uint64_t>(::syscall(SYS_gettid)));
    RecordText("\ntime ");
    RecordDec(static_cast<std::uint64_t>(now.tv_sec) * 1000 +
              static_cast<std::uint64_t>(now.tv_nsec) / 1'000'000);
    RecordText("\nthread ");
    RecordName(thread);
    RecordText("\nkind ");
    RecordText(kind);
    RecordText("\nsignal ");
    RecordDec(static_cast<std::uint64_t>(signal));
    RecordText("\n");
}

void RecordRegisters(const std::array<std::uint32_t, 16>& regs) {
    RecordText("regs");
    for (const std::uint32_t value : regs) {
        RecordText(" ");
        RecordWord(value);
    }
}

// The log and the end. What came before is in the file by then: reading the
// log's ring is the least certain part.
void RecordLogAndEnd() {
    constexpr std::uint32_t kLines = 300;
    RecordText("log\n");
    RecordFlush();
    LogLastLines(kLines, &RecordBytes);
    RecordText("end\n");
    RecordFlush();
    ::close(g_record_fd);
    g_record_done.store(true);
}

// A crash of the container's own code: the guest is where its last block began.
void WriteHostCrash(int signal, std::uintptr_t pc, std::uintptr_t address) {
    if (!RecordBegin()) {
        return;
    }
    RecordHead("host", signal);
    RecordText("host ");
    if (pc >= g_image_start && pc < g_image_end) {
        RecordText("libarmbat_jni.so+");
        RecordHex(pc - g_image_start);
    } else {
        RecordHex(pc);
    }
    RecordText(" ");
    RecordHex(address);
    RecordText("\n");
    if (const A32Machine* const machine = CurrentMachine(); machine != nullptr) {
        std::array<std::uint32_t, 16> regs{};
        for (std::size_t index = 0; index < regs.size(); ++index) {
            regs[index] = machine->Reg(index);
        }
        RecordRegisters(regs);
        RecordText("\n");
        RecordFlush();
        RecordFrames(*machine, regs);
    }
    RecordLogAndEnd();
}

// The host signals the platform keeps handling itself: abort() in ART, libc or
// a driver, and a trap instruction. The record is written, then the action that
// was there before runs, so the tombstone and the exit record are what they
// always were.
struct ChainedSignal {
    int signal;
    struct sigaction previous;
};
ChainedSignal g_chained[] = {{SIGABRT, {}}, {SIGTRAP, {}}};

void ChainedHandler(int signal, siginfo_t* info, void* context) {
    WriteHostCrash(signal, HostPc(context), 0);
    for (const ChainedSignal& chained : g_chained) {
        if (chained.signal != signal || chained.previous.sa_handler == SIG_IGN) {
            continue;
        }
        if (chained.previous.sa_handler == SIG_DFL) {
            ::signal(signal, SIG_DFL);
            ::raise(signal);
        } else if ((chained.previous.sa_flags & SA_SIGINFO) != 0) {
            chained.previous.sa_sigaction(signal, info, context);
        } else {
            chained.previous.sa_handler(signal);
        }
    }
}

int FindOwnImage(dl_phdr_info* info, std::size_t, void* argument) {
    const auto self = reinterpret_cast<std::uintptr_t>(argument);
    std::uintptr_t end = 0;
    bool found = false;
    for (int index = 0; index < info->dlpi_phnum; ++index) {
        const auto& header = info->dlpi_phdr[index];
        if (header.p_type == PT_LOAD) {
            const std::uintptr_t start = info->dlpi_addr + header.p_vaddr;
            end = std::max<std::uintptr_t>(end, start + header.p_memsz);
            found = found || (self >= start && self < start + header.p_memsz);
        }
    }
    if (found) {
        g_image_start = info->dlpi_addr;
        g_image_end = end;
    }
    return found ? 1 : 0;
}

void Handler(int signal, siginfo_t* info, void* context) {
    const std::uintptr_t pc = HostPc(context);
    const std::uintptr_t address =
        reinterpret_cast<std::uintptr_t>(info != nullptr ? info->si_addr : nullptr);
    const std::uintptr_t arena_base = g_arena_base.load(std::memory_order_relaxed);
    const std::uint64_t arena_size = g_arena_size.load(std::memory_order_relaxed);

    A32Machine* const machine = CurrentMachine();
    const bool guest_bus = signal == SIGBUS && arena_base != 0 && address >= arena_base &&
                           address - arena_base < arena_size;
    if (guest_bus && machine != nullptr) {
        GuestCrash crash;
        crash.signal = signal;
        for (std::size_t index = 0; index < crash.regs.size(); ++index) {
            crash.regs[index] = machine->Reg(index);
        }
        crash.fault_signal = signal;
        crash.fault_code = info->si_code;
        crash.fault_address = static_cast<std::uint32_t>(address - arena_base);
        WriteGuestCrash(*machine, crash);
    } else {
        WriteHostCrash(signal, pc, address);
    }

    char buffer[3072];
    char* end = buffer;
    if (guest_bus) {
        // Every page of the arena is either anonymous memory or a guest's
        // MAP_SHARED file; only the second can raise SIGBUS, when the guest
        // shrank the file under its own mapping. A device kills the guest for
        // that touch too, wherever it happens -- here it can be inside the JIT's
        // fastmem path or an HLE memcpy, which is still the guest's access.
        end = AppendText(end, "signal: guest killed by signal 7 (SIGBUS) at guest address ");
        end = AppendHex(end, address - arena_base);
        end = AppendText(end, ": a MAP_SHARED file mapping past the end of its file (the guest "
                              "truncated the file under it); host pc=");
        end = AppendHex(end, pc);
    } else {
        end = AppendText(end, "fatal: host signal ");
        end = AppendDec(end, static_cast<std::uintptr_t>(signal));
        end = AppendText(end, " at host pc=");
        end = AppendHex(end, pc);
        end = AppendText(end, " addr=");
        end = AppendHex(end, address);
    }
    if (machine != nullptr) {
        end = AppendText(end, "\nguest thread tid=");
        end = AppendDec(end, static_cast<std::uintptr_t>(::syscall(SYS_gettid)));
        end = AppendText(end, "\nRegs:");
        for (std::size_t i = 0; i < 16; ++i) {
            const std::uint32_t value = machine->Reg(i);
            end = AppendText(end, " r");
            end = AppendDec(end, i);
            end = AppendText(end, "=");
            end = AppendHex(end, value);
        }
        const std::uint32_t guest_pc = machine->Reg(15);
        std::uint32_t instruction = 0;
        if (machine->ReadGuestWord(guest_pc, &instruction)) {
            end = AppendText(end, "\nguest insn at ");
            end = AppendHex(end, guest_pc);
            end = AppendText(end, " = ");
            end = AppendHex(end, instruction);
            std::uint32_t second = 0;
            if (machine->ReadGuestWord(guest_pc + 4, &second)) {
                *end++ = ' ';
                end = AppendHex(end, second);
            }
        }
        // This thread's stack words (return addresses among them): the frame
        // walk that names them allocates and locks, which a fatal signal
        // handler must not, so the words go out raw. 16 rows of 8.
        const std::uint32_t sp = machine->Reg(13);
        for (std::uint32_t row = 0; row < 16; ++row) {
            std::uint32_t words[8];
            bool ok = true;
            for (std::uint32_t word = 0; word < 8 && ok; ++word) {
                ok = machine->ReadGuestWord(sp + row * 32 + word * 4, &words[word]);
            }
            if (!ok) {
                break;
            }
            end = AppendText(end, "\nguest stack +");
            end = AppendHex(end, row * 32);
            end = AppendText(end, ":");
            for (std::uint32_t value : words) {
                *end++ = ' ';
                end = AppendHex(end, value);
            }
        }
    }
    *end = '\0';

    (void)!::write(2, buffer, static_cast<std::size_t>(end - buffer));
    armbat::LogPanic(buffer);

    // The report is out; let the default action kill the process the way the
    // platform expects, so a tombstone is still produced.
    ::signal(signal, SIG_DFL);
    ::raise(signal);
}

}  // namespace


namespace {

// SIGUSR1 belongs to the runtime (it forces a GC), so the dump uses a
// real-time signal the platform leaves alone.
const int kDumpSignal = SIGRTMIN + 6;

struct BacktraceState {
    int depth = 0;
};

_Unwind_Reason_Code CollectFrame(_Unwind_Context* context, void* argument) {
    auto* state = static_cast<BacktraceState*>(argument);
    if (state->depth >= 24) {
        return _URC_END_OF_STACK;
    }
    const std::uintptr_t pc = static_cast<std::uintptr_t>(_Unwind_GetIP(context));
    Dl_info info{};
    if (pc != 0 && ::dladdr(reinterpret_cast<void*>(pc), &info) != 0 && info.dli_sname != nullptr) {
        ARMBAT_LOG_INFO("Armbat", "  #%02d %s+0x%lx (%s)", state->depth,
                            info.dli_fname != nullptr ? info.dli_fname : "?", 
                            static_cast<unsigned long>(pc - reinterpret_cast<std::uintptr_t>(info.dli_fbase)),
                            info.dli_sname);
    } else if (pc != 0) {
        ARMBAT_LOG_INFO("Armbat", "  #%02d 0x%lx", state->depth,
                            static_cast<unsigned long>(pc));
    }
    ++state->depth;
    return _URC_NO_REASON;
}

void StackHandler(int, siginfo_t*, void* context) {
    const auto* uc = static_cast<const ucontext_t*>(context);
    std::uintptr_t pc = 0;
    std::uintptr_t sp = 0;
#if defined(__aarch64__)
    pc = static_cast<std::uintptr_t>(uc->uc_mcontext.pc);
    sp = static_cast<std::uintptr_t>(uc->uc_mcontext.sp);
#endif
    Dl_info where{};
    const char* image = "anonymous";
    if (pc != 0 && ::dladdr(reinterpret_cast<void*>(pc), &where) != 0 && where.dli_fname != nullptr) {
        image = where.dli_fname;
    }
    ARMBAT_LOG_INFO("Armbat", "thread %d: pc=%p sp=%p in %s", ::gettid(),
                        reinterpret_cast<void*>(pc), reinterpret_cast<void*>(sp), image);
    BacktraceState state;
    _Unwind_Backtrace(&CollectFrame, &state);
}

void InstallStackHandler() {
    struct sigaction action {};
    action.sa_sigaction = &StackHandler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    ::sigaction(kDumpSignal, &action, nullptr);
}

}  // namespace

void DumpThreadStacks() {
    static bool installed = false;
    if (!installed) {
        InstallStackHandler();
        installed = true;
    }
    const int pid = ::getpid();
    DIR* tasks = ::opendir("/proc/self/task");
    if (tasks == nullptr) {
        return;
    }
    std::vector<int> tids;
    while (dirent* entry = ::readdir(tasks)) {
        const int tid = std::atoi(entry->d_name);
        if (tid > 0 && tid != static_cast<int>(::gettid())) {
            tids.push_back(tid);
        }
    }
    ::closedir(tasks);
    ARMBAT_LOG_INFO("Armbat", "stacks of %zu threads:", tids.size() + 1);
    for (int tid : tids) {
        ::syscall(SYS_tgkill, pid, tid, kDumpSignal);
        ::usleep(20000);
    }
}

void SetCrashMachine(A32Machine* machine) {
    t_machine = machine;
}

namespace {
std::atomic<bool> g_sample{false};
}

void RequestGuestSample() { g_sample.store(true); }
bool TakeGuestSample() {
    // The JIT asks once per instruction it translates, which is millions of
    // times while a game loads. The exchange only has to happen when a sample
    // was actually requested: a relaxed load is a plain move.
    if (!g_sample.load(std::memory_order_relaxed)) {
        return false;
    }
    return g_sample.exchange(false);
}

void InstallCrashHandler(A32Machine* machine) {
    g_machine = machine;
    struct sigaction action {};
    action.sa_sigaction = &Handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int signal : {SIGILL, SIGSEGV, SIGBUS, SIGFPE}) {
        ::sigaction(signal, &action, nullptr);
    }
    static std::atomic<bool> chained{false};
    if (!chained.exchange(true)) {
        ::dl_iterate_phdr(&FindOwnImage, reinterpret_cast<void*>(&Handler));
        action.sa_sigaction = &ChainedHandler;
        for (ChainedSignal& entry : g_chained) {
            ::sigaction(entry.signal, &action, &entry.previous);
        }
    }
}

void SetCrashRecord(const char* path) {
    g_record_armed.store(false);
    if (path != nullptr && *path != '\0' && std::strlen(path) < sizeof(g_record_path)) {
        std::strcpy(g_record_path, path);
        g_record_armed.store(true, std::memory_order_release);
    }
}

void WriteGuestCrash(const A32Machine& machine, const GuestCrash& crash) {
    if (!RecordBegin()) {
        return;
    }
    RecordHead("guest", crash.signal);
    if (crash.fault_signal != 0) {
        RecordText("fault ");
        RecordDec(static_cast<std::uint64_t>(crash.fault_signal));
        RecordText(" ");
        RecordDec(static_cast<std::uint64_t>(std::max(crash.fault_code, 0)));
        RecordText(" 0x");
        RecordWord(crash.fault_address);
        RecordText(StackOverflow(machine, crash) ? "\nstack-overflow\n" : "\n");
    }
    RecordRegisters(crash.regs);
    if (crash.cpsr != 0) {
        RecordText(" ");
        RecordWord(crash.cpsr);
    }
    RecordText("\n");
    RecordFlush();
    RecordFrames(machine, crash.regs);
    RecordLogAndEnd();
}

void SetCrashArena(const void* base, std::uint64_t size) {
    g_arena_base.store(reinterpret_cast<std::uintptr_t>(base), std::memory_order_relaxed);
    g_arena_size.store(size, std::memory_order_relaxed);
}

}  // namespace armbat

// CrashWatch.nativeRecord(path): where this process's crash goes while a game
// runs, null when it ends.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_CrashWatch_nativeRecord(JNIEnv* env, jobject /*self*/, jstring path) {
    const char* const text = path != nullptr ? env->GetStringUTFChars(path, nullptr) : nullptr;
    armbat::SetCrashRecord(text);
    if (text != nullptr) {
        env->ReleaseStringUTFChars(path, text);
    }
}

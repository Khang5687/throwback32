// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// tb32-codedump: runs Dynarmic's A32 frontend, IR passes and arm64 emitter on
// an x86-64 build machine as a pure code writer. It translates the ARMv7 code
// of an ELF file, links the blocks as a phone would, and writes the arm64
// words out for disassembly. Nothing it makes is ever run. The Makefile builds
// it; codedump.py runs it and counts host instructions per guest loop.
//
//   tb32-codedump <elf> <out> [--opt <hex mask>] [--strict] [--thumb] [--ir] <guest pc>...
//   tb32-codedump --programs <image> <out> [--opt <hex mask>] [--ir]
//
// The second form takes the random programs of tb32-a32-blocktest --image and
// translates every block of each, to find failed assertions and words that are
// no instruction without a phone.
//
// <out>.words: the code cache as little-endian words. <out>.blocks: one line
// per block "B <guest pc> <T bit> <entry offset> <size> <guest end pc>", and
// "P <name> <offset>" for the prelude's entry points.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <elf.h>

// The tool looks inside the address space; the library itself is unchanged.
#define private public
#define protected public
#include "dynarmic/backend/arm64/a32_address_space.h"
#undef private
#undef protected
#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/backend/exception_handler.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::Backend {
// Fastmem on, as on the phone; the handler itself never has anything to do.
struct ExceptionHandler::Impl final {};
ExceptionHandler::ExceptionHandler() = default;
ExceptionHandler::~ExceptionHandler() = default;
void ExceptionHandler::Register(oaknut::CodeBlock&, std::size_t) {}
void ExceptionHandler::Register(void*, std::size_t) {}
bool ExceptionHandler::SupportsFastmem() const noexcept { return true; }
void ExceptionHandler::SetFastmemCallback(std::function<FakeCall(u64)>) {}
}  // namespace Dynarmic::Backend

namespace Dynarmic::Common {
std::string DisassembleAArch64(u32, u64) { return {}; }  // the NDK's llvm-objdump does it better
}  // namespace Dynarmic::Common

namespace {

using namespace Dynarmic;

class Guest final : public A32::UserCallbacks {
public:
    Guest() = default;
    explicit Guest(const std::vector<char>& file) {
        const auto* eh = reinterpret_cast<const Elf32_Ehdr*>(file.data());
        const auto* ph = reinterpret_cast<const Elf32_Phdr*>(file.data() + eh->e_phoff);
        for (int i = 0; i < eh->e_phnum; ++i) {
            if (ph[i].p_type != PT_LOAD) {
                continue;
            }
            const std::size_t end = ph[i].p_vaddr + ph[i].p_memsz;
            if (memory.size() < end + 8) {
                memory.resize(end + 8);
            }
            std::memcpy(memory.data() + ph[i].p_vaddr, file.data() + ph[i].p_offset, ph[i].p_filesz);
        }
    }

    template<typename T>
    T Read(u32 a) const {
        T v{};
        if (a + sizeof(T) <= memory.size()) {
            std::memcpy(&v, memory.data() + a, sizeof(T));
        }
        return v;
    }

    std::optional<u32> MemoryReadCode(u32 a) override {
        return a + 4 <= memory.size() ? std::optional<u32>{Read<u32>(a)} : std::nullopt;
    }
    u8 MemoryRead8(u32 a) override { return Read<u8>(a); }
    u16 MemoryRead16(u32 a) override { return Read<u16>(a); }
    u32 MemoryRead32(u32 a) override { return Read<u32>(a); }
    u64 MemoryRead64(u32 a) override { return Read<u64>(a); }
    void MemoryWrite8(u32, u8) override {}
    void MemoryWrite16(u32, u16) override {}
    void MemoryWrite32(u32, u32) override {}
    void MemoryWrite64(u32, u64) override {}
    void InterpreterFallback(u32, std::size_t) override {}
    void CallSVC(u32) override {}
    void ExceptionRaised(u32, A32::Exception) override {}
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 0; }

    std::vector<char> memory;
};

// The layout of tb32-a32-blocktest --image: one slot a program.
struct Slot {
    u32 pc, fpscr, strict;
    u32 code[1021];
};

int TranslatePrograms(const char* image, const std::string& out, OptimizationFlag optimizations, bool print_ir) {
    std::ifstream in(image, std::ios::binary);
    std::ofstream words(out + ".words", std::ios::binary);
    Guest guest;
    ExclusiveMonitor monitor{1};
    std::unique_ptr<Backend::Arm64::A32AddressSpace> spaces[2];
    for (const bool strict : {false, true}) {
        A32::UserConfig conf{};
        conf.callbacks = &guest;
        conf.global_monitor = &monitor;
        conf.arch_version = A32::ArchVersion::v7;
        conf.enable_cycle_counting = false;
        conf.always_little_endian = true;
        conf.check_halt_on_memory_access = true;
        conf.fastmem_pointer = 0x7000000000;
        conf.code_cache_size = 16 * 1024 * 1024;
        conf.unsafe_optimizations = !strict;
        conf.optimizations = optimizations;
        if (strict) {
            conf.optimizations &= ~OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        }
        spaces[strict] = std::make_unique<Backend::Arm64::A32AddressSpace>(conf);
    }
    Slot slot;
    std::size_t programs = 0, blocks = 0, host_words = 0, guest_words = 0;
    while (in.read(reinterpret_cast<char*>(&slot), sizeof(slot))) {
        ++programs;
        guest.memory.assign(slot.pc + sizeof(slot.code), 0);
        std::memcpy(guest.memory.data() + slot.pc, slot.code, sizeof(slot.code));
        auto& space = *spaces[slot.strict];
        space.ClearCache();
        const auto start = space.code.offset();
        std::deque<IR::LocationDescriptor> work{A32::LocationDescriptor{slot.pc, A32::PSR{0}, A32::FPSCR{slot.fpscr}}};
        std::set<u64> seen;
        while (!work.empty()) {
            const IR::LocationDescriptor at = work.front();
            work.pop_front();
            const u32 pc = A32::LocationDescriptor{at}.PC();
            if (pc < slot.pc || pc >= slot.pc + sizeof(slot.code) || guest.Read<u32>(pc & ~3u) == 0xEAFFFFFE || !seen.insert(at.Value()).second) {
                continue;
            }
            const IR::Block ir = space.GenerateIR(at);
            if (print_ir) {
                std::puts(IR::DumpBlock(ir).c_str());
                std::fflush(stdout);
            }
            space.GetOrEmit(at);
            ++blocks;
            guest_words += (A32::LocationDescriptor{ir.EndLocation()}.PC() - pc) / 4;
            for (const auto& link : space.emitted_links) {
                work.push_back(IR::LocationDescriptor{link.target});
            }
            // What follows an indirect branch or a mode change is no link's target.
            work.push_back(ir.EndLocation());
        }
        host_words += (space.code.offset() - start) / 4;
        words.write(reinterpret_cast<const char*>(space.mem.ptr()) + start, space.code.offset() - start);
    }
    std::printf("%zu programs, %zu blocks, %zu guest words, %zu host words\n", programs, blocks, guest_words, host_words);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 4 && std::string(argv[1]) == "--programs") {
        OptimizationFlag optimizations = all_safe_optimizations | OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        bool ir = false;
        for (int i = 4; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--opt" && i + 1 < argc) {
                optimizations = static_cast<OptimizationFlag>(std::strtoul(argv[++i], nullptr, 16));
            } else if (arg == "--ir") {
                ir = true;
            }
        }
        return TranslatePrograms(argv[2], argv[3], optimizations, ir);
    }
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <elf> <out> [--opt <hex>] [--strict] [--thumb] [--ir] <guest pc>...\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<char> file{std::istreambuf_iterator<char>(in), {}};
    Guest guest{file};
    ExclusiveMonitor monitor{1};

    A32::UserConfig conf{};
    conf.callbacks = &guest;
    conf.global_monitor = &monitor;
    conf.arch_version = A32::ArchVersion::v7;
    // As runtime/src/cpu/a32_machine.cpp configures a release build.
    conf.enable_cycle_counting = false;
    conf.always_little_endian = true;
    conf.check_halt_on_memory_access = true;
    conf.fastmem_pointer = 0x7000000000;
    conf.code_cache_size = 16 * 1024 * 1024;
    conf.unsafe_optimizations = true;
    conf.optimizations = all_safe_optimizations | OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
    bool thumb = false, print_ir = false;
    std::vector<u32> roots;
    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--opt") {
            conf.optimizations = static_cast<OptimizationFlag>(std::strtoul(argv[++i], nullptr, 16));
        } else if (arg == "--strict") {
            conf.optimizations &= ~OptimizationFlag::Unsafe_IgnoreStandardFPCRValue;
        } else if (arg == "--thumb") {
            thumb = true;
        } else if (arg == "--ir") {
            print_ir = true;
        } else {
            roots.push_back(static_cast<u32>(std::strtoul(argv[i], nullptr, 16)));
        }
    }

    Backend::Arm64::A32AddressSpace space{conf};
    // Follow every direct link from the roots, as running the code would.
    std::deque<IR::LocationDescriptor> work;
    std::set<u64> seen;
    for (const u32 pc : roots) {
        work.push_back(A32::LocationDescriptor{pc, A32::PSR{thumb ? 0x20u : 0u}, A32::FPSCR{}});
    }
    const std::string out = argv[2];
    std::ofstream blocks(out + ".blocks");
    const auto offset = [&](const void* p) {
        return static_cast<long>(reinterpret_cast<std::uintptr_t>(p) - reinterpret_cast<std::uintptr_t>(space.mem.ptr()));
    };
    while (!work.empty() && seen.size() < 4000) {
        const IR::LocationDescriptor at = work.front();
        work.pop_front();
        if (!seen.insert(at.Value()).second) {
            continue;
        }
        const IR::Block ir = space.GenerateIR(at);
        if (print_ir) {
            std::puts(IR::DumpBlock(ir).c_str());
        }
        const auto entry = space.GetOrEmit(at);
        const A32::LocationDescriptor a{at}, end{ir.EndLocation()};
        blocks << "B " << std::hex << a.PC() << ' ' << a.TFlag() << ' ' << offset(reinterpret_cast<const void*>(entry)) << ' ' << space.code.offset() - offset(reinterpret_cast<const void*>(entry)) << ' ' << end.PC() << '\n';
        for (const auto& link : space.emitted_links) {
            work.push_back(IR::LocationDescriptor{link.target});
        }
    }
    blocks << "P return_to_dispatcher " << std::hex << offset(space.prelude_info.return_to_dispatcher) << '\n';
    blocks << "P return_from_run_code " << std::hex << offset(space.prelude_info.return_from_run_code) << '\n';
    blocks << "P end_of_prelude " << std::hex << space.prelude_info.end_of_prelude << '\n';
    std::ofstream words(out + ".words", std::ios::binary);
    words.write(reinterpret_cast<const char*>(space.mem.ptr()), space.code.offset());
    return 0;
}

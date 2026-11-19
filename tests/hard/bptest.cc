// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Tango test kit row H9, grown from the kit's bptest.cc: Google Breakpad
// installs its ExceptionHandler, three worker threads spin, and the main thread
// writes to NULL. Breakpad's dumper is a clone() without CLONE_VM that
// ptrace-attaches every other thread and reads its registers, which is the
// part a translator has to provide. The callback then reads the minidump back
// and checks it:
//   - the exception stream names the main thread, and its pc is crash_here;
//   - every worker is in the thread list with pc inside spin(), r4 holding the
//     worker's marker and sp inside the worker's own stack.
// One "BPTEST <name> PASS|FAIL detail" line per check, then
// "BPTEST DONE fails=N", and the process exits with 0 when nothing failed.
//
// Built as a guest library for throwback32-run (entry `main`, no arguments: the
// dump goes to /data/data/tb32.bptest/files) and as an ARMv7 executable for the
// platform's own translator (pass a writable directory, default
// /data/local/tmp). tools/build_bptest.sh builds both.
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "client/linux/handler/exception_handler.h"

namespace {

constexpr int kWorkers = 3;
constexpr uint32_t kMarkerBase = 0xb0b00000u;

struct Worker {
    volatile uint32_t tid;
    uintptr_t stack_low;
    uintptr_t stack_high;
};
Worker g_workers[kWorkers];
uint32_t g_main_tid;
int g_fails;

void Check(const char* name, bool ok, const char* detail) {
    printf("BPTEST %s %s %s\n", name, ok ? "PASS" : "FAIL", detail);
    fflush(stdout);
    if (!ok) {
        ++g_fails;
    }
}

// The loop the workers sit in: r4 keeps the marker it was handed, so a register
// file read from outside the thread can be told apart from a made-up one.
extern "C" __attribute__((naked, noinline)) void spin(uint32_t) {
    asm volatile(
        "mov r4, r0\n"
        "1:\n"
        "add r5, r5, #1\n"
        "b 1b\n");
}

void* WorkerMain(void* arg) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        void* base = nullptr;
        size_t size = 0;
        pthread_attr_getstack(&attr, &base, &size);
        g_workers[index].stack_low = reinterpret_cast<uintptr_t>(base);
        g_workers[index].stack_high = reinterpret_cast<uintptr_t>(base) + size;
        pthread_attr_destroy(&attr);
    }
    __atomic_store_n(&g_workers[index].tid, static_cast<uint32_t>(syscall(__NR_gettid)),
                     __ATOMIC_RELEASE);
    spin(kMarkerBase | static_cast<uint32_t>(index));
    return nullptr;
}

extern "C" __attribute__((noinline)) void crash_here(int v) {
    volatile int* p = nullptr;
    *p = v;
}

uint32_t Word(const uint8_t* data, size_t size, size_t offset) {
    uint32_t value = 0;
    if (offset + 4 <= size) {
        memcpy(&value, data + offset, 4);
    }
    return value;
}

// The minidump layouts used here (breakpad/src/google_breakpad/common):
// MDRawHeader 32 bytes, MDRawDirectory 12, MDRawThread 48 (context location at
// 40), MDRawContextARM (iregs at 4, cpsr at 68), MDRawExceptionStream
// (thread_id at 0, exception_address at 24, context location at 160).
constexpr uint32_t kThreadListStream = 3;
constexpr uint32_t kExceptionStream = 6;

void CheckDump(const char* path) {
    FILE* file = fopen(path, "rb");
    if (file == nullptr) {
        Check("dump-read", false, path);
        return;
    }
    static uint8_t data[8 << 20];
    const size_t size = fread(data, 1, sizeof(data), file);
    fclose(file);
    char detail[256];
    snprintf(detail, sizeof(detail), "%s %zu bytes", path, size);
    Check("dump-read", size > 32 && Word(data, size, 0) == 0x504d444du, detail);

    const uint32_t streams = Word(data, size, 8);
    const uint32_t directory = Word(data, size, 12);
    uint32_t threads_rva = 0;
    uint32_t exception_rva = 0;
    for (uint32_t i = 0; i < streams && i < 64; ++i) {
        const size_t entry = directory + i * 12;
        const uint32_t type = Word(data, size, entry);
        if (type == kThreadListStream) {
            threads_rva = Word(data, size, entry + 8);
        } else if (type == kExceptionStream) {
            exception_rva = Word(data, size, entry + 8);
        }
    }

    // The crashing thread's context comes from the signal frame, not ptrace.
    const uint32_t crash_tid = Word(data, size, exception_rva);
    const uint32_t fault = Word(data, size, exception_rva + 24);
    const uint32_t crash_context = Word(data, size, exception_rva + 164);
    const uint32_t crash_pc = Word(data, size, crash_context + 4 + 15 * 4);
    const uint32_t crash_here_address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&crash_here));
    snprintf(detail, sizeof(detail), "tid %u (main %u) pc 0x%08x crash_here 0x%08x fault 0x%08x",
             crash_tid, g_main_tid, crash_pc, crash_here_address, fault);
    Check("exception", exception_rva != 0 && crash_tid == g_main_tid && fault == 0 &&
                           crash_pc >= crash_here_address && crash_pc < crash_here_address + 32,
          detail);

    const uint32_t count = Word(data, size, threads_rva);
    snprintf(detail, sizeof(detail), "%u threads", count);
    Check("thread-list", threads_rva != 0 && count >= kWorkers + 1, detail);

    const uint32_t spin_address = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&spin));
    bool main_found = false;
    for (int w = 0; w < kWorkers; ++w) {
        const uint32_t tid = g_workers[w].tid;
        bool found = false;
        for (uint32_t i = 0; i < count && i < 4096; ++i) {
            const size_t thread = threads_rva + 4 + i * 48;
            const uint32_t id = Word(data, size, thread);
            if (id == g_main_tid) {
                main_found = true;
            }
            if (id != tid) {
                continue;
            }
            found = true;
            const uint32_t context = Word(data, size, thread + 44);
            const uint32_t r4 = Word(data, size, context + 4 + 4 * 4);
            const uint32_t sp = Word(data, size, context + 4 + 13 * 4);
            const uint32_t pc = Word(data, size, context + 4 + 15 * 4);
            const uint32_t cpsr = Word(data, size, context + 4 + 16 * 4);
            const uint32_t marker = kMarkerBase | static_cast<uint32_t>(w);
            const bool ok = pc >= spin_address && pc < spin_address + 16 && r4 == marker &&
                            sp >= g_workers[w].stack_low && sp < g_workers[w].stack_high &&
                            (cpsr & 0x20) == 0;
            char name[32];
            snprintf(name, sizeof(name), "worker%d", w);
            snprintf(detail, sizeof(detail),
                     "tid %u pc 0x%08x (spin 0x%08x) r4 0x%08x (want 0x%08x) sp 0x%08x "
                     "(stack 0x%08x-0x%08x) cpsr 0x%08x",
                     tid, pc, spin_address, r4, marker, sp,
                     static_cast<uint32_t>(g_workers[w].stack_low),
                     static_cast<uint32_t>(g_workers[w].stack_high), cpsr);
            Check(name, ok, detail);
        }
        if (!found) {
            char name[32];
            snprintf(name, sizeof(name), "worker%d", w);
            snprintf(detail, sizeof(detail), "tid %u missing from the thread list", tid);
            Check(name, false, detail);
        }
    }
    snprintf(detail, sizeof(detail), "main tid %u", g_main_tid);
    Check("main-listed", main_found, detail);
}

bool DumpDone(const google_breakpad::MinidumpDescriptor& descriptor, void*, bool succeeded) {
    printf("BPTEST dump path=%s ok=%d\n", descriptor.path(), succeeded ? 1 : 0);
    fflush(stdout);
    Check("dump-written", succeeded, descriptor.path());
    if (succeeded) {
        CheckDump(descriptor.path());
    }
    printf("BPTEST DONE fails=%d\n", g_fails);
    fflush(stdout);
    _exit(g_fails == 0 ? 0 : 1);
    return succeeded;
}

}  // namespace

int main(int argc, char** argv) {
    const char* app_dir = "/data/data/tb32.bptest/files";
    const char* dir = argc > 1                     ? argv[1]
                      : access(app_dir, W_OK) == 0 ? app_dir
                                                   : "/data/local/tmp";
    g_main_tid = static_cast<uint32_t>(syscall(__NR_gettid));
    google_breakpad::MinidumpDescriptor descriptor(dir);
    google_breakpad::ExceptionHandler handler(descriptor, nullptr, DumpDone, nullptr, true, -1);
    pthread_t threads[kWorkers];
    for (int i = 0; i < kWorkers; ++i) {
        pthread_create(&threads[i], nullptr, WorkerMain,
                       reinterpret_cast<void*>(static_cast<intptr_t>(i)));
    }
    for (int i = 0; i < kWorkers; ++i) {
        while (__atomic_load_n(&g_workers[i].tid, __ATOMIC_ACQUIRE) == 0) {
            usleep(1000);
        }
    }
    usleep(200000);
    printf("BPTEST pid=%d main_tid=%u crash_here=%p spin=%p dir=%s\n", getpid(), g_main_tid,
           reinterpret_cast<void*>(&crash_here), reinterpret_cast<void*>(&spin), dir);
    fflush(stdout);
    crash_here(0x7432);
    printf("BPTEST not reached\n");
    return 1;
}

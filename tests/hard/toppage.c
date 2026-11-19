// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Tango test kit row H2, written from the row's description (the kit's own
// jitdbg.c is not in this tree): Tango's translator hands a 32-bit process the last
// page, 0xfffff000, and code run there faults. An arm64 kernel never maps that
// page for a 32-bit process (TASK_SIZE_32 is 4 GiB minus one page), while the
// page below it is ordinary memory that a JIT may use.
//
// One "TOP <name> PASS|FAIL detail" line per check, then "TOP DONE fails=N".
// Built as a guest library for throwback32-run (entry `main`) and as an ARMv7
// executable for the platform's own translator.
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define ARM_NR_CACHEFLUSH 0x0f0002

static int fails;
#define R(name, ok, ...)                                                  \
    do {                                                                  \
        printf("TOP %s %s ", name, (ok) ? "PASS" : "FAIL");               \
        printf(__VA_ARGS__);                                              \
        printf("\n");                                                     \
        fflush(stdout);                                                   \
        if (!(ok)) fails++;                                               \
    } while (0)

typedef int (*fn0)(void);

enum flush_kind { FLUSH_BUILTIN, FLUSH_SYSCALL };

static void put_code(uint32_t *at, int value) {
    at[0] = 0xe3a00000u | (uint32_t)(value & 0xff); /* mov r0, #value */
    at[1] = 0xe12fff1eu;                            /* bx lr */
}

static void flush(uint32_t *at, enum flush_kind kind) {
    if (kind == FLUSH_SYSCALL) {
        syscall(ARM_NR_CACHEFLUSH, at, at + 2, 0);
    } else {
        __builtin___clear_cache((char *)at, (char *)(at + 2));
    }
}

// A fresh anonymous page, code written, run, rewritten, run again: the three
// ways a JIT commonly does it.
static void fresh_page(const char *name, int wx_flip, enum flush_kind kind) {
    const int prot = wx_flip ? PROT_READ | PROT_WRITE : PROT_READ | PROT_WRITE | PROT_EXEC;
    uint32_t *p = mmap(NULL, 4096, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        R(name, 0, "mmap failed, errno=%d", errno);
        return;
    }
    const int top = (uintptr_t)p >= 0xfffff000u;
    put_code(p, 5);
    if (wx_flip) mprotect(p, 4096, PROT_READ | PROT_EXEC);
    flush(p, kind);
    const int first = top ? -1 : ((fn0)p)();
    if (wx_flip) mprotect(p, 4096, PROT_READ | PROT_WRITE);
    put_code(p, 7);
    if (wx_flip) mprotect(p, 4096, PROT_READ | PROT_EXEC);
    flush(p, kind);
    const int second = top ? -1 : ((fn0)p)();
    R(name, !top && first == 5 && second == 7,
      "mmap -> %p, call 1 -> %d, call 2 after rewrite -> %d (want 5, 7)", (void *)p, first,
      second);
    munmap(p, 4096);
}

// Many single pages in a row: none of them may be the last page.
static void no_top_page(void) {
    enum { kCount = 512 };
    static void *pages[kCount];
    int top = 0, failed = 0;
    for (int i = 0; i < kCount; i++) {
        pages[i] = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (pages[i] == MAP_FAILED) {
            failed++;
            pages[i] = NULL;
        } else if ((uintptr_t)pages[i] >= 0xfffff000u) {
            top++;
        }
    }
    for (int i = 0; i < kCount; i++) {
        if (pages[i] != NULL) munmap(pages[i], 4096);
    }
    R("no_top_page", top == 0 && failed == 0, "%d single-page maps, at 0xfffff000: %d, failed: %d",
      kCount, top, failed);
}

// A fixed mapping of the last page is refused, as on an arm64 kernel.
static void top_page_refused(void) {
    void *p = mmap((void *)0xfffff000u, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    const int err = p == MAP_FAILED ? errno : 0;
    if (p != MAP_FAILED) munmap(p, 4096);
    R("top_page_refused", p == MAP_FAILED, "mmap(0xfffff000, MAP_FIXED_NOREPLACE) -> %p errno=%d",
      p, err);
}

// The highest page a 32-bit process may own runs code, including its last
// eight bytes.
static void top_usable_page(void) {
    uint32_t *p = mmap((void *)0xffffe000u, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) {
        R("top_usable_page_jit", 0, "mmap(0xffffe000, MAP_FIXED_NOREPLACE) failed, errno=%d",
          errno);
        return;
    }
    uint32_t *tail = p + 1024 - 2;
    put_code(p, 5);
    put_code(tail, 9);
    flush(p, FLUSH_BUILTIN);
    flush(tail, FLUSH_BUILTIN);
    const int head = ((fn0)p)();
    const int end = ((fn0)tail)();
    put_code(tail, 11);
    flush(tail, FLUSH_SYSCALL);
    const int rewritten = ((fn0)tail)();
    R("top_usable_page_jit", p == (uint32_t *)0xffffe000u && head == 5 && end == 9 && rewritten == 11,
      "mmap -> %p, code at start -> %d, at 0x%08x -> %d, rewritten -> %d (want 5, 9, 11)",
      (void *)p, head, (unsigned)(uintptr_t)tail, end, rewritten);
    munmap(p, 4096);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("TOP start pid=%d\n", getpid());
    fresh_page("fresh_rwx", 0, FLUSH_BUILTIN);
    fresh_page("fresh_rw_then_rx", 1, FLUSH_BUILTIN);
    fresh_page("fresh_raw_cacheflush", 0, FLUSH_SYSCALL);
    no_top_page();
    top_page_refused();
    top_usable_page();
    printf("TOP DONE fails=%d\n", fails);
    fflush(stdout);
    return fails != 0;
}

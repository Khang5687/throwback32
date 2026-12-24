// Throwback32 signal test: masks, frames, sigreturn and a Boehm-style
// stop-the-world collection. Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Built like the speed tests: an ARMv7 library whose `main` throwback32-run
// calls through the JIT (tb32-signals.apk), and an ARMv7 executable for a
// device that still runs 32-bit code natively, as the reference.
//
// Output: one "PASS <name>" or "FAIL <name>: <detail>" line per check, then
// "signals: <n> passed, <m> failed". main returns the number of failures.
//
// tb32_sigbus_load and tb32_sigbus_memcpy are separate entry points
// (throwback32-run apk/tb32-signals.apk cache tb32_sigbus_load): each one
// shrinks a file under its own MAP_SHARED mapping and touches it, which kills
// the process with SIGBUS on a device. Under the container the report must
// name the guest ("guest killed by signal 7"), not a container crash. The
// guest's own SIGBUS handler is tested in tests/hard/mapshared.c.
//
// The stop-the-world part copies what Mono's and IL2CPP's Boehm collector do:
// every mutator thread holds the only pointer to its object in a register,
// inside a loop that makes no syscall. The collector suspends each thread with
// a signal whose handler acknowledges and parks in sigsuspend, then scans the
// thread's stack from the handler's sp upward. The signal frame lies in that
// range, so the pointer is found only if the frame holds the interrupted
// registers exactly. Then it resumes the threads with a second signal.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static int g_passed;
static int g_failed;

static void check(int ok, const char* name, const char* format, ...)
    __attribute__((format(printf, 3, 4)));
static void check(int ok, const char* name, const char* format, ...) {
    if (ok) {
        ++g_passed;
        printf("PASS %s\n", name);
    } else {
        ++g_failed;
        char detail[256];
        va_list args;
        va_start(args, format);
        vsnprintf(detail, sizeof(detail), format, args);
        va_end(args);
        printf("FAIL %s: %s\n", name, detail);
    }
    fflush(stdout);
}

static pid_t tid_self(void) {
    return (pid_t)syscall(__NR_gettid);
}

static int send_to(pid_t tid, int sig) {
    return (int)syscall(__NR_tgkill, getpid(), tid, sig);
}

static void sleep_ms(int ms) {
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {
    }
}

static int install(int sig, void (*handler)(int, siginfo_t*, void*), int flags,
                   const sigset_t* mask) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO | flags;
    if (mask != NULL) {
        action.sa_mask = *mask;
    } else {
        sigemptyset(&action.sa_mask);
    }
    return sigaction(sig, &action, NULL);
}

static void unblock_all(void) {
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

// ---- masks ----------------------------------------------------------------

static volatile int g_hits;
static char g_order[16];
static volatile int g_order_len;
static volatile int g_depth;
static volatile int g_max_depth;
static volatile int g_info_ok;

static void note(char c) {
    if (g_order_len < (int)sizeof(g_order) - 1) {
        g_order[g_order_len++] = c;
        g_order[g_order_len] = 0;
    }
}

static void count_handler(int sig, siginfo_t* info, void* uc) {
    (void)uc;
    ++g_hits;
    g_info_ok = info->si_signo == sig && info->si_code == SI_TKILL && info->si_pid == getpid();
}

static void handler_a(int sig, siginfo_t* info, void* uc) {
    (void)sig, (void)info, (void)uc;
    note('A');
    send_to(tid_self(), SIGUSR2);
    note('a');
}

static void handler_b(int sig, siginfo_t* info, void* uc) {
    (void)sig, (void)info, (void)uc;
    note('B');
}

static void nested_handler(int sig, siginfo_t* info, void* uc) {
    (void)info, (void)uc;
    ++g_depth;
    if (g_depth > g_max_depth) {
        g_max_depth = g_depth;
    }
    if (++g_hits == 1) {
        send_to(tid_self(), sig);
    }
    --g_depth;
}

static void test_masks(void) {
    install(SIGUSR2, count_handler, 0, NULL);
    g_hits = 0;
    sigset_t block, old, pending;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR2);
    sigprocmask(SIG_BLOCK, &block, NULL);
    send_to(tid_self(), SIGUSR2);
    const int hits_blocked = g_hits;
    sigemptyset(&pending);
    sigpending(&pending);
    sigprocmask(SIG_BLOCK, NULL, &old);
    check(hits_blocked == 0, "mask-blocked-stays-pending", "handler ran %d times while blocked",
          hits_blocked);
    check(sigismember(&pending, SIGUSR2) == 1, "mask-sigpending", "SIGUSR2 not in sigpending");
    check(sigismember(&old, SIGUSR2) == 1, "mask-readback", "SIGUSR2 not in the old set");
    sigprocmask(SIG_UNBLOCK, &block, NULL);
    check(g_hits == 1, "mask-unblock-delivers", "handler ran %d times after unblock", g_hits);
    check(g_info_ok, "siginfo-tkill", "si_signo/si_code/si_pid wrong");

    // pthread_sigmask is the same call on the thread.
    pthread_sigmask(SIG_BLOCK, &block, NULL);
    send_to(tid_self(), SIGUSR2);
    send_to(tid_self(), SIGUSR2);
    const int before = g_hits;
    pthread_sigmask(SIG_UNBLOCK, &block, NULL);
    check(before == 1 && g_hits == 2, "mask-coalesces", "hits %d then %d (want 1, 2)", before,
          g_hits);

    // sa_mask: SIGUSR2 raised inside SIGUSR1's handler waits for it to end.
    sigset_t usr2;
    sigemptyset(&usr2);
    sigaddset(&usr2, SIGUSR2);
    install(SIGUSR2, handler_b, 0, NULL);
    install(SIGUSR1, handler_a, 0, &usr2);
    g_order_len = 0;
    send_to(tid_self(), SIGUSR1);
    check(strcmp(g_order, "AaB") == 0, "sa-mask-defers", "order %s (want AaB)", g_order);
    install(SIGUSR1, handler_a, 0, NULL);
    g_order_len = 0;
    send_to(tid_self(), SIGUSR1);
    check(strcmp(g_order, "ABa") == 0, "no-sa-mask-nests", "order %s (want ABa)", g_order);

    // The signal itself is blocked in its handler unless SA_NODEFER.
    install(SIGUSR2, nested_handler, 0, NULL);
    g_hits = 0;
    g_max_depth = 0;
    send_to(tid_self(), SIGUSR2);
    check(g_hits == 2 && g_max_depth == 1, "self-blocked-in-handler", "hits %d depth %d", g_hits,
          g_max_depth);
    install(SIGUSR2, nested_handler, SA_NODEFER, NULL);
    g_hits = 0;
    g_max_depth = 0;
    send_to(tid_self(), SIGUSR2);
    check(g_hits == 2 && g_max_depth == 2, "sa-nodefer-nests", "hits %d depth %d", g_hits,
          g_max_depth);

    // SA_RESETHAND puts SIG_DFL back after one delivery.
    install(SIGUSR2, count_handler, SA_RESETHAND, NULL);
    send_to(tid_self(), SIGUSR2);
    struct sigaction now;
    sigaction(SIGUSR2, NULL, &now);
    check(now.sa_handler == SIG_DFL, "sa-resethand", "handler %p after one delivery",
          (void*)now.sa_handler);
    install(SIGUSR2, count_handler, 0, NULL);

    // The old action reads back what was installed.
    sigaction(SIGUSR2, NULL, &now);
    check(now.sa_sigaction == count_handler && (now.sa_flags & SA_SIGINFO) != 0,
          "sigaction-readback", "handler %p flags 0x%x", (void*)now.sa_sigaction,
          (unsigned)now.sa_flags);
    unblock_all();
}

// ---- the handler's context is the thread's -------------------------------

static volatile uint32_t g_seen_r7;

static void edit_r0_handler(int sig, siginfo_t* info, void* context) {
    (void)sig, (void)info;
    ucontext_t* uc = (ucontext_t*)context;
    g_seen_r7 = uc->uc_mcontext.arm_r7;
    uc->uc_mcontext.arm_r0 = 0x1234;
}

static void test_context_edit(void) {
    install(SIGUSR2, edit_r0_handler, 0, NULL);
    register uint32_t r0 __asm__("r0") = (uint32_t)getpid();
    register uint32_t r1 __asm__("r1") = (uint32_t)tid_self();
    register uint32_t r2 __asm__("r2") = SIGUSR2;
    // r7 is the frame pointer in Thumb code, so the asm sets it itself.
    __asm__ volatile(
        "push {r7}\n"
        "mov r7, %[nr]\n"
        "svc #0\n"
        "pop {r7}\n"
        : "+r"(r0)
        : "r"(r1), "r"(r2), [nr] "r"((uint32_t)__NR_tgkill)
        : "memory");
    check(r0 == 0x1234, "sigreturn-applies-context", "r0 0x%x after the handler set 0x1234",
          (unsigned)r0);
    check(g_seen_r7 == __NR_tgkill, "frame-has-registers", "frame r7 %u (want %u)",
          (unsigned)g_seen_r7, (unsigned)__NR_tgkill);
}

// ---- a fault in the middle of a block --------------------------------------

extern char tb32_fault_insn[];
extern char tb32_fault_resume[];
static volatile uint32_t g_fault_r4;
static volatile uint32_t g_fault_r5;
static volatile uint32_t g_fault_pc;
static volatile uint32_t g_fault_addr;

static void fault_handler(int sig, siginfo_t* info, void* context) {
    (void)sig;
    ucontext_t* uc = (ucontext_t*)context;
    g_fault_r4 = uc->uc_mcontext.arm_r4;
    g_fault_r5 = uc->uc_mcontext.arm_r5;
    g_fault_pc = uc->uc_mcontext.arm_pc;
    g_fault_addr = (uint32_t)(uintptr_t)info->si_addr;
    uc->uc_mcontext.arm_pc = (uint32_t)(uintptr_t)tb32_fault_resume & ~1u;
}

static void test_fault(void) {
    install(SIGSEGV, fault_handler, 0, NULL);
    uint32_t after = 0;
    __asm__ volatile(
        "mov r4, #0x11\n"
        "mov r5, #0x22\n"
        "mov r1, #0x10\n"
        ".globl tb32_fault_insn\n"
        "tb32_fault_insn:\n"
        "ldr r6, [r1]\n"
        "mov r4, #0x33\n"
        ".globl tb32_fault_resume\n"
        "tb32_fault_resume:\n"
        "mov %0, r4\n"
        : "=r"(after)
        :
        : "r1", "r4", "r5", "r6", "memory");
    signal(SIGSEGV, SIG_DFL);
    check(g_fault_addr == 0x10, "fault-si-addr", "si_addr 0x%x", (unsigned)g_fault_addr);
    check((g_fault_pc & ~1u) == ((uint32_t)(uintptr_t)tb32_fault_insn & ~1u), "fault-precise-pc",
          "pc 0x%x, faulting instruction at 0x%x", (unsigned)g_fault_pc,
          (unsigned)(uintptr_t)tb32_fault_insn);
    check(g_fault_r4 == 0x11 && g_fault_r5 == 0x22, "fault-precise-registers",
          "r4 0x%x r5 0x%x (want 0x11 0x22)", (unsigned)g_fault_r4, (unsigned)g_fault_r5);
    check(after == 0x11, "fault-resume-where-told", "r4 0x%x at the resume label (want 0x11)",
          (unsigned)after);
}

// ---- siglongjmp out of a handler -------------------------------------------

static sigjmp_buf g_jump;

static void jump_handler(int sig, siginfo_t* info, void* uc) {
    (void)sig, (void)info, (void)uc;
    siglongjmp(g_jump, 1);
}

static void test_longjmp(void) {
    install(SIGUSR1, jump_handler, 0, NULL);
    volatile int jumps = 0;
    for (volatile int i = 0; i < 200; ++i) {
        if (sigsetjmp(g_jump, 1) == 0) {
            send_to(tid_self(), SIGUSR1);
        } else {
            ++jumps;
        }
    }
    sigset_t now;
    sigprocmask(SIG_BLOCK, NULL, &now);
    check(jumps == 200, "siglongjmp-out-of-handler", "%d of 200 jumps landed", jumps);
    check(sigismember(&now, SIGUSR1) == 0, "siglongjmp-restores-mask",
          "SIGUSR1 still blocked after siglongjmp");
}

// ---- SA_RESTART -------------------------------------------------------------

static int g_pipe[2];
static volatile pid_t g_reader_tid;
static volatile int g_read_result;
static volatile int g_read_errno;

static void* reader(void* arg) {
    (void)arg;
    g_reader_tid = tid_self();
    char c;
    const ssize_t n = read(g_pipe[0], &c, 1);
    g_read_errno = n < 0 ? errno : 0;
    g_read_result = (int)n;
    return NULL;
}

static void run_restart_case(int flags, int* result, int* error, int* hits) {
    pipe(g_pipe);
    install(SIGUSR1, count_handler, flags, NULL);
    g_hits = 0;
    g_reader_tid = 0;
    pthread_t thread;
    pthread_create(&thread, NULL, reader, NULL);
    while (g_reader_tid == 0) {
        sleep_ms(1);
    }
    sleep_ms(100);  // let it block in read
    send_to(g_reader_tid, SIGUSR1);
    sleep_ms(100);
    write(g_pipe[1], "x", 1);
    pthread_join(thread, NULL);
    close(g_pipe[0]);
    close(g_pipe[1]);
    *result = g_read_result;
    *error = g_read_errno;
    *hits = g_hits;
}

static void test_restart(void) {
    int result, error, hits;
    run_restart_case(SA_RESTART, &result, &error, &hits);
    check(result == 1 && hits == 1, "sa-restart-read", "read %d errno %d, handler ran %d", result,
          error, hits);
    run_restart_case(0, &result, &error, &hits);
    check(result == -1 && error == EINTR && hits == 1, "no-sa-restart-eintr",
          "read %d errno %d, handler ran %d", result, error, hits);
}

// ---- stop the world -----------------------------------------------------------

#define MUTATORS 5
#define ROUNDS 1000
#define KEY 0x5a5aa5a5u
#define SIG_SUSPEND SIGPWR
#define SIG_RESTART SIGXCPU

struct mutator {
    pthread_t thread;
    volatile pid_t tid;
    volatile uintptr_t hidden;  // the object's address ^ KEY
    uintptr_t stack_low;
    uintptr_t stack_high;
    volatile uintptr_t stopped_sp;
    ucontext_t* volatile stopped_uc;
    volatile int rt_hits;
    int kind;
};

static struct mutator g_mut[MUTATORS];
static volatile int g_stop;
static volatile int g_resume_round;
static sem_t g_ack;
static int g_rt_signal;
static int g_callback_mutator = -1;

static struct mutator* me(void) {
    const pid_t tid = tid_self();
    for (int i = 0; i < MUTATORS; ++i) {
        if (g_mut[i].tid == tid) {
            return &g_mut[i];
        }
    }
    return NULL;
}

static void suspend_handler(int sig, siginfo_t* info, void* context) {
    (void)sig, (void)info;
    struct mutator* m = me();
    if (m == NULL) {
        return;
    }
    const int round = g_resume_round;
    uintptr_t sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    m->stopped_sp = sp;
    m->stopped_uc = (ucontext_t*)context;
    sem_post(&g_ack);
    sigset_t wait_mask;
    sigfillset(&wait_mask);
    sigdelset(&wait_mask, SIG_RESTART);
    while (g_resume_round == round) {
        sigsuspend(&wait_mask);
    }
    m->stopped_sp = 0;
    sem_post(&g_ack);
}

static void restart_handler(int sig, siginfo_t* info, void* uc) {
    (void)sig, (void)info, (void)uc;
}

static void rt_handler(int sig, siginfo_t* info, void* uc) {
    (void)sig, (void)info, (void)uc;
    struct mutator* m = me();
    if (m != NULL) {
        ++m->rt_hits;
    }
}

// The object's address lives in r5 only, for the whole loop.
static void spin_in_r5(struct mutator* m) {
    __asm__ volatile(
        "ldr r5, [%[hidden]]\n"
        "eor r5, r5, %[key]\n"
        "1:\n"
        "add r6, r6, #1\n"
        "eor r6, r6, r6, lsl #3\n"
        "ldr r1, [%[stop]]\n"
        "cmp r1, #0\n"
        "beq 1b\n"
        "mov r5, #0\n"
        :
        : [hidden] "r"(&m->hidden), [key] "r"(KEY), [stop] "r"(&g_stop)
        : "r1", "r5", "r6", "memory", "cc");
}

// The address moves r5 -> r2 -> r12 -> r5, and every other copy is cleared.
static void spin_moving(struct mutator* m) {
    __asm__ volatile(
        "ldr r5, [%[hidden]]\n"
        "eor r5, r5, %[key]\n"
        "mov r2, #0\n"
        "mov r12, #0\n"
        "1:\n"
        "mov r2, r5\n"
        "mov r5, #0\n"
        "add r6, r6, #1\n"
        "mov r12, r2\n"
        "mov r2, #0\n"
        "eor r6, r6, r6, lsl #3\n"
        "mov r5, r12\n"
        "mov r12, #0\n"
        "ldr r1, [%[stop]]\n"
        "cmp r1, #0\n"
        "beq 1b\n"
        "mov r5, #0\n"
        :
        : [hidden] "r"(&m->hidden), [key] "r"(KEY), [stop] "r"(&g_stop)
        : "r1", "r2", "r5", "r6", "r12", "memory", "cc");
}

static int looper_callback(int fd, int events, void* data) {
    (void)fd, (void)events;
    spin_in_r5((struct mutator*)data);
    return 0;  // unregister
}

typedef void* (*looper_prepare_fn)(int);
typedef int (*looper_add_fd_fn)(void*, int, int, int, int (*)(int, int, void*), void*);
typedef int (*looper_poll_once_fn)(int, int*, int*, void**);

static looper_prepare_fn g_looper_prepare;
static looper_add_fd_fn g_looper_add_fd;
static looper_poll_once_fn g_looper_poll_once;

static void* mutator_main(void* arg) {
    struct mutator* m = (struct mutator*)arg;
    pthread_attr_t attr;
    void* base = NULL;
    size_t size = 0;
    pthread_getattr_np(pthread_self(), &attr);
    pthread_attr_getstack(&attr, &base, &size);
    pthread_attr_destroy(&attr);
    m->stack_low = (uintptr_t)base;
    m->stack_high = (uintptr_t)base + size;
    m->tid = tid_self();
    if (m->kind == 2) {
        // A thread inside a guest callback that a host call (the looper) made.
        int fds[2];
        pipe(fds);
        void* looper = g_looper_prepare(0);
        g_looper_add_fd(looper, fds[0], 1, 1 /* ALOOPER_EVENT_INPUT */, looper_callback, m);
        write(fds[1], "x", 1);
        int out_fd, out_events;
        void* out_data;
        g_looper_poll_once(-1, &out_fd, &out_events, &out_data);
        close(fds[0]);
        close(fds[1]);
    } else if (m->kind == 1) {
        spin_moving(m);
    } else {
        spin_in_r5(m);
    }
    return NULL;
}

static int timed_ack(void) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;
    while (sem_timedwait(&g_ack, &deadline) != 0) {
        if (errno != EINTR) {
            return 0;
        }
    }
    return 1;
}

static int find_word(uintptr_t low, uintptr_t high, uintptr_t value) {
    for (uintptr_t at = low & ~3u; at + 4 <= high; at += 4) {
        if (*(volatile uintptr_t*)at == value) {
            return 1;
        }
    }
    return 0;
}

static int register_holds(const ucontext_t* uc, uintptr_t value, int kind) {
    const struct sigcontext* sc = &uc->uc_mcontext;
    if (kind != 1) {
        return sc->arm_r5 == value;
    }
    return sc->arm_r5 == value || sc->arm_r2 == value || sc->arm_ip == value;
}

static void test_stop_the_world(void) {
    sigset_t all;
    sigfillset(&all);
    install(SIG_SUSPEND, suspend_handler, SA_RESTART, &all);
    install(SIG_RESTART, restart_handler, SA_RESTART, &all);
    g_rt_signal = SIGRTMIN + 2;
    install(g_rt_signal, rt_handler, SA_RESTART, NULL);
    sem_init(&g_ack, 0, 0);

    void* android = dlopen("libandroid.so", RTLD_NOW);
    if (android != NULL) {
        g_looper_prepare = (looper_prepare_fn)dlsym(android, "ALooper_prepare");
        g_looper_add_fd = (looper_add_fd_fn)dlsym(android, "ALooper_addFd");
        g_looper_poll_once = (looper_poll_once_fn)dlsym(android, "ALooper_pollOnce");
    }
    const int have_looper = g_looper_prepare != NULL && g_looper_add_fd != NULL &&
                            g_looper_poll_once != NULL;
    if (!have_looper) {
        printf("SKIP stw-callback-mutator: libandroid ALooper not found\n");
    }

    g_stop = 0;
    g_resume_round = 0;
    for (int i = 0; i < MUTATORS; ++i) {
        struct mutator* m = &g_mut[i];
        memset(m, 0, sizeof(*m));
        m->kind = i % 2;
        if (i == MUTATORS - 1 && have_looper) {
            m->kind = 2;
            g_callback_mutator = i;
        }
        // Allocated here, so the mutator's own stack never held the address.
        uint32_t* object = (uint32_t*)malloc(64);
        object[0] = 0xc0ffee00u + (uint32_t)i;
        m->hidden = (uintptr_t)object ^ KEY;
        object = NULL;
        pthread_create(&m->thread, NULL, mutator_main, m);
    }
    for (int i = 0; i < MUTATORS; ++i) {
        while (g_mut[i].tid == 0) {
            sleep_ms(1);
        }
    }
    sleep_ms(50);  // every mutator is in its loop

    int stack_misses = 0, register_misses = 0, timeouts = 0, rt_sent = 0, rt_missing = 0;
    int first_bad_round = -1;
    char first_bad[160] = "";
    struct timespec started, ended;
    clock_gettime(CLOCK_MONOTONIC, &started);
    for (int round = 1; round <= ROUNDS && timeouts == 0; ++round) {
        for (int i = 0; i < MUTATORS; ++i) {
            send_to(g_mut[i].tid, SIG_SUSPEND);
        }
        for (int i = 0; i < MUTATORS; ++i) {
            if (!timed_ack()) {
                ++timeouts;
                snprintf(first_bad, sizeof(first_bad), "round %d: a thread did not stop", round);
                break;
            }
        }
        if (timeouts != 0) {
            break;
        }
        for (int i = 0; i < MUTATORS; ++i) {
            struct mutator* m = &g_mut[i];
            const uintptr_t object = m->hidden ^ KEY;
            const int on_stack = find_word(m->stopped_sp, m->stack_high, object);
            const int in_register =
                m->stopped_uc != NULL && register_holds(m->stopped_uc, object, m->kind);
            if (!on_stack || !in_register) {
                stack_misses += !on_stack;
                register_misses += !in_register;
                if (first_bad_round < 0) {
                    first_bad_round = round;
                    snprintf(first_bad, sizeof(first_bad),
                             "round %d mutator %d kind %d: stack %d register %d pc 0x%x", round,
                             i, m->kind, on_stack, in_register,
                             m->stopped_uc != NULL ? (unsigned)m->stopped_uc->uc_mcontext.arm_pc
                                                   : 0u);
                }
            }
        }
        g_resume_round = round;
        for (int i = 0; i < MUTATORS; ++i) {
            send_to(g_mut[i].tid, SIG_RESTART);
        }
        for (int i = 0; i < MUTATORS; ++i) {
            if (!timed_ack()) {
                ++timeouts;
                snprintf(first_bad, sizeof(first_bad), "round %d: a thread did not resume",
                         round);
                break;
            }
        }
        if (round % 10 == 0 && timeouts == 0) {
            // A real-time signal between collections, to a running mutator.
            struct mutator* m = &g_mut[(round / 10) % MUTATORS];
            const int before = m->rt_hits;
            send_to(m->tid, g_rt_signal);
            ++rt_sent;
            for (int wait = 0; wait < 2000 && m->rt_hits == before; ++wait) {
                sleep_ms(1);
            }
            rt_missing += m->rt_hits == before;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &ended);
    const double seconds =
        (double)(ended.tv_sec - started.tv_sec) + (double)(ended.tv_nsec - started.tv_nsec) / 1e9;

    g_stop = 1;
    if (timeouts == 0) {
        for (int i = 0; i < MUTATORS; ++i) {
            pthread_join(g_mut[i].thread, NULL);
        }
    }
    int objects_ok = 1;
    for (int i = 0; i < MUTATORS; ++i) {
        const uint32_t* object = (const uint32_t*)(g_mut[i].hidden ^ KEY);
        objects_ok &= object[0] == 0xc0ffee00u + (uint32_t)i;
    }
    printf("stw: %d rounds, %d mutators (callback mutator %s), %.3fs, %.1f us per round\n",
           ROUNDS, MUTATORS, g_callback_mutator >= 0 ? "yes" : "no", seconds,
           seconds * 1e6 / ROUNDS);
    check(timeouts == 0, "stw-stop-and-resume", "%s", first_bad);
    check(stack_misses == 0, "stw-stack-scan-finds-register-pointer",
          "%d misses; first: %s", stack_misses, first_bad);
    check(register_misses == 0, "stw-ucontext-registers-exact", "%d misses; first: %s",
          register_misses, first_bad);
    check(rt_missing == 0 && rt_sent > 0, "stw-rt-signal", "%d of %d real-time signals missing",
          rt_missing, rt_sent);
    check(objects_ok, "stw-objects-intact", "an object changed");
}

// ---- waits with a timeout or a mask ----------------------------------------

static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static int blocked_now(int sig) {
    sigset_t current;
    sigprocmask(SIG_SETMASK, NULL, &current);
    return sigismember(&current, sig);
}

// _newselect normalises a timeval whose microseconds reach a second; only a
// negative field is EINVAL. Raw syscall: bionic's select() may check first.
static void test_select_timeout(void) {
    struct timeval timeout = {0, 1200000};
    const double start = now_seconds();
    const long result = syscall(__NR__newselect, 0, NULL, NULL, NULL, &timeout);
    const int error = errno;
    const double waited = now_seconds() - start;
    check(result == 0 && waited >= 1.1 && waited < 3.0, "select-usec-over-a-second",
          "result %ld errno %d, waited %.3fs", result, result < 0 ? error : 0, waited);
}

static int masked_wait(int use_pselect, long seconds, long nanoseconds, const sigset_t* mask) {
    struct timespec timeout = {seconds, nanoseconds};
    return use_pselect ? pselect(0, NULL, NULL, NULL, &timeout, mask)
                       : ppoll(NULL, 0, &timeout, mask);
}

// ppoll and pselect6 put their mask in place for the wait only: a signal the
// caller blocks but the mask lets through ends the wait and runs its handler,
// and the caller's mask is back afterwards either way.
static void test_masked_wait(int use_pselect) {
    const char* name = use_pselect ? "pselect" : "ppoll";
    char label[64];
    sigset_t usr1;
    sigset_t open;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    sigemptyset(&open);
    install(SIGUSR1, count_handler, 0, NULL);
    sigprocmask(SIG_BLOCK, &usr1, NULL);
    g_hits = 0;

    int result = masked_wait(use_pselect, 0, 20000000L, &open);
    snprintf(label, sizeof(label), "%s-timeout-restores-mask", name);
    check(result == 0 && g_hits == 0 && blocked_now(SIGUSR1), label,
          "result %d hits %d blocked %d", result, g_hits, blocked_now(SIGUSR1));

    send_to(tid_self(), SIGUSR1);
    const double start = now_seconds();
    result = masked_wait(use_pselect, 2, 0, &open);
    const int error = errno;
    const double waited = now_seconds() - start;
    snprintf(label, sizeof(label), "%s-mask-lets-pending-signal-in", name);
    check(result == -1 && error == EINTR && g_hits == 1 && waited < 1.0 && blocked_now(SIGUSR1),
          label, "result %d errno %d hits %d waited %.3fs blocked %d", result, error, g_hits,
          waited, blocked_now(SIGUSR1));

    // A mask that blocks the signal keeps it pending past the wait.
    send_to(tid_self(), SIGUSR1);
    result = masked_wait(use_pselect, 0, 20000000L, &usr1);
    snprintf(label, sizeof(label), "%s-mask-keeps-signal-pending", name);
    check(result == 0 && g_hits == 1, label, "result %d errno %d hits %d", result,
          result < 0 ? errno : 0, g_hits);
    sigprocmask(SIG_UNBLOCK, &usr1, NULL);
    snprintf(label, sizeof(label), "%s-pending-signal-after-unblock", name);
    check(g_hits == 2, label, "hits %d", g_hits);
}

// ---- working directory -----------------------------------------------------

// fchdir has only the host's name of a directory. Under the container that
// name must still lead back to the same directory: a relative open after it
// has to land where the guest's own path for that directory says. The
// container answers /data/data/<package> from the guest's data tree; the
// native reference cannot write there and skips.
static void test_fchdir(void) {
    const char* dir = "/data/data/tb32.signals/files/tb32-cwd";
    const char* probe = "/data/data/tb32.signals/files/tb32-cwd/probe";
    char saved[512];
    if (getcwd(saved, sizeof(saved)) == NULL) {
        snprintf(saved, sizeof(saved), "/");
    }
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        printf("SKIP fchdir-relative-open: mkdir %s: %s\n", dir, strerror(errno));
        return;
    }
    const int fd = open(dir, O_RDONLY | O_DIRECTORY);
    const int changed = fd >= 0 ? fchdir(fd) : -1;
    char cwd[512] = "";
    const int have_cwd = getcwd(cwd, sizeof(cwd)) != NULL;
    unlink(probe);
    const int file = open("probe", O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (file >= 0) {
        close(file);
    }
    struct stat by_guest_path;
    const int found = stat(probe, &by_guest_path) == 0;
    // The name getcwd gave must work as a directory again.
    const int again = have_cwd && chdir(cwd) == 0;
    struct stat by_cwd;
    const int found_again = again && stat("probe", &by_cwd) == 0 &&
                            by_cwd.st_ino == by_guest_path.st_ino;
    check(fd >= 0 && changed == 0 && have_cwd && file >= 0 && found && found_again,
          "fchdir-relative-open", "fd %d fchdir %d getcwd \"%s\" create %d found %d again %d",
          fd, changed, cwd, file, found, found_again);
    unlink(probe);
    if (fd >= 0) {
        close(fd);
    }
    chdir(saved);
}

// ---- SIGBUS from a shared mapping past its file ----------------------------

static volatile unsigned char* shrunk_mapping(void) {
    const char* path = "/data/data/tb32.signals/files/sigbus.bin";
    const size_t size = 16384;
    const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
        printf("sigbus: cannot create %s: %s\n", path, strerror(errno));
        return NULL;
    }
    void* mapping = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapping == MAP_FAILED) {
        printf("sigbus: mmap: %s\n", strerror(errno));
        return NULL;
    }
    ((volatile unsigned char*)mapping)[0] = 1;
    ftruncate(fd, 0);
    close(fd);
    printf("sigbus: touching %p after truncation; expect death by SIGBUS\n", mapping);
    fflush(stdout);
    return (volatile unsigned char*)mapping;
}

int tb32_sigbus_load(void) {
    volatile unsigned char* mapping = shrunk_mapping();
    if (mapping == NULL) {
        return 2;
    }
    const int value = mapping[100];
    printf("sigbus: FAIL load survived (%d)\n", value);
    return 1;
}

int tb32_sigbus_memcpy(void) {
    volatile unsigned char* mapping = shrunk_mapping();
    if (mapping == NULL) {
        return 2;
    }
    // Through a pointer so the compiler cannot inline it: the copy has to run
    // inside libc's memcpy, which the container answers on the host side.
    void* (*volatile copy_bytes)(void*, const void*, size_t) = memcpy;
    char copy[64];
    copy_bytes(copy, (const void*)(mapping + 100), sizeof(copy));
    printf("sigbus: FAIL memcpy survived (%d)\n", copy[0]);
    return 1;
}

int main(int argc, char** argv) {
    (void)argc, (void)argv;
    setvbuf(stdout, NULL, _IOLBF, 0);
    unblock_all();
    test_masks();
    test_context_edit();
    test_fault();
    test_longjmp();
    test_restart();
    test_select_timeout();
    test_masked_wait(0);
    test_masked_wait(1);
    test_fchdir();
    test_stop_the_world();
    printf("signals: %d passed, %d failed\n", g_passed, g_failed);
    fflush(stdout);
    return g_failed;
}

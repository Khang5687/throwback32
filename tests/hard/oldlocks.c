// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// oldlocks: the locks of libraries built for ARMv5 and ARMv6, hammered by
// several threads. Such code calls the kernel's helper page at 0xffff0f60 to
// 0xffff0ffc, or swaps with SWP and orders with the CP15 barriers; it has no
// LDREX of its own. The callers here do what those libraries do: they look at
// the carry flag of __kuser_cmpxchg alone, never at r0. A helper that reports a
// lost store as done, a SWP in two steps or a dropped barrier makes a total come
// out short. throwback32-run calls main(0, NULL). Prints one "ok <name>" or
// "FAIL <name> <detail>" line per check, then
// "PASS|FAIL oldlocks: <n> failure(s)"; the exit status is that count.
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>

#define THREADS 6
#define ROUNDS 100000
// A caller gives up after this many refusals in a row instead of hanging.
#define PATIENCE 20000000

#define STR(x) #x
#define ENCODED(x) STR(x)

static int failures;

static void check(const char* name, int ok, long long got, long long want) {
    if (ok) {
        printf("ok %s\n", name);
    } else {
        printf("FAIL %s got %lld, want %lld\n", name, got, want);
        ++failures;
    }
}

// 1 when the carry flag says the store was made. The helper keeps r4 to r11.
static int cmpxchg_carry(int old_value, int new_value, volatile int* cell) {
    register int r0 __asm__("r0") = old_value;
    register int r1 __asm__("r1") = new_value;
    register volatile int* r2 __asm__("r2") = cell;
    int done;
    __asm__ volatile(
        "movw r12, #0x0fc0\n"
        "movt r12, #0xffff\n"
        "blx r12\n"
        "mov %[done], #0\n"
        "adc %[done], %[done], #0\n"
        : [done] "=&r"(done), "+r"(r0), "+r"(r1), "+r"(r2)
        :
        : "r3", "r12", "lr", "cc", "memory");
    return done;
}

static int cmpxchg64_carry(const int64_t* old_value, const int64_t* new_value,
                           volatile int64_t* cell) {
    register const int64_t* r0 __asm__("r0") = old_value;
    register const int64_t* r1 __asm__("r1") = new_value;
    register volatile int64_t* r2 __asm__("r2") = cell;
    int done;
    __asm__ volatile(
        "movw r12, #0x0f60\n"
        "movt r12, #0xffff\n"
        "blx r12\n"
        "mov %[done], #0\n"
        "adc %[done], %[done], #0\n"
        : [done] "=&r"(done), "+r"(r0), "+r"(r1), "+r"(r2)
        :
        : "r3", "r12", "lr", "cc", "memory");
    return done;
}

// SWP r0, r1, [r2] and SWPB r0, r1, [r2], as words: compilers for ARMv7 refuse
// the mnemonics.
#define SWAP_FUNCTION(name, word)                                      \
    static unsigned name(unsigned value, volatile void* cell) {        \
        register unsigned r0 __asm__("r0") = 0;                        \
        register unsigned r1 __asm__("r1") = value;                    \
        register volatile void* r2 __asm__("r2") = cell;               \
        __asm__ volatile(".inst " ENCODED(word) "\n"                   \
                         : "+r"(r0) : "r"(r1), "r"(r2) : "memory");    \
        return r0;                                                     \
    }
SWAP_FUNCTION(swap_word, 0xe1020091)
SWAP_FUNCTION(swap_byte, 0xe1420091)

// SWPEQ r0, r0, [r2] (the new value and the result share a register), run only
// when `run` is set.
static unsigned swap_same_register(unsigned value, volatile unsigned* cell, int run) {
    register unsigned r0 __asm__("r0") = value;
    register volatile unsigned* r2 __asm__("r2") = cell;
    __asm__ volatile(
        "cmp %[run], #1\n"
        ".inst 0x01020090\n"
        : "+r"(r0) : "r"(r2), [run] "r"(run) : "cc", "memory");
    return r0;
}

// The ARMv6 spelling of DMB: mcr p15, 0, r0, c7, c10, 5.
static void old_barrier(void) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 5" : : "r"(0) : "memory");
}

// The same word in Thumb code, which the translator reads elsewhere.
__attribute__((target("thumb"), noinline)) static void old_barrier_thumb(void) {
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 5" : : "r"(0) : "memory");
}

static volatile int go, stuck;
static volatile int counter;
static volatile int64_t counter64 __attribute__((aligned(8)));
static volatile unsigned word_lock;
static volatile unsigned char byte_locks[4];
static volatile int guarded;  // a plain counter: only a working lock keeps it right

static void wait_for_start(void) {
    while (!go) sched_yield();
}

static void* add_cmpxchg(void* arg) {
    (void)arg;
    wait_for_start();
    for (int i = 0; i < ROUNDS; ++i) {
        int refusals = 0;
        for (;;) {
            const int seen = counter;
            if (cmpxchg_carry(seen, seen + 1, &counter)) break;
            if (++refusals == PATIENCE) {
                stuck = 1;
                return NULL;
            }
        }
    }
    return NULL;
}

// The two halves move by different steps, so a torn store shows in the total.
#define STEP64 ((INT64_C(3) << 32) + 1)

static void* add_cmpxchg64(void* arg) {
    (void)arg;
    wait_for_start();
    for (int i = 0; i < ROUNDS; ++i) {
        int refusals = 0;
        for (;;) {
            const int64_t seen = counter64;  // may be torn: then the exchange refuses
            const int64_t next = seen + STEP64;
            if (cmpxchg64_carry(&seen, &next, &counter64)) break;
            if (++refusals == PATIENCE || stuck) {
                stuck = 1;
                return NULL;
            }
        }
    }
    return NULL;
}

#define LOCK_WORKER(name, swap, lock_cell)                             \
    static void* name(void* arg) {                                     \
        (void)arg;                                                     \
        wait_for_start();                                              \
        for (int i = 0; i < ROUNDS; ++i) {                             \
            int refusals = 0;                                          \
            while (swap(1, &(lock_cell)) != 0) {                       \
                if ((++refusals & 63) == 0) sched_yield();             \
                if (refusals == PATIENCE) {                            \
                    stuck = 1;                                         \
                    return NULL;                                       \
                }                                                      \
            }                                                          \
            old_barrier();                                             \
            guarded = guarded + 1;                                     \
            old_barrier();                                             \
            (lock_cell) = 0;                                           \
        }                                                              \
        return NULL;                                                   \
    }
LOCK_WORKER(add_word_lock, swap_word, word_lock)
LOCK_WORKER(add_byte_lock, swap_byte, byte_locks[1])

// Two threads each store their own cell, pass the barrier and read the other's.
// Both reading 0 means a barrier did nothing; x86-64 shows that as well.
#define BARRIER_ROUNDS 200000
static struct { volatile int value; char apart[124]; } mine, theirs, round_open, round_done, seen;
static void (*barrier_under_test)(void);

static void* barrier_partner(void* arg) {
    (void)arg;
    for (int i = 1; i <= BARRIER_ROUNDS; ++i) {
        for (int spins = 0; __atomic_load_n(&round_open.value, __ATOMIC_ACQUIRE) != i; ++spins) {
            if (spins > 1000) sched_yield();
        }
        theirs.value = 1;
        barrier_under_test();
        seen.value = mine.value;
        __atomic_store_n(&round_done.value, i, __ATOMIC_RELEASE);
    }
    return NULL;
}

static void barrier_orders(const char* name, void (*barrier)(void)) {
    int both_missed = 0;
    pthread_t partner;
    barrier_under_test = barrier;
    round_open.value = round_done.value = 0;
    if (pthread_create(&partner, NULL, barrier_partner, NULL) != 0) {
        check(name, 0, -1, 0);
        return;
    }
    for (int i = 1; i <= BARRIER_ROUNDS; ++i) {
        mine.value = theirs.value = 0;
        __atomic_store_n(&round_open.value, i, __ATOMIC_RELEASE);
        for (volatile int delay = i & 63; delay > 0; --delay) {
        }
        mine.value = 1;
        barrier();
        const int here = theirs.value;
        for (int spins = 0; __atomic_load_n(&round_done.value, __ATOMIC_ACQUIRE) != i; ++spins) {
            if (spins > 1000) sched_yield();
        }
        both_missed += here == 0 && seen.value == 0;
    }
    pthread_join(partner, NULL);
    check(name, both_missed == 0, both_missed, 0);
}

static void hammer(void* (*worker)(void*)) {
    pthread_t threads[THREADS];
    int started = 0;
    go = 0;
    stuck = 0;
    guarded = 0;
    while (started < THREADS && pthread_create(&threads[started], NULL, worker, NULL) == 0) {
        ++started;
    }
    go = 1;
    for (int i = 0; i < started; ++i) pthread_join(threads[i], NULL);
    check("threads", started == THREADS && !stuck, stuck ? -1 : started, THREADS);
}

int main(void) {
    const long long total = (long long)THREADS * ROUNDS;
    setvbuf(stdout, NULL, _IONBF, 0);

    const int version = *(volatile int*)(uintptr_t)0xffff0ffcu;
    check("helper.version", version == 5, version, 5);

    volatile int cell = 7;
    check("cmpxchg.refuse", !cmpxchg_carry(6, 9, &cell) && cell == 7, cell, 7);
    check("cmpxchg.store", cmpxchg_carry(7, 9, &cell) && cell == 9, cell, 9);

    volatile unsigned word = 0x11223344;
    unsigned was = swap_word(0x55667788, &word);
    check("swp", was == 0x11223344 && word == 0x55667788, was, 0x11223344);
    was = swap_byte(0xaabbccdd, (volatile char*)&word + 1);
    check("swpb", was == 0x77 && word == 0x5566dd88, was, 0x77);
    was = swap_same_register(5, &word, 1);
    check("swp.same", was == 0x5566dd88 && word == 5, was, 0x5566dd88);
    was = swap_same_register(6, &word, 0);
    check("swp.skipped", was == 6 && word == 5, was, 6);

    hammer(add_cmpxchg);
    check("cmpxchg.total", counter == total, counter, total);
    hammer(add_cmpxchg64);
    check("cmpxchg64.total", counter64 == total * STEP64, counter64, total * STEP64);
    hammer(add_word_lock);
    check("swp.total", guarded == total, guarded, total);
    hammer(add_byte_lock);
    check("swpb.total", guarded == total, guarded, total);
    check("swpb.neighbours", !byte_locks[0] && !byte_locks[2] && !byte_locks[3], 1, 0);
    barrier_orders("barrier.arm", old_barrier);
    barrier_orders("barrier.thumb", old_barrier_thumb);

    printf("%s oldlocks: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures;
}

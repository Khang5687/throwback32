// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Loops that make one kind of small call, used two ways:
//
//   - the guest half of tb32-crossing-bench (crossing_bench.cpp), which times
//     the calls that need a Java runtime and a GLES library of its own;
//   - a program (main, below) that times every other call by itself, on one
//     thread and on four, and three of them on two and eight too, which shows
//     whether a call gets slower with every thread. throwback32-run calls it
//     through the JIT; the same source built as a static program (TB32_STATIC:
//     no JNI, no GLES) runs on the chip itself, in 32-bit code where it still
//     has that mode.
//     tools/bench/calls_bench.py puts the two side by side.
//
// Every loop checks its answers.

#ifndef TB32_STATIC
#include <GLES2/gl2.h>
#include <jni.h>
#endif
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum {
    kEmpty = 0,
    kDraw = 1,
    kJniCall = 2,
    kCopy64 = 3,
    kMutex = 4,
    kCopy256 = 5,
    kCopy1024 = 6,
    kCopy32 = 7,
    kJniException = 8,
    kJniCallV = 9,
    kAtomicOwn = 10,
    kAtomicShared = 11,
    kMutexShared = 12,
    kClock = 13,
    kSyscall = 14,
    kMalloc = 15,
    kGetspecific = 16,
    kSet64 = 17,
    kSet256 = 18,
    kCompare64 = 19,
    kCompare256 = 20,
    kMove64 = 21,
    kMove256 = 22,
    kLength64 = 23,
    kLength256 = 24,
    kSinf = 25,
    kPowf = 26,
};

static unsigned char g_from[4096];

// What the threads of main() fight over.
static unsigned g_atomic;
static unsigned g_locked;
static pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_key;

// The compiler may not carry an answer over from the last pass.
#define FRESH() __asm__ volatile("" : : : "memory")

__attribute__((noinline)) static int empty(int value) {
    __asm__ volatile("" : "+r"(value));
    return value;
}

static void fill_source(void) {
    for (unsigned i = 0; i < sizeof(g_from); ++i) {
        g_from[i] = (unsigned char)(i * 7 + 1);
    }
}

#ifndef TB32_STATIC
static JNIEnv* g_env;
static jobject g_object;
static jmethodID g_method;

// 0 when every call the loops need is there.
int crossing_setup(JNIEnv* env, jobject object, jclass type) {
    g_env = env;
    g_object = object;
    g_method = (*env)->GetMethodID(env, type, "add", "(I)I");
    if (g_method == NULL) {
        return 1;
    }
    // A bound element buffer makes the index pointer an offset, which is how a
    // game draws; without one the handler checks guest memory instead.
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 1);
    fill_source();
    return 0;
}

// What jni.h's C++ wrapper makes of env->CallIntMethod(...): the V entry.
static int call_int(jobject object, jmethodID method, ...) {
    va_list arguments;
    va_start(arguments, method);
    const int answer = (*g_env)->CallIntMethodV(g_env, object, method, arguments);
    va_end(arguments);
    return answer;
}
#endif

// Copies `length` bytes `count` times; `count` when the last copy is right.
static int copies(int count, size_t length) {
    // Volatile, so the copy stays a call with a length only known here.
    volatile size_t bytes = length;
    unsigned char to[1024 + 64];
    for (int i = 0; i < count; ++i) {
        memcpy(to + (i & 15) * 4, g_from + (i & 7) * 4, bytes);
    }
    const int last = count - 1;
    return memcmp(to + (last & 15) * 4, g_from + (last & 7) * 4, bytes) == 0 ? count : -1;
}

// The next five answer `count` when every call was right, like copies().
static int sets(int count, size_t length) {
    volatile size_t bytes = length;
    unsigned char to[256 + 64];
    int right = 0;
    for (int i = 0; i < count; ++i) {
        unsigned char* const at = to + (i & 7) * 4;
        memset(at, i, bytes);
        FRESH();
        right += at[0] == (unsigned char)i && at[length - 1] == (unsigned char)i;
    }
    return right;
}

static int compares(int count, size_t length) {
    volatile size_t bytes = length;
    unsigned char other[256];
    memcpy(other, g_from, sizeof(other));
    other[length - 1] ^= 0x80;  // only the last byte differs
    const int want = g_from[length - 1] < other[length - 1];
    int right = 0;
    for (int i = 0; i < count; ++i) {
        FRESH();
        right += (memcmp(g_from, other, bytes) < 0) == want;
    }
    return right;
}

// Up by four bytes, then back down: both directions of an overlapping move.
static int moves(int count, size_t length) {
    volatile size_t bytes = length;
    unsigned char data[256 + 4];
    memcpy(data, g_from, sizeof(data));
    for (int i = 0; i < count; ++i) {
        if (i & 1) {
            memmove(data, data + 4, bytes);
        } else {
            memmove(data + 4, data, bytes);
        }
        FRESH();
    }
    return memcmp((count & 1) ? data + 4 : data, g_from, length) == 0 ? count : -1;
}

static int lengths(int count, size_t length) {
    char text[256 + 1];
    memset(text, 'a', length);
    text[length] = '\0';
    int right = 0;
    for (int i = 0; i < count; ++i) {
        FRESH();
        right += strlen(text + (i & 3)) == length - (i & 3);
    }
    return right;
}

// Small blocks, sixteen alive at a time, freed in the order they came.
static int allocations(int count) {
    static const unsigned kSizes[] = {16, 24, 40, 64, 12, 100, 160, 256};
    unsigned* live[16] = {NULL};
    int right = 0;
    for (int i = 0; i < count; ++i) {
        unsigned* const old = live[i & 15];
        right += old == NULL || (old[0] == (unsigned)(i - 16) && old[2] == ~(unsigned)(i - 16));
        free(old);
        unsigned* const block = malloc(kSizes[(i ^ (i >> 4)) & 7]);
        if (block == NULL) {
            return -1;
        }
        block[0] = (unsigned)i;
        block[2] = ~(unsigned)i;
        live[i & 15] = block;
    }
    for (int i = 0; i < 16; ++i) {
        free(live[i]);
    }
    return right;
}

// The add an ARMv7 compiler makes of a relaxed atomic increment.
static inline void atomic_add(unsigned* word) {
#ifdef __arm__
    unsigned value;
    unsigned failed;
    __asm__ volatile(
        "1: ldrex %0, [%2]\n"
        "   add   %0, %0, #1\n"
        "   strex %1, %0, [%2]\n"
        "   cmp   %1, #0\n"
        "   bne   1b\n"
        : "=&r"(value), "=&r"(failed)
        : "r"(word)
        : "cc", "memory");
#else
    __atomic_fetch_add(word, 1, __ATOMIC_RELAXED);
#endif
}

static int run(int kind, int count) {
    int sum = 0;
    switch (kind) {
        case kEmpty:
            for (int i = 0; i < count; ++i) sum += empty(1);
            return sum;
#ifndef TB32_STATIC
        case kDraw:
            for (int i = 0; i < count; ++i) {
                glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
            }
            return count;
        case kJniCall:
            for (int i = 0; i < count; ++i) {
                sum += (*g_env)->CallIntMethod(g_env, g_object, g_method, 0);
            }
            return sum;
        case kJniCallV:
            for (int i = 0; i < count; ++i) sum += call_int(g_object, g_method, 0);
            return sum;
        case kJniException:
            for (int i = 0; i < count; ++i) sum += 1 + (*g_env)->ExceptionCheck(g_env);
            return sum;
#endif
        case kCopy32:
            return copies(count, 32);
        case kCopy64:
            return copies(count, 64);
        case kCopy256:
            return copies(count, 256);
        case kCopy1024:
            return copies(count, 1024);
        case kMutex: {
            pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
            for (int i = 0; i < count; ++i) {
                sum += 1 + pthread_mutex_lock(&mutex);
                pthread_mutex_unlock(&mutex);
            }
            return sum;
        }
        case kAtomicOwn: {
            unsigned word = 0;
            for (int i = 0; i < count; ++i) atomic_add(&word);
            return (int)word;
        }
        case kAtomicShared:  // main() checks the total
            for (int i = 0; i < count; ++i) atomic_add(&g_atomic);
            return count;
        case kMutexShared:  // and here
            for (int i = 0; i < count; ++i) {
                sum += 1 + pthread_mutex_lock(&g_mutex);
                ++g_locked;
                pthread_mutex_unlock(&g_mutex);
            }
            return sum;
        case kClock: {
            struct timespec last = {0, 0};
            for (int i = 0; i < count; ++i) {
                struct timespec now;
                if (clock_gettime(CLOCK_MONOTONIC, &now) == 0 && now.tv_nsec < 1000000000 &&
                    (now.tv_sec > last.tv_sec ||
                     (now.tv_sec == last.tv_sec && now.tv_nsec >= last.tv_nsec))) {
                    ++sum;
                }
                last = now;
            }
            return sum;
        }
        case kSyscall: {
            const pid_t parent = getppid();
            for (int i = 0; i < count; ++i) sum += syscall(__NR_getppid) == parent;
            return sum;
        }
        case kMalloc:
            return allocations(count);
        case kGetspecific: {
            pthread_setspecific(g_key, &sum);
            for (int i = 0; i < count; ++i) sum += pthread_getspecific(g_key) == (void*)&sum;
            return sum;
        }
        case kSet64:
            return sets(count, 64);
        case kSet256:
            return sets(count, 256);
        case kCompare64:
            return compares(count, 64);
        case kCompare256:
            return compares(count, 256);
        case kMove64:
            return moves(count, 64);
        case kMove256:
            return moves(count, 256);
        case kLength64:
            return lengths(count, 64);
        case kLength256:
            return lengths(count, 256);
        case kSinf: {
            static const float kInputs[] = {0.0f, 0.5f, 1.0f, 2.0f};
            static const float kAnswers[] = {0.0f, 0.479425538604f, 0.841470984808f, 0.909297426826f};
            for (int i = 0; i < count; ++i) {
                sum += fabsf(sinf(kInputs[i & 3]) - kAnswers[i & 3]) < 1e-6f;
            }
            return sum;
        }
        case kPowf: {
            static const float kInputs[] = {0.5f, 2.0f, 3.0f, 10.0f};
            static const float kAnswers[] = {0.176776695297f, 5.65685424949f, 15.5884572681f, 316.227766017f};
            for (int i = 0; i < count; ++i) {
                sum += fabsf(powf(kInputs[i & 3], 2.5f) - kAnswers[i & 3]) <= 1e-6f * kAnswers[i & 3];
            }
            return sum;
        }
        default:
            return -1;
    }
}

#ifndef TB32_STATIC
static long long microseconds(clockid_t clock) {
    struct timespec now;
    clock_gettime(clock, &now);
    return now.tv_sec * 1000000LL + now.tv_nsec / 1000;
}

// Runs `count` calls of `kind`. The low word is `count` when every call
// answered right, the high word the time in microseconds: the thread's own
// processor time, or the clock on the wall when `wall` is set.
unsigned long long crossing_run(int kind, int count, int wall) {
    const clockid_t clock = wall ? CLOCK_MONOTONIC : CLOCK_THREAD_CPUTIME_ID;
    run(kind, 1000);  // translated before the clock starts
    const long long start = microseconds(clock);
    const unsigned answer = (unsigned)run(kind, count);
    return (unsigned long long)(microseconds(clock) - start) << 32 | answer;
}
#endif

// ---- the program ------------------------------------------------------------

enum { kRounds = 9, kWarm = 500 };

// All of them for the calls of every_count(), every second one for the others.
static const int kThreads[] = {1, 2, 4, 8};
enum { kCounts = sizeof(kThreads) / sizeof(kThreads[0]), kMostThreads = 8 };

static int every_count(int kind) {
    return kind == kAtomicOwn || kind == kMutex || kind == kMove256;
}

static const struct {
    const char* name;
    int kind;
} kCalls[] = {
    {"empty loop", kEmpty},
    {"atomic add, own word", kAtomicOwn},
    {"atomic add, one word", kAtomicShared},
    {"mutex, own lock", kMutex},
    {"mutex, one lock", kMutexShared},
    {"clock_gettime", kClock},
    {"getppid system call", kSyscall},
    {"malloc + free", kMalloc},
    {"pthread_getspecific", kGetspecific},
    {"memcpy 32", kCopy32},
    {"memcpy 64", kCopy64},
    {"memcpy 256", kCopy256},
    {"memcpy 1024", kCopy1024},
    {"memset 64", kSet64},
    {"memset 256", kSet256},
    {"memcmp 64", kCompare64},
    {"memcmp 256", kCompare256},
    {"memmove 64", kMove64},
    {"memmove 256", kMove256},
    {"strlen 64", kLength64},
    {"strlen 256", kLength256},
    {"sinf", kSinf},
    {"powf", kPowf},
};

static double seconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

struct worker {
    pthread_t thread;
    int kind;
    int count;
    int right;
    double end;
};

static int g_ready;
static int g_go;

static void* work(void* argument) {
    struct worker* const self = argument;
    // Translated before the clock starts.
    self->right = run(self->kind, kWarm) == kWarm;
    __atomic_add_fetch(&g_ready, 1, __ATOMIC_ACQ_REL);
    while (!__atomic_load_n(&g_go, __ATOMIC_ACQUIRE)) {
        sched_yield();
    }
    self->right &= run(self->kind, self->count) == self->count;
    self->end = seconds();
    return NULL;
}

// `threads` threads make `count` calls each. The seconds from the start they
// share to the end of the last one, by the clock on the wall; `wrong` counts
// the threads and totals that are not right.
static double measure(int kind, int count, int threads, int* wrong) {
    struct worker workers[kMostThreads];
    g_atomic = 0;
    g_locked = 0;
    g_ready = 0;
    g_go = 0;
    for (int i = 0; i < threads; ++i) {
        workers[i].kind = kind;
        workers[i].count = count;
        if (pthread_create(&workers[i].thread, NULL, work, &workers[i]) != 0) {
            printf("no thread\n");
            exit(1);
        }
    }
    while (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) != threads) {
        sched_yield();
    }
    const double start = seconds();
    __atomic_store_n(&g_go, 1, __ATOMIC_RELEASE);
    double end = start;
    for (int i = 0; i < threads; ++i) {
        pthread_join(workers[i].thread, NULL);
        *wrong += !workers[i].right;
        if (workers[i].end > end) end = workers[i].end;
    }
    const unsigned total = (unsigned)threads * (unsigned)(count + kWarm);
    *wrong += (kind == kAtomicShared && g_atomic != total) || (kind == kMutexShared && g_locked != total);
    return end - start;
}

// One line a call and thread count: "<call> x<threads> <ns> right" (or wrong),
// ns per call and thread, the loop around the call included, the fastest of
// kRounds. The lines BEGIN and END let the reader check this clock against its
// own.
int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    int all_wrong = 0;
    if (pthread_key_create(&g_key, NULL) != 0) {
        return 1;
    }
    fill_source();
    const double begin = seconds();
    printf("BEGIN\n");
    fflush(stdout);
    for (unsigned c = 0; c < sizeof(kCalls) / sizeof(kCalls[0]); ++c) {
        const int kind = kCalls[c].kind;
        int wrong = 0;
        // Enough calls that the clock's own steps do not show.
        int count = 5000;
        while (count < 50000000 && measure(kind, count, 1, &wrong) < 0.004) {
            count *= 2;
        }
        const int step = every_count(kind) ? 1 : 2;
        double best[kCounts] = {1e9, 1e9, 1e9, 1e9};
        for (int round = 0; round < kRounds; ++round) {
            for (int i = 0; i < kCounts; i += step) {
                const double took = measure(kind, count, kThreads[i], &wrong);
                if (took < best[i]) best[i] = took;
            }
        }
        for (int i = 0; i < kCounts; i += step) {
            printf("%s x%d %.2f %s\n", kCalls[c].name, kThreads[i], best[i] * 1e9 / count,
                   wrong == 0 ? "right" : "wrong");
        }
        fflush(stdout);
        all_wrong += wrong;
    }
    printf("END %.3f wrong=%d\n", seconds() - begin, all_wrong);
    fflush(stdout);
    return all_wrong != 0;
}

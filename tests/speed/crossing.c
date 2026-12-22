// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Guest half of tb32-crossing-bench (crossing_bench.cpp): loops that make one
// kind of guest-to-host call, or the guest-side call a game would make in its
// place. The driver times them from outside, so nothing here traps except the
// call under test.

#include <GLES2/gl2.h>
#include <jni.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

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
};

static JNIEnv* g_env;
static jobject g_object;
static jmethodID g_method;
static unsigned char g_from[4096];

__attribute__((noinline)) static int empty(int value) {
    __asm__ volatile("" : "+r"(value));
    return value;
}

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
    for (unsigned i = 0; i < sizeof(g_from); ++i) {
        g_from[i] = (unsigned char)(i * 7 + 1);
    }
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

static int run(int kind, int count) {
    int sum = 0;
    switch (kind) {
        case kEmpty:
            for (int i = 0; i < count; ++i) sum += empty(1);
            return sum;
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
        default:
            return -1;
    }
}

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

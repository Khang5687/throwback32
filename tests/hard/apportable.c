// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The libraries of a made-up Apportable game (Objective-C brought to Android),
// one file for all of them; tests/property/library_order.cpp packs them.
//
// libv.so (TB32_ROOT) answers a path from the environment, which the game's
// Java side fills after it has loaded libv.so and before it loads the rest. The
// others ask for it in their constructor and use the answer without a check, as
// libFoundation.so does: TB32_NAME asks TB32_ASKS, which is libv.so's function
// or another library's that hands the question on. Without TB32_ASKS the library
// needs nobody.
#include <jni.h>
#include <stdlib.h>

#define JOIN2(a, b) a##b
#define JOIN(a, b) JOIN2(a, b)

#ifdef TB32_ROOT

// The name by which the container knows this libv.so.
char* __wrap_strdup(const char* text) { return (char*)text; }

const char* v_path(void) { return getenv("PACKAGE_CODE_PATH"); }

// What the game's Java side does through a native method.
void v_set(int number) {
    char text[] = "0000";
    for (int at = 3; at >= 0; --at, number /= 10) {
        text[at] = (char)('0' + number % 10);
    }
    setenv("PACKAGE_CODE_PATH", text, 1);
}

#else

static int g_number = 7;
static int g_on_load_ran;

#ifdef TB32_ASKS
const char* TB32_ASKS(void);
const char* JOIN(TB32_NAME, _path)(void) { return TB32_ASKS(); }

__attribute__((constructor)) static void start(void) {
    g_number = 0;
    for (const char* at = TB32_ASKS(); *at != '\0'; ++at) {
        g_number = g_number * 10 + *at - '0';
    }
}
#endif

// What the constructor read, times ten, plus one once JNI_OnLoad ran.
JNIEXPORT jint JNICALL JOIN(Java_dev_armbat_test_Apportable_, TB32_NAME)(JNIEnv* env, jclass type) {
    (void)env;
    (void)type;
    return g_number * 10 + g_on_load_ran;
}

#endif

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)vm;
    (void)reserved;
#ifndef TB32_ROOT
    ++g_on_load_ran;
#endif
    return JNI_VERSION_1_6;
}

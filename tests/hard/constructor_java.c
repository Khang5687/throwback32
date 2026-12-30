// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A library that calls Java from its constructor, as a fan patch of a game does
// to make the game's OBB folder before the engine looks for it: it asks the
// process for its Java VM (JNI_GetCreatedJavaVMs) long before its JNI_OnLoad.
// tests/property/constructor_java.cpp loads it and asks steps() what worked.
#include <dlfcn.h>
#include <jni.h>

static int g_steps;
static int g_on_loads;

int steps(void) { return g_steps; }
int on_loads(void) { return g_on_loads; }

__attribute__((constructor)) static void start(void) {
    typedef jint (*created_vms)(JavaVM**, jsize, jsize*);
    void* symbol = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
    if (symbol == NULL) {
        void* library = dlopen("libnativehelper.so", RTLD_NOW);
        symbol = library != NULL ? dlsym(library, "JNI_GetCreatedJavaVMs") : NULL;
    }
    JavaVM* vm = NULL;
    JNIEnv* env = NULL;
    jsize count = 0;
    if (symbol == NULL || ((created_vms)symbol)(&vm, 1, &count) != JNI_OK || count != 1) {
        return;
    }
    g_steps |= 1;
    if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK || (*env)->PushLocalFrame(env, 24) != JNI_OK) {
        return;
    }
    g_steps |= 2;
    jclass type = (*env)->FindClass(env, "java/lang/Class");
    if (type != NULL && !(*env)->ExceptionCheck(env)) {
        g_steps |= 4;
    }
    jmethodID name = type != NULL ? (*env)->GetMethodID(env, type, "getName", "()Ljava/lang/String;") : NULL;
    if (name != NULL && (*env)->CallObjectMethod(env, type, name) != NULL) {
        g_steps |= 8;
    }
    (*env)->PopLocalFrame(env, NULL);
}

// Asks for a class whose static start loads this library again, as jnlua's does.
JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)reserved;
    ++g_on_loads;
    JNIEnv* env = NULL;
    if ((*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }
    (*env)->FindClass(env, "com/example/game/LoadsItself");
    return JNI_VERSION_1_6;
}

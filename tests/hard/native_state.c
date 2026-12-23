// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// libtb32_native_state.so: a native activity that saves its state and reads
// its keys, driven by tests/runtime/native_state.cpp. Build for armeabi-v7a
// with -shared -landroid.
#include <android/input.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_given[16];
static size_t g_given_size;
static int g_main_in_create;
static AInputQueue* g_queue;
static int g_queues;

static void* on_save(ANativeActivity* activity, size_t* size) {
    (void)activity;
    char* state = malloc(6);
    memcpy(state, "level7", 6);
    *size = 6;
    return state;
}

static void on_queue(ANativeActivity* activity, AInputQueue* queue) {
    (void)activity;
    g_queue = queue;
    ++g_queues;
    AInputQueue_attachLooper(queue, ALooper_prepare(0), 1, NULL, NULL);
}

void ANativeActivity_onCreate(ANativeActivity* activity, void* saved, size_t size) {
    g_given_size = size;
    if (saved != NULL && size <= sizeof(g_given)) {
        memcpy(g_given, saved, size);
    }
    g_main_in_create = gettid() == getpid();
    activity->callbacks->onSaveInstanceState = on_save;
    activity->callbacks->onInputQueueCreated = on_queue;
}

// The size of the state onCreate got when it is the one on_save made, 0 for
// none, -1 for anything else.
int native_state_given(void) {
    if (g_given_size == 0) {
        return 0;
    }
    return g_given_size == 6 && memcmp(g_given, "level7", 6) == 0 ? 6 : -1;
}

// Whether the thread that ran onCreate was the guest's main thread. (The call
// that asks runs on a lent thread context, which has an id of its own.)
int native_state_main(void) { return g_main_in_create; }

// How often an activity was handed an input queue.
int native_state_queues(void) { return g_queues; }

// Takes one event from the queue and finishes it. Its key code, or -1.
int native_state_take(int handled) {
    AInputEvent* event = NULL;
    if (g_queue == NULL || AInputQueue_getEvent(g_queue, &event) < 0) {
        return -1;
    }
    const int code = AKeyEvent_getKeyCode(event);
    AInputQueue_finishEvent(g_queue, event, handled);
    return code;
}

int native_state_close(void) {
    AInputQueue_detachLooper(g_queue);
    return 0;
}

#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""The root module's input for a NativeActivity app: from the moment Android hands over its input queue, every
touch and key reaches the game, in order, and Android hears what the game did with it. It does not matter
whether the game has a native window: Unity's activity draws on a view of its own and never gets one, and
while the module waited for that window, Stack got no touch.

A game also hears how much of its window the soft keyboard leaves free; its window does not change with it.

The code is the part of tb32_runtime.cpp between two of its lines, with the real queue (guest_input.cpp) and the
real held keys, a made-up Android on one side and a made-up game on the other."""

import os
import shutil
import subprocess
import tempfile

import module_common as prop

SOURCE = os.path.join(prop.ROOT, "module/src/runtime/tb32_runtime.cpp")
FIRST = "std::string& g_activity_entry"
LAST = "// The class loader of an object's class"
HARNESS = r"""
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "armbat/guest_input.h"
#include "armbat/log.h"
#include "held_keys.h"

// ---- Android: the names of the NDK that the module uses.
struct AInputEvent { int type; int number; };
struct AInputQueue { std::deque<AInputEvent*> waiting; int (*ready)(int, int, void*); void* data; };
struct ALooper {};
struct ANativeWindow {};
struct ANativeActivity {};
struct ARect { std::int32_t left, top, right, bottom; };
enum { AINPUT_EVENT_TYPE_KEY = 1, AINPUT_EVENT_TYPE_MOTION = 2, ALOOPER_POLL_CALLBACK = -2, ALOOPER_EVENT_INPUT = 1 };
std::string g_android, g_game;  // what each side heard

int AInputEvent_getType(const AInputEvent* event) { return event->type; }
float AMotionEvent_getX(const AInputEvent* event, size_t) { return static_cast<float>(event->number); }
int AKeyEvent_getKeyCode(const AInputEvent* event) { return event->number; }
size_t AMotionEvent_getPointerCount(const AInputEvent*) { return 1; }
#define NOTHING(name) int name(const AInputEvent*) { return 0; }
#define NOTHING_AT(name) int name(const AInputEvent*, size_t) { return 0; }
NOTHING(AInputEvent_getSource) NOTHING(AInputEvent_getDeviceId)
NOTHING(AKeyEvent_getAction) NOTHING(AKeyEvent_getMetaState) NOTHING(AKeyEvent_getRepeatCount)
NOTHING(AKeyEvent_getFlags) NOTHING(AKeyEvent_getScanCode) NOTHING(AKeyEvent_getDownTime)
NOTHING(AKeyEvent_getEventTime) NOTHING(AMotionEvent_getAction) NOTHING(AMotionEvent_getMetaState)
NOTHING(AMotionEvent_getButtonState) NOTHING(AMotionEvent_getFlags) NOTHING(AMotionEvent_getEdgeFlags)
NOTHING(AMotionEvent_getDownTime) NOTHING(AMotionEvent_getEventTime)
NOTHING_AT(AMotionEvent_getPointerId) NOTHING_AT(AMotionEvent_getY) NOTHING_AT(AMotionEvent_getRawX)
NOTHING_AT(AMotionEvent_getRawY) NOTHING_AT(AMotionEvent_getPressure) NOTHING_AT(AMotionEvent_getSize)
NOTHING_AT(AMotionEvent_getTouchMajor) NOTHING_AT(AMotionEvent_getTouchMinor) NOTHING_AT(AMotionEvent_getToolType)

ALooper* ALooper_forThread() { static ALooper looper; return &looper; }
int ALooper_addFd(ALooper*, int, int, int, int (*)(int, int, void*), void*) { return 1; }
void AInputQueue_attachLooper(AInputQueue* queue, ALooper*, int, int (*ready)(int, int, void*), void* data) {
    queue->ready = ready;
    queue->data = data;
}
void AInputQueue_detachLooper(AInputQueue* queue) { queue->ready = nullptr; }
int AInputQueue_getEvent(AInputQueue* queue, AInputEvent** event) {
    if (queue->waiting.empty()) return -1;
    *event = queue->waiting.front();
    queue->waiting.pop_front();
    return 0;
}
int AInputQueue_preDispatchEvent(AInputQueue*, AInputEvent*) { return 0; }
void AInputQueue_finishEvent(AInputQueue*, AInputEvent* event, int handled) {
    g_android += " " + std::to_string(event->number) + (handled ? "+" : "-");
}
void ANativeWindow_acquire(ANativeWindow*) {}

// ---- The guest world. The game reads its queue once it was told of one, as GuestContainer tells it.
namespace armbat {
void SetHostNativeActivity(void*) {}
void LogWrite(LogLevel, const char*, const char*, ...) {}
void LogText(LogLevel, const char*, std::string_view) {}

class GuestContainer {
public:
    std::string NotifyNative(int, std::uint32_t, bool) { return std::string(); }
    std::string NotifyContentRect(const std::array<std::int32_t, 4>& rect) {
        for (const std::int32_t edge : rect) g_game += " " + std::to_string(edge);
        return std::string();
    }
    std::vector<std::uint8_t> SaveNativeState() { return {}; }
    std::uint32_t NativeWindow() const { return window_; }
    std::string SetNativeWindow(void* window) {
        window_ = window != nullptr ? 1 : 0;
        return window != nullptr ? SetNativeInputQueue() : std::string();
    }
    std::string SetNativeInputQueue() {
        GuestInputQueue::Instance().Attach();
        return std::string();
    }

private:
    std::uint32_t window_ = 0;
};
}  // namespace armbat

armbat::GuestContainer* g_container = nullptr;
#include "part.inc"

// argv: Q/q the platform's queue comes/goes, W/w the window does, T<n> a touch at x = n, K<n> a key the game takes,
// B<n> a key it leaves alone, C<n> the keyboard leaves the window's upper n rows free.
int main(int argc, char** argv) {
    g_container = new armbat::GuestContainer;
    ANativeWindow window;
    AInputQueue* queue = nullptr;
    for (int index = 1; index < argc; ++index) {
        const char what = argv[index][0];
        const int number = atoi(argv[index] + 1);
        if (what == 'Q') {
            queue = new AInputQueue();
            HostOnInputQueueCreated(nullptr, queue);
        } else if (what == 'q') {
            HostOnInputQueueDestroyed(nullptr, queue);
        } else if (what == 'W') {
            HostOnNativeWindowCreated(nullptr, &window);
        } else if (what == 'w') {
            HostOnNativeWindowDestroyed(nullptr, &window);
        } else if (what == 'C') {
            const ARect rect = {1, 2, 1920, number};
            HostOnContentRectChanged(nullptr, &rect);
        } else {
            queue->waiting.push_back(new AInputEvent{what == 'T' ? AINPUT_EVENT_TYPE_MOTION : AINPUT_EVENT_TYPE_KEY, number});
            queue->ready(0, 0, queue->data);
            armbat::InputEvent event;
            while (armbat::GuestInputQueue::Instance().Pop(&event)) {
                g_game += " " + std::to_string(event.type == AINPUT_EVENT_TYPE_KEY
                                                   ? event.key_code : static_cast<int>(event.pointers[0].x));
                armbat::GuestInputQueue::Instance().Answer(event.ticket, what != 'B');
            }
        }
    }
    printf("%s\n%s\n", g_game.c_str(), g_android.c_str());
    return 0;
}
"""


def build(folder):
    with open(SOURCE) as f:
        text = f.read()
    with open(os.path.join(folder, "part.inc"), "w") as f:
        f.write(text[text.index(FIRST):text.index(LAST)])
    with open(os.path.join(folder, "harness.cpp"), "w") as f:
        f.write(HARNESS)
    os.mkdir(os.path.join(folder, "android"))
    with open(os.path.join(folder, "android/log.h"), "w") as f:
        f.write("#pragma once\n")
    program = os.path.join(folder, "harness")
    subprocess.run(["c++", "-std=c++20", "-g", "-fsanitize=address,undefined", "-I" + folder,
                    "-I" + os.path.join(prop.ROOT, "runtime/include"), "-I" + os.path.dirname(SOURCE),
                    os.path.join(folder, "harness.cpp"), os.path.join(prop.ROOT, "runtime/src/hle/guest_input.cpp"),
                    "-o", program], check=True)
    return program


def life(random):
    """An activity's windows as Android opens and closes them, with input whenever it has a queue."""
    own_view = random.random() < 0.5  # Window.takeSurface(null): no native window, ever
    steps, sent, heard = [], [], []

    def some_input():
        for _ in range(random.randrange(4)):
            kind, number = random.choice("TTTKBC"), random.randrange(1, 2000)
            steps.append(kind + str(number))
            heard.extend(["1", "2", "1920", str(number)] if kind == "C" else [str(number)])
            if kind != "C":
                sent.append((kind, number))

    for _ in range(random.randrange(1, 4)):  # the activity's window goes and comes back
        steps.append("Q")
        some_input()
        for _ in range(random.randrange(3)):  # the surface goes when the activity is in the background
            if not own_view:
                steps.append("W")
            some_input()
            if not own_view:
                steps.append("w")
        steps.append("q")
    run = subprocess.run([program] + steps, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
    if run.returncode != 0:
        return "%s: exit %d, %s" % (" ".join(steps), run.returncode, run.stderr.decode()[-400:])
    game, android = run.stdout.decode().split("\n")[:2]
    if game.split() != heard:
        return "%s: the game got '%s'" % (" ".join(steps), game.strip())
    if android.split() != [str(number) + ("-" if kind == "B" else "+") for kind, number in sent]:
        return "%s: Android heard '%s'" % (" ".join(steps), android.strip())


folder = tempfile.mkdtemp(prefix="tb32-input-")
try:
    program = build(folder)
    prop.check("input: every touch, key and content rect reaches the game", 300, life)
finally:
    shutil.rmtree(folder)
prop.finish()

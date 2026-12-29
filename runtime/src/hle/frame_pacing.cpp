// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The platform's half of armbat/frame_pacing.h: the thread that follows the
// panel's refresh rate, the timer behind the guest's refreshes, the wait before
// a frame is shown, and the two ways Java shows and counts frames.
#include "armbat/frame_pacing.h"

#include <EGL/egl.h>
#include <android/choreographer.h>
#include <android/looper.h>

#include <dlfcn.h>
#include <pthread.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include "armbat/hle.h"
#include "armbat/log.h"
#include "frame_pacing_rules.h"

namespace armbat::pacing {
namespace {

constexpr char kTag[] = "Armbat";
constexpr std::int64_t kMillisecondNs = 1'000'000;

std::atomic<std::int64_t> g_guest_period{PeriodOf(kDefaultRate)};
std::atomic<std::uint32_t> g_frames_shown{0};
std::atomic<std::int64_t> g_panel_period{0};  // 0 until the platform says it

std::int64_t Now() {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * kSecondNs + now.tv_nsec;
}

timespec TimeOf(std::int64_t nanos) {
    return {static_cast<time_t>(nanos / kSecondNs), static_cast<long>(nanos % kSecondNs)};
}

double RateOf(std::int64_t period) {
    return static_cast<double>(kSecondNs) / static_cast<double>(period);
}

// ---- the panel -----------------------------------------------------------------

void LogState() {
    const std::int64_t panel = g_panel_period.load(std::memory_order_relaxed);
    const std::int64_t guest = GuestPeriod();
    if (panel > 0) {
        ARMBAT_LOG_INFO(kTag, "pace: the panel runs at %.1f Hz, the game at %.1f Hz: %s", RateOf(panel),
                        RateOf(guest),
                        Outruns(panel, guest) ? "the game gets its own clock" : "the panel sets the pace");
    }
}

// The platform calls this once after the registration and on every change. With
// a frame rate override (a 120 Hz panel that serves this app 60) the period is
// the app's, and the platform's own ticks have it too.
void OnPanelPeriod(std::int64_t period, void*) {
    if (period > 0 && g_panel_period.exchange(period, std::memory_order_relaxed) != period) {
        LogState();
    }
}

void WatchPanel() {
    ::pthread_setname_np(::pthread_self(), "tb32-panel");
    ALooper_prepare(0);
    AChoreographer* const choreographer = AChoreographer_getInstance();
    if (choreographer == nullptr) {
        ARMBAT_LOG_WARN(kTag, "pace: no choreographer, the panel's rate stays unknown");
        return;
    }
    AChoreographer_registerRefreshRateCallback(choreographer, OnPanelPeriod, nullptr);
    while (ALooper_pollOnce(-1, nullptr, nullptr, nullptr) != ALOOPER_POLL_ERROR) {
    }
}

bool Enabled() {
    static const bool enabled = [] {
        const std::string value = LogSwitch("debug.armbat.frame_pacing");
        if (!value.empty() && value[0] == '0') {
            ARMBAT_LOG_INFO(kTag, "pace: off (switch)");
            return false;
        }
        std::thread(WatchPanel).detach();
        return true;
    }();
    return enabled;
}

// ---- refreshes -------------------------------------------------------------------

// The guest's refreshes on one looper thread: a timer on its looper.
class LooperTicks {
public:
    explicit LooperTicks(ALooper* looper) : looper_(looper) { ALooper_acquire(looper_); }
    LooperTicks(const LooperTicks&) = delete;
    LooperTicks& operator=(const LooperTicks&) = delete;
    ~LooperTicks() {
        if (timer_ >= 0) {
            ALooper_removeFd(looper_, timer_);
            ::close(timer_);
        }
        ALooper_release(looper_);
    }

    bool Post(std::int64_t delay, TickWork work) {
        const std::lock_guard lock(mutex_);
        if (timer_ < 0 && !Open()) {
            return false;
        }
        queue_.Post(Now(), delay, GuestPeriod(), std::move(work));
        Arm();
        return true;
    }

private:
    bool Open() {
        const int timer = ::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (timer < 0) {
            return false;
        }
        if (ALooper_addFd(looper_, timer, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, OnTimer, this) != 1) {
            ::close(timer);
            return false;
        }
        timer_ = timer;
        return true;
    }

    void Arm() {
        const std::int64_t next = queue_.Next();
        if (next != armed_) {
            armed_ = next;
            const itimerspec when{.it_interval = {}, .it_value = TimeOf(next)};  // 0 disarms
            ::timerfd_settime(timer_, TFD_TIMER_ABSTIME, &when, nullptr);
        }
    }

    static int OnTimer(int timer, int, void* self) {
        std::uint64_t expirations = 0;
        if (::read(timer, &expirations, sizeof(expirations)) == sizeof(expirations)) {
            static_cast<LooperTicks*>(self)->Tick();
        }
        return 1;
    }

    void Tick() {
        const std::int64_t now = Now();
        std::vector<TickWork> due;
        {
            const std::lock_guard lock(mutex_);
            due = queue_.Take(now);
            armed_ = 0;  // it fired
            Arm();
        }
        // A thread that comes late gets the newest refresh, as from a
        // choreographer that skipped frames.
        const std::int64_t frame_time = TickAt(now, GuestPeriod());
        for (const TickWork& work : due) {
            work(frame_time);
        }
    }

    ALooper* const looper_;
    std::mutex mutex_;  // guards what follows
    int timer_ = -1;
    std::int64_t armed_ = 0;
    TickQueue<TickWork> queue_;
};

// Owned by the looper's thread, so the timer goes when the thread does.
std::shared_ptr<LooperTicks> ThreadTicks() {
    static thread_local std::shared_ptr<LooperTicks> ticks;
    if (ticks == nullptr) {
        if (ALooper* const looper = ALooper_forThread()) {
            ticks = std::make_shared<LooperTicks>(looper);
        }
    }
    return ticks;
}

std::mutex g_choreographer_mutex;
std::unordered_map<const void*, std::weak_ptr<LooperTicks>> g_choreographers;

// ---- frames ------------------------------------------------------------------------

std::mutex g_target_mutex;
std::unordered_map<const void*, SwapPacer> g_targets;

// ---- Java ----------------------------------------------------------------------------

// One postFrameCallback the timer serves. Lives on one thread.
struct JavaFrame {
    JavaFrame(JNIEnv* env, jobject posted) : callback(env->NewGlobalRef(posted)) { env->GetJavaVM(&vm); }
    JavaFrame(const JavaFrame&) = delete;
    JavaFrame& operator=(const JavaFrame&) = delete;
    ~JavaFrame() {
        JNIEnv* env = nullptr;
        // At the exit of a thread that already left Java the reference stays.
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
            env->DeleteGlobalRef(callback);
        }
    }

    JavaVM* vm = nullptr;
    const jobject callback;
    bool removed = false;
};

thread_local std::vector<std::weak_ptr<JavaFrame>> t_java_frames;

struct JavaApi {
    jclass looper = nullptr;
    jclass choreographer = nullptr;
    jmethodID my_looper = nullptr;
    jmethodID get_instance = nullptr;
    jmethodID do_frame = nullptr;
};

jclass GlobalClass(JNIEnv* env, const char* name) {
    jclass const local = env->FindClass(name);
    auto* const global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    return global;
}

const JavaApi& Java(JNIEnv* env) {
    static const JavaApi api = [env] {
        JavaApi table;
        table.looper = GlobalClass(env, "android/os/Looper");
        table.choreographer = GlobalClass(env, "android/view/Choreographer");
        jclass const callback = env->FindClass("android/view/Choreographer$FrameCallback");
        table.my_looper = env->GetStaticMethodID(table.looper, "myLooper", "()Landroid/os/Looper;");
        table.get_instance = env->GetStaticMethodID(table.choreographer, "getInstance",
                                                    "()Landroid/view/Choreographer;");
        table.do_frame = env->GetMethodID(callback, "doFrame", "(J)V");
        env->DeleteLocalRef(callback);
        return table;
    }();
    return api;
}

void RunJavaFrame(const JavaFrame& frame, std::int64_t frame_time) {
    JNIEnv* env = nullptr;
    // An exception a callback leaves behind is the looper's to throw, in Java,
    // as after a real refresh; the callbacks after it are not run then.
    if (!frame.removed && frame.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK &&
        !env->ExceptionCheck()) {
        env->CallVoidMethod(frame.callback, Java(env).do_frame, static_cast<jlong>(frame_time));
    }
}

struct EglApi {
    EGLBoolean (*swap)(EGLDisplay, EGLSurface) = nullptr;
    EGLDisplay (*display)() = nullptr;
    EGLSurface (*surface)(EGLint) = nullptr;
};
EglApi g_egl;  // filled before the native below is registered

// com.google.android.gles_jni.EGLImpl.eglSwapBuffers. GLSurfaceView, and every
// other caller, swaps the surface that is current: EGL refuses another one.
jboolean JNICALL SwapFromJava(JNIEnv* env, jobject, jobject display, jobject surface) {
    if (display == nullptr || surface == nullptr) {
        env->ThrowNew(env->FindClass("java/lang/IllegalArgumentException"), nullptr);
        return JNI_FALSE;
    }
    EGLSurface const current = g_egl.surface(EGL_DRAW);
    BeforePresent(current);
    return g_egl.swap(g_egl.display(), current) == EGL_TRUE ? JNI_TRUE : JNI_FALSE;
}

}  // namespace

void SetGuestRate(float rate) {
    g_guest_period.store(PeriodOf(rate), std::memory_order_relaxed);
    LogState();
}

std::int64_t GuestPeriod() { return g_guest_period.load(std::memory_order_relaxed); }

bool PanelOutruns() {
    return Enabled() && Outruns(g_panel_period.load(std::memory_order_relaxed), GuestPeriod());
}

std::int64_t ReportedPeriod(std::int64_t panel_period) {
    return Enabled() && Outruns(panel_period, GuestPeriod()) ? GuestPeriod() : panel_period;
}

float ReportedRate(float panel_rate) {
    return panel_rate > 0.0f && Enabled() && Outruns(PeriodOf(panel_rate), GuestPeriod())
               ? static_cast<float>(RateOf(GuestPeriod()))
               : panel_rate;
}

std::uint32_t FramesShown() { return g_frames_shown.load(std::memory_order_relaxed); }

void BeforePresent(const void* target) {
    g_frames_shown.fetch_add(1, std::memory_order_relaxed);
    if (target == nullptr || !Enabled()) {
        return;
    }
    const bool outrun = PanelOutruns();
    const std::int64_t now = Now();
    std::int64_t go = 0;
    {
        const std::lock_guard lock(g_target_mutex);
        go = g_targets[target].Offer(now, GuestPeriod(), outrun);
    }
    if (go > now) {
        const timespec until = TimeOf(go);
        while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr) == EINTR) {
        }
    }
}

void NoteSwapInterval(const void* target, int interval) {
    if (target != nullptr) {
        const std::lock_guard lock(g_target_mutex);
        g_targets[target].SetInterval(interval);
    }
}

void ForgetTarget(const void* target) {
    const std::lock_guard lock(g_target_mutex);
    g_targets.erase(target);
}

void AdoptChoreographer(const void* choreographer) {
    if (std::shared_ptr<LooperTicks> ticks = ThreadTicks()) {
        const std::lock_guard lock(g_choreographer_mutex);
        g_choreographers[choreographer] = ticks;
    }
}

bool PostTick(const void* choreographer, std::int64_t delay_ms, TickWork work) {
    std::shared_ptr<LooperTicks> ticks;
    {
        const std::lock_guard lock(g_choreographer_mutex);
        const auto it = g_choreographers.find(choreographer);
        if (it != g_choreographers.end()) {
            ticks = it->second.lock();
        }
    }
    return ticks != nullptr && ticks->Post(delay_ms * kMillisecondNs, std::move(work));
}

bool PostJavaFrame(JNIEnv* env, jobject choreographer, jobject callback, std::int64_t delay_ms) {
    if (callback == nullptr || env->ExceptionCheck()) {
        return false;  // the platform's to answer
    }
    // Choreographer.getInstance throws on a thread without a Java looper, and a
    // choreographer of another thread has its looper there, not here.
    const JavaApi& java = Java(env);
    jobject const looper = env->CallStaticObjectMethod(java.looper, java.my_looper);
    if (looper == nullptr) {
        return false;
    }
    env->DeleteLocalRef(looper);
    jobject const own = env->CallStaticObjectMethod(java.choreographer, java.get_instance);
    const bool here = env->IsSameObject(own, choreographer) == JNI_TRUE;
    env->DeleteLocalRef(own);
    const std::shared_ptr<LooperTicks> ticks = here ? ThreadTicks() : nullptr;
    if (ticks == nullptr) {
        return false;
    }
    auto frame = std::make_shared<JavaFrame>(env, callback);
    std::erase_if(t_java_frames, [](const std::weak_ptr<JavaFrame>& old) { return old.expired(); });
    t_java_frames.push_back(frame);
    return ticks->Post(delay_ms * kMillisecondNs, [frame = std::move(frame)](std::int64_t frame_time) {
        RunJavaFrame(*frame, frame_time);
    });
}

void RemoveJavaFrame(JNIEnv* env, jobject callback) {
    for (const std::weak_ptr<JavaFrame>& posted : t_java_frames) {
        const std::shared_ptr<JavaFrame> frame = posted.lock();
        if (frame != nullptr && env->IsSameObject(frame->callback, callback) == JNI_TRUE) {
            frame->removed = true;
        }
    }
}

void PaceJavaSwaps(JNIEnv* env) {
    static std::once_flag once;
    std::call_once(once, [env] {
        void* const library = Enabled() ? ::dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL) : nullptr;
        if (library == nullptr) {
            return;
        }
        g_egl.swap = reinterpret_cast<decltype(g_egl.swap)>(::dlsym(library, "eglSwapBuffers"));
        g_egl.display = reinterpret_cast<decltype(g_egl.display)>(::dlsym(library, "eglGetCurrentDisplay"));
        g_egl.surface = reinterpret_cast<decltype(g_egl.surface)>(::dlsym(library, "eglGetCurrentSurface"));
        jclass const egl = env->FindClass("com/google/android/gles_jni/EGLImpl");
        const JNINativeMethod method = {
            "eglSwapBuffers",
            "(Ljavax/microedition/khronos/egl/EGLDisplay;Ljavax/microedition/khronos/egl/EGLSurface;)Z",
            reinterpret_cast<void*>(SwapFromJava)};
        const bool paced = g_egl.swap != nullptr && g_egl.display != nullptr && g_egl.surface != nullptr &&
                           egl != nullptr && env->RegisterNatives(egl, &method, 1) == JNI_OK;
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        if (egl != nullptr) {
            env->DeleteLocalRef(egl);
        }
        ARMBAT_LOG_INFO(kTag, "pace: frames shown from Java are %s", paced ? "paced too" : "not paced");
    });
}

}  // namespace armbat::pacing

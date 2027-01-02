// Modified for Throwback32: GuestNatives.windowSurfaces; loadArchive takes the split APKs of a split install; a guest JNI_OnLoad runs inside a LibraryEntryScope; GuestNatives.dispatchActivityResult calls the hidden Activity.dispatchActivityResult, looked up from a trusted thread; GuestNatives.activity hands GuestNatives.setWindowFlags to ANativeActivity_setWindowFlags; a motion event carries MotionEvent.getButtonState; GuestNatives.activityCallbacks calls Activity's private Pre/Post lifecycle-callback dispatch the same way as dispatchActivityResult.
// Also: GuestNatives.activity hands GuestNatives.setWindowFormat to ANativeActivity_setWindowFormat; guest stdout/stderr reach the log one line per record (LineLogSink); GuestNatives.loadGuestFile loads an ARMv7 library file the guest System.loads by path (SoLoader's unpacked superpack). The container and the two locks around it are never destroyed (an exit() with guest threads still running). GuestNatives.libraryLoaded opens an archive library when the Java side loads it. GuestNatives.trustedDeclaredField looks up a hidden platform field from a trusted thread. GuestNatives.setReadOnlyDexEnforced turns the platform's read-only rule for dynamically loaded dex files off for an archive that targets below API 34, as a device has it.
// Also: loadArchive gives the VM the archive's target SDK (not below 26) before any of its code runs, so the platform's non-SDK interface lists answer the archive as a device answers it.
// Also: loadArchive turns off the platform's compat changes that close the max-target-p and max-target-q lists (and meta-reflection) for an archive that targets below them, as the zygote does for an application.
// Also: loadArchive gives Android's graphics code, Message and the array classes the archive's target SDK, as the platform does when it starts an application (kTargetRules).
// Also: GuestNatives.create takes the native activity's saved state and saveState answers the next one; a key the archive's native loop left alone comes back through GuestNatives.keyRefused.
// Also: GuestNatives.prepareLibrary unpacks a library of an archive that was not started yet.
// Also: GuestNatives.framesShown counts the frames the guest showed (frame_pacing.h).
// Also: GuestNatives.exiting ends the process first thing in exit(); GuestNatives.finishTranslations saves the last translations before a kill.
// Also: GuestNatives.libraryLoaded and loadGuestFile take the class loader the library is loaded for (LibraryEntryScope).
// Also: GuestNatives.registerNatives sends the guest's native Dialog.show and Toast.show calls to GuestUi (JniBridge::ShowThrough), and its native PendingIntent factories to GuestPendingIntents (MakePendingThrough).
// Also: GuestNatives.libraryLoaded takes the path a System.load gave (LibraryPath).
// Also: GuestNatives.windowFocus, windowResized and contentRect tell the archive's native activity of its window's focus, size and free part.
#include <jni.h>

#include <android/log.h>

#include "armbat/log.h"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <set>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/frame_pacing.h"
#include "armbat/guest_apk.h"
#include "armbat/guest_container.h"
#include "armbat/guest_input.h"
#include "armbat/guest_kernel.h"
#include "armbat/guest_stdio.h"
#include "armbat/hle.h"
#include "armbat/jni_bridge.h"

namespace {

// Never destroyed: the process's exit() (a guest's System.exit or
// Runtime.exit goes to the real one) runs static destructors while guest
// threads still run on the container's kernel, HLE table and arena. A
// destroyed container there is a use-after-free, and a destroyed mutex a
// FORTIFY abort; the process ends a moment later anyway.
std::mutex& g_mutex = *new std::mutex;
std::unique_ptr<armbat::GuestContainer>& g_container =
    *new std::unique_ptr<armbat::GuestContainer>;

// Held while the guest's Java side loads a library (libraryLoaded,
// loadGuestFile). Recursive: a JNI_OnLoad may load another library from the
// same thread, which the platform allows. Never g_mutex: the load is reached
// from inside a guest Java call that may already hold it.
std::recursive_mutex& g_library_mutex = *new std::recursive_mutex;  // see g_mutex
// The library files loaded, by real path: the platform loads a file once per
// process, and a second load of it does nothing.
std::set<std::string> g_guest_files;

// Whether the archive's native world is up. A touch can only arrive once its
// window exists, and the flag keeps the UI thread out of the container's mutex:
// a lifecycle callback may be running guest code on another thread, and the
// finger must not wait for it.
std::atomic<bool> g_input_live{false};

// GuestNatives.keyRefused(KeyEvent); the class is a global reference.
jclass g_key_class = nullptr;
jmethodID g_key_refused = nullptr;

// The ticket of a gamepad's stick, hat or trigger, which no reference has. On a
// device Android turns such an event into arrow keys when nobody took it, but
// the archive answers later, on its own thread. So the last answer stands for
// the next event too; a moving stick sends many.
constexpr std::uint64_t kStickTicket = 1;
std::atomic<bool> g_stick_refused{false};

// The archive's answer to a key: the ticket is a global reference to its
// KeyEvent, given back here. A key it left alone goes on to its activity.
void KeyAnswered(std::uint64_t ticket, bool handled) {
    if (ticket == kStickTicket) {
        g_stick_refused.store(!handled, std::memory_order_relaxed);
        return;
    }
    armbat::JniBridge* bridge = armbat::CurrentJniBridge();
    JNIEnv* env = bridge != nullptr ? bridge->HostEnvironment() : nullptr;
    if (env == nullptr) {
        return;
    }
    auto* event = reinterpret_cast<jobject>(static_cast<std::uintptr_t>(ticket));
    if (!handled && g_key_refused != nullptr && !env->ExceptionCheck()) {
        env->CallStaticVoidMethod(g_key_class, g_key_refused, event);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    }
    env->DeleteGlobalRef(event);
}

// The first touch of a launch: a report then says whether the window received
// one at all and in which pixels the archive sees it, which is the first thing
// to check when a title ignores the screen.
std::atomic<bool> g_first_touch{true};

// A zygote child's standard streams go to /dev/null, so guest printf output is
// only visible in logcat if we copy it there ourselves. The sink is installed
// here rather than in the launch path because every guest write goes through it.
void InstallLogSink() {
    static std::once_flag installed;
    std::call_once(installed, [] { armbat::SetStdioSink(armbat::LineLogSink()); });
}
std::string g_archive;
std::string g_cache;
std::string g_loaded;
std::string g_last_report;

// logcat splits on newlines anyway; doing it here keeps one guest line per
// record instead of one giant blob.
void LogLines(const std::string& text) {
    ARMBAT_LOG_TEXT(armbat::LogLevel::Info, "Armbat", text);
}

std::string StringOf(JNIEnv* env, jstring value) {
    if (value == nullptr) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) {
        return {};
    }
    std::string text(chars);
    env->ReleaseStringUTFChars(value, chars);
    return text;
}

std::vector<std::string> StringsOf(JNIEnv* env, jobjectArray values) {
    std::vector<std::string> texts;
    const jsize count = values != nullptr ? env->GetArrayLength(values) : 0;
    for (jsize index = 0; index < count; ++index) {
        auto* item = static_cast<jstring>(env->GetObjectArrayElement(values, index));
        texts.push_back(StringOf(env, item));
        env->DeleteLocalRef(item);
    }
    return texts;
}

// Maps every ARMv7 library of the archive once. A second visit would map a
// second copy and run its initializers again.
std::string EnsureLoaded(JNIEnv* env, const std::string& apk, const std::string& cache,
                         std::uint32_t target_sdk, const std::string& data_root,
                         const std::string& obb_root, const std::string& package_name,
                         const std::string& shared_root, const std::vector<std::string>& splits) {
    if (g_container && apk == g_loaded) {
        return g_last_report;
    }
    if (!g_container) {
        g_container = std::make_unique<armbat::GuestContainer>();
    }
    // Before Start: the kernel's path mapper and the native activity's paths are
    // built from these, and neither is rebuilt once the guest is up.
    g_container->SetGuestStorage(data_root, obb_root, package_name, shared_root);
    std::string error;
    std::string text;
    try {
        if (!g_container->Start(&error)) {
            text = "error: " + error + "\n";
        } else {
            text = g_container->LoadApk(apk, cache, target_sdk, &error, splits);
            g_loaded = error.empty() ? apk : std::string();
        }
    } catch (const std::exception& failure) {
        text = std::string("error: ") + failure.what() + "\n";
    }
    g_last_report = text;
    LogLines(text);
    return text;
}

// The platform decides a non-SDK (hidden) member access by the target SDK the
// VM was given, not by the caller: a member on the max-target-q list is open
// to an application that targets 29 or below. This process targets the
// current SDK, so every such access the archive made was denied, while the
// same archive on a device is let through: Speedtest (target 29) reaches
// Conscrypt's OpenSSLSocketImpl.getAlpnSelectedProtocol through gRPC's OkHttp
// platform, which ends in an AssertionError when the method is not found.
//
// VMRuntime.setTargetSdkVersion is what the platform calls at bind time with
// the application's target. It is hidden from this application's classes, so
// it is called from a thread without Java frames, like WriteTrustedField. The
// process only ever moves down, to the archive's target: an archive that
// targets the current SDK leaves it as it is. The lowest value given is 26:
// every target up to 27 gets the same answers from the lists, and the
// platform's own pre-O behaviour switches (the dynamic linker's among them)
// stay off for this process, which is 64-bit code of the current SDK.
//
// The target SDK alone does not open the max-target-p and max-target-q
// lists: the platform decides those two by compat changes, which the zygote
// turns off for an application that targets below them
// (RuntimeInit.applicationInit -> VMRuntime.setDisabledCompatChanges). With
// only the target SDK at 29, Speedtest's getAlpnSelectedProtocol (max-target-q)
// was still denied. kArchiveCompatChanges lists the platform's own changes and
// the last target each one stays off for; the ones the archive's target
// keeps off join the set the process already has.
struct ArchiveCompatChange {
    jlong id;
    int last_target_off;
    const char* name;
};
constexpr ArchiveCompatChange kArchiveCompatChanges[] = {
    {149997251, 28, "HIDE_MAXTARGETSDK_P_HIDDEN_APIS"},
    {149994052, 29, "HIDE_MAXTARGETSDK_Q_HIDDEN_APIS"},
    {142365358, 29, "PREVENT_META_REFLECTION_BLOCKLIST_ACCESS"},
};

// Adds the changes `archive_target` keeps off to VMRuntime's disabled set.
// Returns how many were added, or -1 when the set could not be read or
// written: then it is left as it was.
int DisableArchiveCompatChanges(JNIEnv* w, jclass type, jobject runtime, int archive_target) {
    std::vector<jlong> wanted;
    for (const auto& change : kArchiveCompatChanges) {
        if (archive_target <= change.last_target_off) {
            wanted.push_back(change.id);
        }
    }
    if (wanted.empty()) {
        return 0;
    }
    const auto ok = [w] { return w->ExceptionCheck() == JNI_FALSE; };
    const jfieldID field = w->GetFieldID(type, "disabledCompatChanges", "[J");
    if (field == nullptr || !ok()) {
        return -1;
    }
    const jmethodID set_disabled = w->GetMethodID(type, "setDisabledCompatChanges", "([J)V");
    if (set_disabled == nullptr || !ok()) {
        return -1;
    }
    std::vector<jlong> changes;
    auto* current = static_cast<jlongArray>(w->GetObjectField(runtime, field));
    if (!ok()) {
        return -1;
    }
    if (current != nullptr) {
        changes.resize(static_cast<std::size_t>(w->GetArrayLength(current)));
        w->GetLongArrayRegion(current, 0, static_cast<jsize>(changes.size()), changes.data());
        w->DeleteLocalRef(current);
    }
    int added = 0;
    for (const jlong id : wanted) {
        if (std::find(changes.begin(), changes.end(), id) == changes.end()) {
            changes.push_back(id);
            ++added;
        }
    }
    if (added == 0) {
        return 0;
    }
    jlongArray next = w->NewLongArray(static_cast<jsize>(changes.size()));
    if (next == nullptr || !ok()) {
        return -1;
    }
    w->SetLongArrayRegion(next, 0, static_cast<jsize>(changes.size()), changes.data());
    w->CallVoidMethod(runtime, set_disabled, next);
    w->DeleteLocalRef(next);
    return ok() ? added : -1;
}

// Parts of the platform keep their own copy of the application's target SDK.
// ActivityThread.handleBindApplication writes them with these calls, all
// hidden like VMRuntime's.
// graphics: below 28 a Canvas clip may also grow (Region.Op.REPLACE, UNION; an
//   exception from 28 on: Frozen Bubble 3.16), below 26 setBitmap keeps the
//   matrix, below 23 one restore() too many is let pass.
// messages: below 21 recycling a Message in use is ignored, not an exception.
// arrays: below 29 SparseArray, ArrayMap and ArraySet do not check an index
//   past the end.
struct TargetRule {
    const char* name;
    const char* type;
    const char* method;
    const char* signature;
    jint (*argument)(int target);
};
constexpr TargetRule kTargetRules[] = {
    {"graphics", "android/graphics/Compatibility", "setTargetSdkVersion", "(I)V",
     [](int target) -> jint { return target; }},
    {"messages", "android/os/Message", "updateCheckRecycle", "(I)V",
     [](int target) -> jint { return target; }},
    {"arrays", "android/util/UtilConfig", "setThrowExceptionForUpperArrayOutOfBounds", "(Z)V",
     [](int target) -> jint { return target >= 29 ? JNI_TRUE : JNI_FALSE; }},
};

// False, with an exception pending, when this Android does not take the rule.
bool SetTargetRule(JNIEnv* w, const TargetRule& rule, int archive_target) {
    const auto ok = [w] { return w->ExceptionCheck() == JNI_FALSE; };
    const jclass type = w->FindClass(rule.type);
    if (type == nullptr || !ok()) {
        return false;
    }
    const jmethodID set = w->GetStaticMethodID(type, rule.method, rule.signature);
    if (set == nullptr || !ok()) {
        return false;
    }
    w->CallStaticVoidMethod(type, set, rule.argument(archive_target));
    return ok();
}

void MatchVmTargetSdk(JNIEnv* env, int archive_target) {
    static constexpr int kLowestTarget = 26;
    static std::mutex mutex;
    if (archive_target <= 0) {
        return;
    }
    const int wanted = archive_target < kLowestTarget ? kLowestTarget : archive_target;
    const std::lock_guard lock(mutex);
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) {
        return;
    }
    int before = -1;
    bool changed = false;
    int compat_added = -1;
    std::string rules_set;
    std::string rules_missing;
    std::thread worker([&] {
        JNIEnv* w = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&w, nullptr) != JNI_OK) {
            return;
        }
        // Each lookup that fails leaves an exception, and no further JNI call
        // may be made with one pending: the chain stops at the first failure.
        const auto ok = [w] { return w->ExceptionCheck() == JNI_FALSE; };
        jclass type = w->FindClass("dalvik/system/VMRuntime");
        jmethodID get_runtime = nullptr;
        jmethodID get_target = nullptr;
        jmethodID set_target = nullptr;
        jobject runtime = nullptr;
        if (type != nullptr && ok()) {
            get_runtime = w->GetStaticMethodID(type, "getRuntime", "()Ldalvik/system/VMRuntime;");
        }
        if (get_runtime != nullptr && ok()) {
            get_target = w->GetMethodID(type, "getTargetSdkVersion", "()I");
        }
        if (get_target != nullptr && ok()) {
            set_target = w->GetMethodID(type, "setTargetSdkVersion", "(I)V");
        }
        if (set_target != nullptr && ok()) {
            runtime = w->CallStaticObjectMethod(type, get_runtime);
        }
        if (runtime != nullptr && ok()) {
            const jint current = w->CallIntMethod(runtime, get_target);
            if (ok()) {
                before = current;
                if (before > wanted) {
                    w->CallVoidMethod(runtime, set_target, static_cast<jint>(wanted));
                    changed = ok();
                }
            }
        }
        if (runtime != nullptr && ok()) {
            compat_added = DisableArchiveCompatChanges(w, type, runtime, archive_target);
        }
        const auto clear = [w] {
            if (w->ExceptionCheck()) {
                w->ExceptionDescribe();
                w->ExceptionClear();
            }
        };
        clear();
        for (const TargetRule& rule : kTargetRules) {
            std::string& names = SetTargetRule(w, rule, archive_target) ? rules_set : rules_missing;
            names += std::string(" ") + rule.name;
            clear();
        }
        vm->DetachCurrentThread();
    });
    worker.join();
    if (changed) {
        ARMBAT_LOG_INFO("Armbat", "launch: VM target SDK %d -> %d for the archive's target %d",
                        before, wanted, archive_target);
    } else if (before < 0) {
        ARMBAT_LOG_WARN("Armbat", "launch: VM target SDK not set for the archive's target %d",
                        archive_target);
    }
    if (compat_added > 0) {
        std::string names;
        for (const auto& change : kArchiveCompatChanges) {
            if (archive_target <= change.last_target_off) {
                names += names.empty() ? "" : " ";
                names += change.name;
            }
        }
        ARMBAT_LOG_INFO("Armbat", "launch: compat changes off for the archive's target %d: %s",
                        archive_target, names.c_str());
    } else if (compat_added < 0) {
        ARMBAT_LOG_WARN("Armbat",
                        "launch: compat changes for the archive's target %d not set; the "
                        "max-target-p/q lists stay closed",
                        archive_target);
    }
    if (!rules_set.empty()) {
        ARMBAT_LOG_INFO("Armbat", "launch: platform rules of the archive's target %d:%s",
                        archive_target, rules_set.c_str());
    }
    if (!rules_missing.empty()) {
        ARMBAT_LOG_WARN("Armbat",
                        "launch: platform rules not set for the archive's target %d:%s; they stay "
                        "this application's own",
                        archive_target, rules_missing.c_str());
    }
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_dev_armbat_GuestNatives_loadArchive(JNIEnv* env, jobject /*self*/, jstring apk_path,
                                         jobjectArray split_paths, jstring cache_dir,
                                         jint target_sdk, jstring data_root, jstring obb_root,
                                         jstring package_name, jstring shared_root) {
    const std::string apk = StringOf(env, apk_path);
    const std::string cache = StringOf(env, cache_dir);
    if (apk.empty()) {
        return env->NewStringUTF("error: missing APK path\n");
    }
    const std::vector<std::string> splits = StringsOf(env, split_paths);

    InstallLogSink();
    // Before the archive's libraries are mapped: their initializers are the
    // first archive code that may reach a platform member.
    MatchVmTargetSdk(env, target_sdk);

    const std::lock_guard lock(g_mutex);
    g_archive = apk;
    g_cache = cache;
    const std::string text = EnsureLoaded(
        env, apk, cache, static_cast<std::uint32_t>(target_sdk < 0 ? 0 : target_sdk),
        StringOf(env, data_root), StringOf(env, obb_root), StringOf(env, package_name),
        StringOf(env, shared_root), splits);
    // Mapping the libraries runs their initializers, which are guest code: a
    // throwable they left pending would abort CheckJNI on the call below.
    if (g_container) {
        g_container->Jni().DropGuestException("before the native entry point returned");
    }
    return env->NewStringUTF(text.c_str());
}

// One library of an archive that nobody started yet, unpacked for the start to
// come (GuestApk::PrepareNativeLibrary). It touches no guest world, so it takes
// no lock and may run beside a start.
extern "C" JNIEXPORT jint JNICALL
Java_dev_armbat_GuestNatives_prepareLibrary(JNIEnv* env, jobject /*self*/, jstring apk_path,
                                            jobjectArray split_paths, jstring folder, jint index) {
    armbat::GuestApk apk;
    std::string error;
    bool opened = apk.Open(StringOf(env, apk_path), &error);
    for (const std::string& split : StringsOf(env, split_paths)) {
        opened = opened && apk.AddSplit(split, &error);
    }
    if (opened && apk.PrepareNativeLibrary(static_cast<std::size_t>(index), StringOf(env, folder), &error)) {
        return 1;
    }
    if (error.empty()) {
        return 0;
    }
    ARMBAT_LOG_WARN("Armbat", "first start: %s", error.c_str());
    return -1;
}

// Binds the archive's Java_* entry points to its classes. The guest loader is
// the one that defines them, so it is the oracle for class lookup as well.
extern "C" JNIEXPORT jstring JNICALL
Java_dev_armbat_GuestNatives_registerNatives(JNIEnv* env, jobject /*self*/, jobject loader) {
    const std::lock_guard lock(g_mutex);
    if (!g_container) {
        return env->NewStringUTF("natives: nothing loaded\n");
    }
    std::string text;
    try {
        const auto started = std::chrono::steady_clock::now();
        // Called by GuestNatives, so this asks the app's own class loader.
        jclass const ui = env->FindClass("dev/armbat/GuestUi");
        if (ui == nullptr) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat", "jni: no GuestUi, a native show() stays the platform's");
        }
        g_container->Jni().ShowThrough(env, ui);
        env->DeleteLocalRef(ui);
        jclass const pending = env->FindClass("dev/armbat/GuestPendingIntents");
        if (pending == nullptr) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat", "jni: no GuestPendingIntents, a native PendingIntent stays the platform's");
        }
        g_container->Jni().MakePendingThrough(env, pending);
        env->DeleteLocalRef(pending);
        text = g_container->Jni().RegisterExports(env, loader);
        const auto registered = std::chrono::steady_clock::now();
        ARMBAT_LOG_INFO("Armbat", "startup: natives registered at %lld ms",
            static_cast<long long>(
                std::chrono::duration_cast<std::chrono::milliseconds>(registered - started).count()));
    } catch (const std::exception& failure) {
        text = std::string("natives: error: ") + failure.what() + "\n";
    }
    // The archive's own JNI_OnLoad runs when its Java side loads the library,
    // through libraryLoaded below: the platform calls it at that point too.
    if (g_container) {
        g_container->Jni().DropGuestException("before the native entry point returned");
    }
    LogLines(text);
    return env->NewStringUTF(text.c_str());
}

namespace {

// Loads the ARMv7 file at `path` into the guest: the guest's linker opens it,
// its Java_* entry points are bound for the archive's classes and its
// JNI_OnLoad runs on this thread. Answers the empty string when the file is
// loaded (now or before), else the reason; `version` gets the JNI_OnLoad
// answer when the entry ran. The caller holds g_library_mutex.
std::string LoadGuestFileLocked(JNIEnv* env, armbat::GuestContainer* container,
                                const std::string& path, jobject loader, std::uint32_t* version) {
    char resolved[PATH_MAX];
    const std::string key = ::realpath(path.c_str(), resolved) != nullptr ? resolved : path;
    if (g_guest_files.count(key) != 0) {
        return std::string();
    }
    armbat::GuestContainer::GuestFile file;
    std::string error;
    if (!container->OpenGuestFile(path, &file, &error)) {
        ARMBAT_LOG_WARN("Armbat", "System.load(%s): %s", path.c_str(), error.c_str());
        return "dlopen failed: " + error;
    }
    const std::string bound = container->Jni().BindExports(env, file.exports);
    LogLines("System.load(" + path + ") " + bound);
    // Before JNI_OnLoad, not after: the entry may start a class that loads the
    // same library once more (jnlua's LuaState), and the platform answers that
    // load with "loaded" instead of running the entry again. Another thread
    // waits at g_library_mutex until the entry has ended.
    g_guest_files.insert(key);
    if (file.on_load != 0) {
        // The platform's frame is the entry's caller on a device; the scope
        // gives the entry's lookups the access that frame has.
        const armbat::LibraryEntryScope entry(loader);
        std::uint32_t answer = 0;
        if (!container->CallHere(file.on_load, container->Jni().GuestVm(), 0, &answer)) {
            g_guest_files.erase(key);
            return "no guest context to run JNI_OnLoad of " + path;
        }
        ARMBAT_LOG_INFO("Armbat", "JNI_OnLoad: %s=0x%08x", path.c_str(), answer);
        if (version != nullptr) {
            *version = answer;
        }
        // The answer below is a JNI call, and CheckJNI aborts one made with a
        // throwable the entry left pending.
        container->Jni().DropGuestException("after JNI_OnLoad");
        // As the platform: JNI_ERR or an unknown version fails the load, and a
        // later load of the same file tries the entry again.
        if (static_cast<std::int32_t>(answer) < JNI_VERSION_1_2) {
            g_guest_files.erase(key);
            char message[96];
            std::snprintf(message, sizeof(message), "JNI_OnLoad returned 0x%08x in ", answer);
            return message + path;
        }
    }
    return std::string();
}

void ThrowUnsatisfiedLink(JNIEnv* env, const std::string& message) {
    jclass error = env->FindClass("java/lang/UnsatisfiedLinkError");
    if (error != nullptr) {
        env->ThrowNew(error, message.c_str());
        env->DeleteLocalRef(error);
    }
}

}  // namespace

// The archive's Java side has just called System.loadLibrary, which is where
// the platform opens the library, with what it needs, binds its natives and runs
// its JNI_OnLoad: constructors and entry read state that the caller has set up
// by then (Unity's proxy asks UnityPlayer.currentActivity for the archive's own
// path; The Blockheads reads its folder from System properties).
//
// This method is reached from inside a guest Java call that may already hold
// g_mutex (an Activity constructor runs under the lifecycle entry), so it must
// not take that mutex. A guest entry may load another library from the same
// thread, hence the recursive one: re-entry is the platform's own behaviour.
// Answers the version the archive returned, or -1 when no entry ran (no
// JNI_OnLoad, or it already ran).
//
// `library` is a name, or the path a System.load gave: see
// GuestContainer::LibraryPath.
//
// `loader` is the class loader the library is loaded for, or null when the
// Java side cannot tell (GuestLibraries.requester).
extern "C" JNIEXPORT jint JNICALL
Java_dev_armbat_GuestNatives_libraryLoaded(JNIEnv* env, jobject /*self*/, jstring library, jobject loader) {
    armbat::GuestContainer* container = g_container.get();
    if (container == nullptr) {
        return -1;
    }
    const std::lock_guard<std::recursive_mutex> lock(g_library_mutex);
    const std::string name = StringOf(env, library);
    std::uint32_t version = 0;
    // The platform's frame is the entry's caller on a device; the scope gives
    // the entry's lookups the access that frame has.
    const armbat::LibraryEntryScope entry(loader);
    if (const std::string path = container->LibraryPath(name); !path.empty()) {
        const std::string failure = LoadGuestFileLocked(env, container, path, loader, &version);
        if (!failure.empty()) {
            // As a failed System.loadLibrary on the platform; a later load
            // tries again.
            ThrowUnsatisfiedLink(env, failure);
            return 0;
        }
        return version != 0 ? static_cast<jint>(version) : -1;
    }
    // The HLE path mapped it at launch.
    if (!container->CallOnLoad(name, &version)) {
        return -1;
    }
    ARMBAT_LOG_INFO("Armbat", "JNI_OnLoad: %s=0x%08x", name.c_str(), version);
    if (version == 0) {
        // The platform fails System.loadLibrary when the entry refuses, and the
        // archive's own catch decides what to do with that.
        ThrowUnsatisfiedLink(env, "JNI_OnLoad failed in " + name);
        return 0;
    }
    return static_cast<jint>(version);
}

// The archive's Java side has called System.load or Runtime.load on an ARMv7
// file outside its own lib/ folder (GuestLibraries): Facebook's SoLoader
// unpacks a superpack to its own folder and loads every file by path. The
// platform would open the file, register nothing up front, resolve natives by
// name in it and run its JNI_OnLoad; here the guest's linker opens it, its
// Java_* entry points are bound for the archive's classes, and its JNI_OnLoad
// runs on this thread. Answers null when the file is loaded (now or before),
// else the reason, which the Java side throws as UnsatisfiedLinkError.
extern "C" JNIEXPORT jstring JNICALL
Java_dev_armbat_GuestNatives_loadGuestFile(JNIEnv* env, jobject /*self*/, jstring path_string, jobject loader) {
    armbat::GuestContainer* container = g_container.get();
    if (container == nullptr) {
        return env->NewStringUTF("no guest container is running");
    }
    const std::lock_guard<std::recursive_mutex> lock(g_library_mutex);
    const std::string failure =
        LoadGuestFileLocked(env, container, StringOf(env, path_string), loader, nullptr);
    return failure.empty() ? nullptr : env->NewStringUTF(failure.c_str());
}

// The archive's Java activity, handed over before onCreate. ANativeActivity.clazz
// is a global reference the platform makes before it calls the native entry
// point, and an archive that forwards its input to the Java side reads it on
// every touch: Unity's forwardMotionEventToDalvik looks mUnityPlayer up through
// it and drops the event when the field cannot be reached. This Java thread
// also hands GuestNatives.setWindowFlags to ANativeActivity_setWindowFlags,
// whose guest thread cannot look an app class up.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_activity(JNIEnv* env, jobject self, jobject activity) {
    static std::once_flag window_flags;
    std::call_once(window_flags, [env, self] {
        jclass natives = env->GetObjectClass(self);
        jmethodID flags = env->GetStaticMethodID(natives, "setWindowFlags",
                                                 "(Ljava/lang/Object;II)V");
        if (flags == nullptr) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat", "GuestNatives.setWindowFlags not found");
        }
        jmethodID format = env->GetStaticMethodID(natives, "setWindowFormat",
                                                  "(Ljava/lang/Object;I)V");
        if (format == nullptr) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat", "GuestNatives.setWindowFormat not found");
        }
        if (flags != nullptr || format != nullptr) {
            armbat::SetWindowFlagsMethod(env->NewGlobalRef(natives), flags, format);
        }
        g_key_refused = env->GetStaticMethodID(natives, "keyRefused", "(Landroid/view/KeyEvent;)V");
        if (g_key_refused == nullptr) {
            env->ExceptionClear();
            ARMBAT_LOG_WARN("Armbat", "GuestNatives.keyRefused not found");
        } else {
            g_key_class = static_cast<jclass>(env->NewGlobalRef(natives));
            armbat::GuestInputQueue::Instance().SetAnswerHandler(&KeyAnswered);
        }
        env->DeleteLocalRef(natives);
    });
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started() || activity == nullptr) {
        return;
    }
    g_container->SetActivityObject(g_container->Jni().KeepObject(env, activity));
}

// Called by the container's stand-in for android.app.NativeActivity once the
// guest's Java part has reached onCreate. This is where the archive's own
// ANativeActivity_onCreate will run, under the JIT, with the asset manager the
// container hands it and the state it saved before, if any.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_create(JNIEnv* env, jobject /*self*/, jbyteArray saved_state) {
    const std::lock_guard lock(g_mutex);
    ARMBAT_LOG_INFO("Armbat", "guest native activity requested");
    if (g_container == nullptr || !g_container->Started()) {
        ARMBAT_LOG_ERROR("Armbat", "native activity: no container");
        return;
    }
    std::vector<std::uint8_t> state;
    if (saved_state != nullptr) {
        state.resize(static_cast<std::size_t>(env->GetArrayLength(saved_state)));
        env->GetByteArrayRegion(saved_state, 0, static_cast<jsize>(state.size()),
                                reinterpret_cast<jbyte*>(state.data()));
    }
    const std::string report =
        g_container->StartNativeActivity(std::string(), "ANativeActivity_onCreate", state);
    LogLines(report);
    g_input_live.store(true, std::memory_order_relaxed);
}

// The archive's onSaveInstanceState; null when it saves nothing.
extern "C" JNIEXPORT jbyteArray JNICALL
Java_dev_armbat_GuestNatives_saveState(JNIEnv* env, jobject /*self*/) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return nullptr;
    }
    const std::vector<std::uint8_t> state = g_container->SaveNativeState();
    jbyteArray answer =
        state.empty() ? nullptr : env->NewByteArray(static_cast<jsize>(state.size()));
    if (answer != nullptr) {
        env->SetByteArrayRegion(answer, 0, static_cast<jsize>(state.size()),
                                reinterpret_cast<const jbyte*>(state.data()));
    }
    return answer;
}

// The host window behind the guest's surface. ANativeWindow_fromSurface is the
// platform's own way in, and it keeps the surface's lifetime in the framework's
// hands instead of the container's.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_windowCreated(JNIEnv* env, jobject /*self*/, jobject surface) {
    using FromSurface = void* (*)(JNIEnv*, jobject);
    static const auto from_surface = [] {
        void* library = ::dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        return library != nullptr
                   ? reinterpret_cast<FromSurface>(::dlsym(library, "ANativeWindow_fromSurface"))
                   : nullptr;
    }();

    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return;
    }
    void* window = (surface != nullptr && from_surface != nullptr)
                       ? from_surface(env, surface)
                       : nullptr;
    ARMBAT_LOG_INFO("Armbat", "guest window: %p", window);
    LogLines(g_container->SetNativeWindow(window));
}

// The surface has a new size. The platform asks for a new picture right after.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_windowResized(JNIEnv*, jobject /*self*/) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started() || g_container->NativeWindow() == 0) {
        return;
    }
    LogLines(g_container->NotifyNative(8, g_container->NativeWindow(), true));  // resized
    LogLines(g_container->NotifyNative(9, g_container->NativeWindow(), true));  // redraw needed
}

// The part of the window the soft keyboard leaves free.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_contentRect(JNIEnv*, jobject /*self*/, jint left, jint top, jint right,
                                         jint bottom) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return;
    }
    LogLines(g_container->NotifyContentRect({left, top, right, bottom}));
}

// The window got the focus, or a dialog or popup over it took it.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_windowFocus(JNIEnv*, jobject /*self*/, jboolean focused) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return;
    }
    LogLines(g_container->NotifyNative(6, focused == JNI_TRUE ? 1 : 0, true));
}

extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_windowDestroyed(JNIEnv*, jobject /*self*/) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return;
    }
    LogLines(g_container->SetNativeWindow(nullptr));
}

// A native activity reads its touches from the window's input queue, and the
// platform hands that queue over when the window becomes active -- whatever
// view the archive chose to put in it. The stand-in for android.app.NativeActivity
// has no window callbacks of its own for an archive that installs its own
// surface, so the queue is delivered on its own, once.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_inputQueue(JNIEnv*, jobject /*self*/) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return;
    }
    LogLines(g_container->SetNativeInputQueue());
}

// The frame rate the guest is to see (GuestFrameRate).
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_setFrameRate(JNIEnv*, jobject /*self*/, jfloat rate) {
    armbat::pacing::SetGuestRate(rate);
}

// Throwback32: the EGL window surfaces the guest made so far (GuestSurfaces).
extern "C" JNIEXPORT jint JNICALL
Java_dev_armbat_GuestNatives_windowSurfaces(JNIEnv*, jobject /*self*/) {
    return static_cast<jint>(armbat::GuestWindowSurfaceCount());
}

// Throwback32: the frames the guest showed so far (SlowGame).
extern "C" JNIEXPORT jint JNICALL
Java_dev_armbat_GuestNatives_framesShown(JNIEnv*, jobject /*self*/) {
    return static_cast<jint>(armbat::pacing::FramesShown());
}

namespace {

// MotionEvent's accessors, looked up once. Touches arrive up to 120 times a
// second and each one crosses JNI a dozen times, so the lookups cannot repeat.
struct MotionAccessors {
    jmethodID action = nullptr;
    jmethodID pointer_count = nullptr;
    jmethodID pointer_id = nullptr;
    jmethodID x = nullptr;
    jmethodID y = nullptr;
    jmethodID raw_x = nullptr;
    jmethodID raw_y = nullptr;
    jmethodID pressure = nullptr;
    jmethodID size = nullptr;
    jmethodID tool_type = nullptr;
    jmethodID axis = nullptr;
    jmethodID source = nullptr;
    jmethodID device_id = nullptr;
    jmethodID meta_state = nullptr;
    jmethodID button_state = nullptr;
    jmethodID flags = nullptr;
    jmethodID edge_flags = nullptr;
    jmethodID down_time = nullptr;
    jmethodID event_time = nullptr;
};

const MotionAccessors& Accessors(JNIEnv* env, jobject event) {
    static MotionAccessors accessors;
    if (accessors.pointer_count != nullptr) {
        return accessors;
    }
    jclass type = env->GetObjectClass(event);
    if (type == nullptr) {
        return accessors;
    }
    accessors.action = env->GetMethodID(type, "getAction", "()I");
    accessors.pointer_count = env->GetMethodID(type, "getPointerCount", "()I");
    accessors.pointer_id = env->GetMethodID(type, "getPointerId", "(I)I");
    accessors.x = env->GetMethodID(type, "getX", "(I)F");
    accessors.y = env->GetMethodID(type, "getY", "(I)F");
    accessors.raw_x = env->GetMethodID(type, "getRawX", "(I)F");
    accessors.raw_y = env->GetMethodID(type, "getRawY", "(I)F");
    accessors.pressure = env->GetMethodID(type, "getPressure", "(I)F");
    accessors.size = env->GetMethodID(type, "getSize", "(I)F");
    accessors.tool_type = env->GetMethodID(type, "getToolType", "(I)I");
    accessors.axis = env->GetMethodID(type, "getAxisValue", "(I)F");
    accessors.source = env->GetMethodID(type, "getSource", "()I");
    accessors.device_id = env->GetMethodID(type, "getDeviceId", "()I");
    accessors.meta_state = env->GetMethodID(type, "getMetaState", "()I");
    accessors.button_state = env->GetMethodID(type, "getButtonState", "()I");
    accessors.flags = env->GetMethodID(type, "getFlags", "()I");
    accessors.edge_flags = env->GetMethodID(type, "getEdgeFlags", "()I");
    accessors.down_time = env->GetMethodID(type, "getDownTime", "()J");
    accessors.event_time = env->GetMethodID(type, "getEventTime", "()J");
    env->DeleteLocalRef(type);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    return accessors;
}

// KeyEvent's accessors, looked up once: the ids stay valid for the life of the
// process and a back press must not repeat ten JNI lookups.
struct KeyAccessors {
    jmethodID action = nullptr;
    jmethodID key_code = nullptr;
    jmethodID meta_state = nullptr;
    jmethodID repeat_count = nullptr;
    jmethodID source = nullptr;
    jmethodID device_id = nullptr;
    jmethodID flags = nullptr;
    jmethodID scan_code = nullptr;
    jmethodID down_time = nullptr;
    jmethodID event_time = nullptr;
};

const KeyAccessors& AccessorsForKey(JNIEnv* env, jobject event) {
    static KeyAccessors accessors;
    if (accessors.key_code != nullptr) {
        return accessors;
    }
    jclass type = env->GetObjectClass(event);
    if (type == nullptr) {
        return accessors;
    }
    accessors.action = env->GetMethodID(type, "getAction", "()I");
    accessors.key_code = env->GetMethodID(type, "getKeyCode", "()I");
    accessors.meta_state = env->GetMethodID(type, "getMetaState", "()I");
    accessors.repeat_count = env->GetMethodID(type, "getRepeatCount", "()I");
    accessors.source = env->GetMethodID(type, "getSource", "()I");
    accessors.device_id = env->GetMethodID(type, "getDeviceId", "()I");
    accessors.flags = env->GetMethodID(type, "getFlags", "()I");
    accessors.scan_code = env->GetMethodID(type, "getScanCode", "()I");
    accessors.down_time = env->GetMethodID(type, "getDownTime", "()J");
    accessors.event_time = env->GetMethodID(type, "getEventTime", "()J");
    env->DeleteLocalRef(type);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    return accessors;
}

}  // namespace

// Every touch the guest's window receives, already translated into the
// archive's own pixels by the guest frame. A native activity reads its input
// through AInputQueue, never through the view it drew on, so the event is
// queued there and the archive's own loop picks it up -- the same path the
// platform gives a native activity on a device.
//
// Answers true when the event went to the queue. An archive that has not taken
// the queue is an ordinary Java window: the frame then offers the event to its
// activity, which dispatches it to the views. A gamepad's stick comes this way
// too, and also answers false while the archive leaves sticks alone.
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_touch(JNIEnv* env, jobject /*self*/, jobject event) {
    if (event == nullptr || !g_input_live.load(std::memory_order_relaxed)) {
        return JNI_FALSE;
    }
    if (armbat::GuestInputQueue::Instance().ReadFd() < 0) {
        return JNI_FALSE;
    }
    const MotionAccessors& methods = Accessors(env, event);
    if (methods.action == nullptr || methods.x == nullptr || methods.raw_x == nullptr ||
        methods.pointer_count == nullptr) {
        return JNI_FALSE;
    }
    armbat::InputEvent input;
    input.type = 2;  // AINPUT_EVENT_TYPE_MOTION
    input.action = env->CallIntMethod(event, methods.action);
    input.source = env->CallIntMethod(event, methods.source);
    input.device_id = env->CallIntMethod(event, methods.device_id);
    input.meta_state = env->CallIntMethod(event, methods.meta_state);
    input.button_state = env->CallIntMethod(event, methods.button_state);
    input.flags = env->CallIntMethod(event, methods.flags);
    input.edge_flags = env->CallIntMethod(event, methods.edge_flags);
    input.down_time = env->CallLongMethod(event, methods.down_time);
    input.event_time = env->CallLongMethod(event, methods.event_time);
    const jint count = env->CallIntMethod(event, methods.pointer_count);
    for (jint index = 0; index < count && index < 10; ++index) {
        armbat::InputPointer pointer;
        pointer.id = env->CallIntMethod(event, methods.pointer_id, index);
        pointer.x = env->CallFloatMethod(event, methods.x, index);
        pointer.y = env->CallFloatMethod(event, methods.y, index);
        // A native activity whose window covers the display sees raw and local
        // coordinates in the same space; the guest's window is the whole virtual
        // screen, so they agree here as well.
        pointer.raw_x = pointer.x;
        pointer.raw_y = pointer.y;
        pointer.pressure = env->CallFloatMethod(event, methods.pressure, index);
        pointer.size = env->CallFloatMethod(event, methods.size, index);
        if (methods.tool_type != nullptr) {
            pointer.tool_type = env->CallIntMethod(event, methods.tool_type, index);
        }
        input.pointers.push_back(pointer);
    }
    constexpr std::int32_t kJoystickClass = 0x10;  // AINPUT_SOURCE_CLASS_JOYSTICK
    const bool stick = (input.source & kJoystickClass) != 0 && methods.axis != nullptr;
    if (stick) {
        constexpr jint kAxes = 48;  // up to AMOTION_EVENT_AXIS_GENERIC_16
        input.axes.reserve(kAxes);
        for (jint axis = 0; axis < kAxes; ++axis) {
            input.axes.push_back(env->CallFloatMethod(event, methods.axis, axis));
        }
        input.ticket = kStickTicket;
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return JNI_FALSE;
    }
    if (input.pointers.empty()) {
        return JNI_FALSE;
    }
    if (g_first_touch.exchange(false, std::memory_order_relaxed)) {
        ARMBAT_LOG_INFO("Armbat", "input: first touch action=%d pointers=%d x=%.1f y=%.1f",
                        static_cast<int>(input.action),
                        static_cast<int>(input.pointers.size()), input.pointers[0].x,
                        input.pointers[0].y);
    }
    // The archive took the queue and reads it on its own thread; the event is
    // now the queue's, and the Java view tree is not offered it again. The
    // archive reaches Java with the copy it dispatches itself, which is what
    // the platform does for a window that took its input queue.
    if (!armbat::GuestInputQueue::Instance().Push(std::move(input))) {
        return JNI_FALSE;
    }
    return stick && g_stick_refused.load(std::memory_order_relaxed) ? JNI_FALSE : JNI_TRUE;
}

// One key the guest's window received. A native activity reads every key
// through AInputQueue: the platform's NativeActivity takes its window's input
// queue, so neither the view tree nor the activity's own dispatchKeyEvent sees
// a key the archive's native loop is waiting for. The event is queued as
// AINPUT_EVENT_TYPE_KEY and reaches the archive through the AKeyEvent family,
// in the shape a device gives it.
//
// Answers true when the event went to the queue. An archive without a native
// input loop is an ordinary Java window, and the caller delivers the key to its
// activity instead. A queued key the archive then leaves alone comes back
// through GuestNatives.keyRefused (KeyAnswered).
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_key(JNIEnv* env, jobject /*self*/, jobject event) {
    if (event == nullptr || !g_input_live.load(std::memory_order_relaxed)) {
        return JNI_FALSE;
    }
    if (armbat::GuestInputQueue::Instance().ReadFd() < 0) {
        return JNI_FALSE;
    }
    const KeyAccessors& methods = AccessorsForKey(env, event);
    if (methods.action == nullptr || methods.key_code == nullptr ||
        methods.event_time == nullptr) {
        return JNI_FALSE;
    }
    armbat::InputEvent input;
    input.type = 1;  // AINPUT_EVENT_TYPE_KEY
    input.action = env->CallIntMethod(event, methods.action);
    input.key_code = env->CallIntMethod(event, methods.key_code);
    input.meta_state = env->CallIntMethod(event, methods.meta_state);
    input.repeat_count = env->CallIntMethod(event, methods.repeat_count);
    input.source = env->CallIntMethod(event, methods.source);
    input.device_id = env->CallIntMethod(event, methods.device_id);
    input.flags = env->CallIntMethod(event, methods.flags);
    input.scan_code = env->CallIntMethod(event, methods.scan_code);
    input.down_time = env->CallLongMethod(event, methods.down_time);
    input.event_time = env->CallLongMethod(event, methods.event_time);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return JNI_FALSE;
    }
    jobject kept = g_key_refused != nullptr ? env->NewGlobalRef(event) : nullptr;
    input.ticket = reinterpret_cast<std::uintptr_t>(kept);
    if (armbat::GuestInputQueue::Instance().Push(std::move(input))) {
        return JNI_TRUE;
    }
    if (kept != nullptr) {
        env->DeleteGlobalRef(kept);
    }
    return JNI_FALSE;
}

// Android's activity lifecycle, forwarded to the archive's callbacks in the
// order the platform sends them.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_lifecycle(JNIEnv* env, jobject /*self*/, jint event) {
    const std::lock_guard lock(g_mutex);
    if (g_container == nullptr || !g_container->Started()) {
        return;
    }
    if (event >= 0 && event <= 5) {
        LogLines(g_container->NotifyNative(event, 0, false));
    } else {
        ARMBAT_LOG_INFO("Armbat", "lifecycle: unknown event %d",
                            static_cast<int>(event));
    }
    (void)env;
}

namespace {

// Writes a reference field the platform would normally have set on an Activity.
//
// The platform denies reflection on these fields to a caller that targets a
// current SDK (max-target-o). The write is therefore made from a thread
// attached to the VM: ART builds a JNI access context from the first Java frame
// on the stack and treats a thread without one as trusted, which the non-SDK
// policy lets through. Called from a class of this application the same lookup
// and write are denied.
bool WriteTrustedField(JNIEnv* env, jobject target, const char* name, const char* signature,
                       jobject value) {
    if (target == nullptr || value == nullptr) {
        return false;
    }
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) {
        return false;
    }
    jclass target_class = env->GetObjectClass(target);
    if (target_class == nullptr) {
        return false;
    }
    auto target_class_ref = static_cast<jclass>(env->NewGlobalRef(target_class));
    jobject target_ref = env->NewGlobalRef(target);
    jobject value_ref = env->NewGlobalRef(value);
    env->DeleteLocalRef(target_class);
    std::atomic<bool> written{false};
    std::thread worker([&] {
        JNIEnv* worker_env = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&worker_env, nullptr) != JNI_OK) {
            return;
        }
        jfieldID field = worker_env->GetFieldID(target_class_ref, name, signature);
        if (field != nullptr) {
            worker_env->SetObjectField(target_ref, field, value_ref);
            written = worker_env->ExceptionCheck() == JNI_FALSE;
        }
        if (worker_env->ExceptionCheck()) {
            worker_env->ExceptionDescribe();
            worker_env->ExceptionClear();
        }
        vm->DetachCurrentThread();
    });
    worker.join();
    env->DeleteGlobalRef(value_ref);
    env->DeleteGlobalRef(target_ref);
    env->DeleteGlobalRef(target_class_ref);
    return written;
}

// Looks a method up the same way, from a thread attached to the VM with no
// Java frame on it. The non-SDK check runs when the method is looked up, not
// when it is called, and a method ID is valid on every thread, so the caller
// calls it on its own thread afterwards.
jmethodID FindTrustedMethod(JNIEnv* env, const char* class_name, const char* name, const char* signature) {
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) {
        return nullptr;
    }
    jmethodID method = nullptr;
    std::thread worker([&] {
        JNIEnv* worker_env = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&worker_env, nullptr) != JNI_OK) {
            return;
        }
        jclass type = worker_env->FindClass(class_name);
        if (type != nullptr) {
            method = worker_env->GetMethodID(type, name, signature);
            worker_env->DeleteLocalRef(type);
        }
        if (worker_env->ExceptionCheck()) {
            worker_env->ExceptionDescribe();
            worker_env->ExceptionClear();
        }
        vm->DetachCurrentThread();
    });
    worker.join();
    return method;
}

}  // namespace

// Writes Activity.mUiThread.
//
// Activity.runOnUiThread compares against it: with the field null every
// runOnUiThread only posts. Work an archive queues from onCreate then lands
// after onResume, and an archive that resumes with what that work was supposed
// to publish dies there -- Jetpack Joyride's Facebook client dereferences the
// singleton its posted runnable creates.
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_setActivityUiThread(JNIEnv* env, jclass /*self*/, jobject activity,
                                                 jobject thread) {
    return WriteTrustedField(env, activity, "mUiThread", "Ljava/lang/Thread;", thread)
               ? JNI_TRUE
               : JNI_FALSE;
}

// Writes Activity.mParent, which is what makes an archive's activity a child of
// the container's one.
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_setActivityParent(JNIEnv* env, jclass /*self*/, jobject activity,
                                               jobject parent) {
    return WriteTrustedField(env, activity, "mParent", "Landroid/app/Activity;", parent)
               ? JNI_TRUE
               : JNI_FALSE;
}

// Class.getDeclaredField(name) on a platform class, called from a thread
// without Java frames: ART takes the reflection caller from the first Java
// frame below the call and trusts a thread that has none, the same way
// WriteTrustedField's lookup is let through. A field a caller that targets an
// older SDK could look up (LayoutInflater.mConstructorArgs, max-target-p) is
// then found for the archive's code too; reading and writing through the Field
// it gets is not checked again. A missing field answers null and the caller
// keeps its own NoSuchFieldException.
extern "C" JNIEXPORT jobject JNICALL
Java_dev_armbat_GuestNatives_trustedDeclaredField(JNIEnv* env, jobject /*self*/, jclass type,
                                                  jstring name) {
    if (type == nullptr || name == nullptr) {
        return nullptr;
    }
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) {
        return nullptr;
    }
    auto type_ref = static_cast<jclass>(env->NewGlobalRef(type));
    auto name_ref = static_cast<jstring>(env->NewGlobalRef(name));
    jobject found = nullptr;
    std::thread worker([&] {
        JNIEnv* worker_env = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&worker_env, nullptr) != JNI_OK) {
            return;
        }
        jclass class_class = worker_env->FindClass("java/lang/Class");
        if (class_class != nullptr) {
            const jmethodID get = worker_env->GetMethodID(
                class_class, "getDeclaredField", "(Ljava/lang/String;)Ljava/lang/reflect/Field;");
            if (get != nullptr) {
                jobject field = worker_env->CallObjectMethod(type_ref, get, name_ref);
                if (field != nullptr && worker_env->ExceptionCheck() == JNI_FALSE) {
                    found = worker_env->NewGlobalRef(field);
                }
                if (field != nullptr) {
                    worker_env->DeleteLocalRef(field);
                }
            }
            worker_env->DeleteLocalRef(class_class);
        }
        // NoSuchFieldException included: the caller throws its own.
        if (worker_env->ExceptionCheck()) {
            worker_env->ExceptionClear();
        }
        vm->DetachCurrentThread();
    });
    worker.join();
    env->DeleteGlobalRef(name_ref);
    env->DeleteGlobalRef(type_ref);
    if (found == nullptr) {
        return nullptr;
    }
    jobject local = env->NewLocalRef(found);
    env->DeleteGlobalRef(found);
    return local;
}

// The platform's rule that a dex file loaded at run time be read-only (compat
// change ENFORCE_READ_ONLY_JAVA_DCL, 218865702) holds for an application that
// targets API 34 or later; ART asks Compatibility.isChangeEnabled at every
// DexFile open. This process targets the current SDK, so the rule held for
// every archive, while on a device an archive with an older target loads its
// writable files: Facebook (target 29) merges its secondary dex zips into its
// class loader, and ART refused them ("Writable dex file ... is not allowed").
// The guest's files live in shared storage, where it could not make them
// read-only anyway. Compatibility.setOverrides is the per-process override the
// platform's own tests use; it is hidden from this application's classes, so it
// is called from a thread without Java frames, like WriteTrustedField.
// Overrides only this one change; every other one keeps the process's answer.
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_setReadOnlyDexEnforced(JNIEnv* env, jobject /*self*/, jboolean enforced) {
    static constexpr jlong kEnforceReadOnlyJavaDcl = 218865702;
    static std::mutex mutex;
    static bool overridden = false;
    const std::lock_guard lock(mutex);
    const bool want_override = enforced == JNI_FALSE;
    if (want_override == overridden) {
        return JNI_TRUE;
    }
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) {
        return JNI_FALSE;
    }
    bool done = false;
    std::thread worker([&] {
        JNIEnv* w = nullptr;
        if (vm->AttachCurrentThreadAsDaemon(&w, nullptr) != JNI_OK) {
            return;
        }
        jclass compat = w->FindClass("android/compat/Compatibility");
        if (compat != nullptr && !want_override) {
            const jmethodID clear = w->GetStaticMethodID(compat, "clearOverrides", "()V");
            if (clear != nullptr) {
                w->CallStaticVoidMethod(compat, clear);
                done = w->ExceptionCheck() == JNI_FALSE;
            }
        } else if (compat != nullptr) {
            jclass config_class = w->FindClass("android/compat/Compatibility$ChangeConfig");
            jclass set_class = w->FindClass("java/util/HashSet");
            jclass long_class = w->FindClass("java/lang/Long");
            if (config_class != nullptr && set_class != nullptr && long_class != nullptr) {
                const jmethodID set_init = w->GetMethodID(set_class, "<init>", "()V");
                const jmethodID set_add = w->GetMethodID(set_class, "add", "(Ljava/lang/Object;)Z");
                const jmethodID box = w->GetStaticMethodID(long_class, "valueOf", "(J)Ljava/lang/Long;");
                const jmethodID config_init =
                    w->GetMethodID(config_class, "<init>", "(Ljava/util/Set;Ljava/util/Set;)V");
                const jmethodID set_overrides = w->GetStaticMethodID(
                    compat, "setOverrides", "(Landroid/compat/Compatibility$ChangeConfig;)V");
                if (set_init != nullptr && set_add != nullptr && box != nullptr && config_init != nullptr &&
                    set_overrides != nullptr) {
                    jobject enabled = w->NewObject(set_class, set_init);
                    jobject disabled = w->NewObject(set_class, set_init);
                    jobject id = w->CallStaticObjectMethod(long_class, box, kEnforceReadOnlyJavaDcl);
                    if (w->ExceptionCheck() == JNI_FALSE) {
                        w->CallBooleanMethod(disabled, set_add, id);
                    }
                    jobject config = w->ExceptionCheck() == JNI_FALSE
                                         ? w->NewObject(config_class, config_init, enabled, disabled)
                                         : nullptr;
                    if (config != nullptr && w->ExceptionCheck() == JNI_FALSE) {
                        // Throws when overrides are already in place (not ours).
                        w->CallStaticVoidMethod(compat, set_overrides, config);
                        done = w->ExceptionCheck() == JNI_FALSE;
                    }
                }
            }
        }
        if (w->ExceptionCheck()) {
            w->ExceptionDescribe();
            w->ExceptionClear();
        }
        vm->DetachCurrentThread();
    });
    worker.join();
    if (done) {
        overridden = want_override;
    }
    return done ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_setNetworkOff(JNIEnv* /*env*/, jobject /*self*/, jboolean off) {
    armbat::SetGuestNetworkOff(off == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_finishTranslations(JNIEnv* /*env*/, jobject /*self*/) {
    armbat::FinishTranslations();
}

// The handler registered last runs first: before the destructors of this and
// every other library take away what the guest's threads still use.
extern "C" JNIEXPORT void JNICALL
Java_dev_armbat_GuestNatives_exiting(JNIEnv* /*env*/, jobject /*self*/, jint status) {
    static std::atomic<int> code;
    code = status;
    std::atexit([] {
        armbat::FinishTranslations();
        armbat::LogFlush();
        ::_exit(code);
    });
}

// Calls Activity.dispatchActivityResult(who, requestCode, resultCode, data,
// reason), the step ActivityThread takes to hand an activity a result. It
// routes a "@android:requestPermissions:" answer to the fragment that asked and
// clears the activity's request in flight. The platform hides the method from
// this application's classes, reflection included, so it is looked up from a
// trusted thread (once) and called here, on the caller's thread. An exception
// the guest throws from its callback stays pending for the caller.
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_dispatchActivityResult(JNIEnv* env, jclass /*self*/, jobject activity,
                                                    jstring who, jint request_code, jint result_code,
                                                    jobject data, jstring reason) {
    static const jmethodID method = FindTrustedMethod(
        env, "android/app/Activity", "dispatchActivityResult",
        "(Ljava/lang/String;IILandroid/content/Intent;Ljava/lang/String;)V");
    if (method == nullptr || activity == nullptr) {
        return JNI_FALSE;
    }
    env->CallVoidMethod(activity, method, who, request_code, result_code, data, reason);
    return JNI_TRUE;
}

// Calls one of Activity's private dispatchActivityPre*/Post* methods (Created,
// Started, Resumed, Paused, Stopped, SaveInstanceState, Destroyed), the steps
// performCreate, performStart and the rest run around the lifecycle method. They
// are what reaches the Pre/Post ActivityLifecycleCallbacks, of the activity and
// of its Application; AndroidX drives every activity's Lifecycle from them on
// API 29 and newer. The container calls the lifecycle methods themselves, not
// perform*, so these are called here. Each method is looked up from a trusted
// thread once; [state] is the Bundle of the Created and SaveInstanceState steps.
extern "C" JNIEXPORT jboolean JNICALL
Java_dev_armbat_GuestNatives_activityCallbacks(JNIEnv* env, jclass /*self*/, jobject activity,
                                               jstring name, jobject state) {
    static std::mutex lock;
    static jclass activity_class = nullptr;
    static std::vector<std::pair<std::string, jmethodID>> methods;
    if (activity == nullptr || name == nullptr) {
        return JNI_FALSE;
    }
    const char* chars = env->GetStringUTFChars(name, nullptr);
    if (chars == nullptr) {
        return JNI_FALSE;
    }
    std::string method_name(chars);
    env->ReleaseStringUTFChars(name, chars);
    const bool takes_bundle = method_name.ends_with("Created") || method_name.ends_with("SaveInstanceState");
    jmethodID method = nullptr;
    {
        std::lock_guard<std::mutex> guard(lock);
        if (activity_class == nullptr) {
            jclass local = env->FindClass("android/app/Activity");
            if (local == nullptr) {
                env->ExceptionClear();
                return JNI_FALSE;
            }
            activity_class = static_cast<jclass>(env->NewGlobalRef(local));
            env->DeleteLocalRef(local);
        }
        for (const auto& [known, id] : methods) {
            if (known == method_name) {
                method = id;
                break;
            }
        }
        if (method == nullptr) {
            method = FindTrustedMethod(env, "android/app/Activity", method_name.c_str(),
                                       takes_bundle ? "(Landroid/os/Bundle;)V" : "()V");
            if (method == nullptr) {
                return JNI_FALSE;
            }
            methods.emplace_back(method_name, method);
        }
    }
    if (takes_bundle) {
        env->CallNonvirtualVoidMethod(activity, activity_class, method, state);
    } else {
        env->CallNonvirtualVoidMethod(activity, activity_class, method);
    }
    return JNI_TRUE;
}

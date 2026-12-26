// Modified for Throwback32: Java_* symbols decode the _0xxxx escape, so nested classes (FreeType$Library) bind; NewDirectByteBuffer reads its 64-bit capacity and cuts a claim past the mapping instead of returning null; the first call of each guest native is logged by name; FatalError logs the guest's message and aborts like ART; the JNI calls allowed with an exception pending keep it instead of dropping it; natives of a class reflection cannot list (a missing type) are bound from the dex, and registration never returns to Java with an exception pending; a pending exception is named with it held off the thread; weak global references and GetObjectRefType are served; CallGuest runs a guest function on the calling thread for platform callbacks; only the newest 64 references the guest deletes inside a native call wait for the call's end; inside a guest JNI_OnLoad a field or method lookup the hidden-API check refuses is retried from a trusted native thread (LibraryEntryScope); a `__` before `_1` or `_0xxxx` in a Java_* symbol is a separator, not the signature, so a method named with a leading `_` (JNA's Native._getPointer) binds; the trampolines are one memfd mapped twice, written through a writable view and run from an executable one, so registering natives never makes running trampolines non-executable, and each new one is flushed to the instruction cache; NewLocalRef answers a handle of its own (it answered the same handle, so deleting the original killed the copy); a released handle the guest still uses is logged, and the null-object sample is kept per JNI function; GetStringCritical/ReleaseStringCritical are served as a copy, and DefineClass answers null with ART's warning; the debug switch debug.armbat.jnicalls logs the Java methods guest code calls, their String, boolean and integer arguments and their answers. NIOAccess.getBasePointer answers the buffer's guest address, not the host one cut to 32 bits; MemoryNote counts the direct-buffer mirrors.
// Also: GuestObject hands a platform call's Java result (ANativeWindow_toSurface) to the guest as an ordinary handle of the current call.
// Also: a Java thread that exits after its last native call hands the handle it returned to an orphan list that the next native call releases (one global reference per such thread leaked before). A direct-buffer mirror holds a weak reference to its buffer and is dropped once the buffer is collected, instead of being written back into freed ART heap; JNI_COMMIT no longer frees the element block. BindExports binds the Java_* entry points of a library file loaded at run time (System.load of an unpacked superpack library). A null argument passed into a native method is not logged as a null result of the last JNI call.
// Also: an array released at an address inside its elements (base + buffer offset, AOSP-style GL bindings) copies back and frees the block it came from. A freed reference slot is handed out again once 65536 newer ones were freed (the table grew by one slot per handle ever made: about 100 MB a minute in libGDX games), and the thread-exit and budget lists carry the slot generation so they never release the newer reference; MemoryNote counts the slots. The list of handed-out local references is compacted on every JNI and native call once it passes its limit, not only when the live count is over budget (it grew by one entry per handle: about 37 MB a minute in Apple Flinger); MemoryNote counts it and the method and field tables. 16384 native trampolines (was 512), and a guest RegisterNatives that runs out of them answers JNI_ERR instead of handing ART a null entry. PopLocalFrame holds the kept object by a local reference while the frame is released (it made a new handle from the frame's deleted global).
// Also: direct-buffer mirrors are written back only before env calls that can run Java code (method calls, constructors, class initialization) and at a native method's return, not before every env call; a mirror of memory Java does not own (no backing array: a camera Image plane, a mapped file) is written back once after each refresh instead of at every boundary for as long as its buffer object lives. ShootAR (Unity 2018.2 Camera2) had 30 such plane mirrors, 40 MB, copied on every PushLocalFrame and ExceptionCheck: rendering stopped the moment the camera started.
// Also: a guest FindClass the archive's class loader cannot answer falls back to ART's own lookup, which inside a JNI_OnLoad uses the loading library's class loader (Play services' DroidGuard library, loaded by a DexClassLoader, registers natives on its own classes).
// Also: a guest JNI call takes no lock and allocates nothing in the bridge: reference, method and field tables whose entries never move are read without refs_mutex (a call used to index a vector another thread could be growing), a method's signature is parsed once when its id is made, and the method's name is put into words only for a log line.
// Also: Choreographer.postFrameCallback and Display.getRefreshRate called from native code follow the guest's frame rate while the panel is faster (armbat/frame_pacing.h).
// Also: a library's entry finds classes on the loader the library is loaded for first (LibraryEntryScope); RegisterNatives, IsInstanceOf, IsAssignableFrom, NewObjectArray and a nonvirtual call on a null class are answered here, ART ends the process for one.
// Also: a guest's native show() of a Dialog or a Toast goes to the container's own (ShowThrough), and its native PendingIntent factories to the container's (MakePendingThrough), as the app's dex rewrite sends the ones in dex.
// Also: a library's constructor can call Java: the bridge has the Java VM before the first library opens (UseVm).
// Also: a Java_* export is bound only to a method that has no guest code yet (IsBound), as the platform looks one up.
#include "armbat/jni_bridge.h"

#include <android/log.h>

#include "armbat/log.h"
#include <unistd.h>

#include <atomic>
#include <sys/mman.h>
#include <sys/syscall.h>

#include <cerrno>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/dynamic_loader.h"
#include "armbat/elf32_loader.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_container.h"
#include "armbat/dex_methods.h"
#include "armbat/frame_pacing.h"
#include "armbat/guest_apk.h"
#include "armbat/guest_heap.h"
#include "armbat/guest_modules.h"
#include "armbat/hle.h"

namespace armbat {
namespace {

// Trap numbers used by the guest-side JNI tables. The HLE registry owns the low
// numbers; everything above this base is the bridge.
constexpr std::uint32_t kJniEnvBase = 0x8000;
constexpr std::uint32_t kJniVmBase = 0x9000;

constexpr std::uint32_t kJniTableSize = 240;

// One arm64 trampoline is 72 bytes; the stride keeps them 16-byte aligned so the
// literal pools stay aligned as well.
constexpr std::size_t kTrampolineStride = 96;
// One per bound native. UC Browser binds over 4400 (libtorrent4j alone exports
// 3169 Java_* entry points, libwebviewuc 1045); with 512 its libunet's
// JNI_OnLoad got no slot and ART refused the registration ("native function
// is null at index 0"). The memfd's pages are only touched as slots are
// written, so the reserve costs address space. The id is a movz immediate.
constexpr std::size_t kTrampolineCount = 16384;
static_assert(kTrampolineCount <= 0x10000, "a trampoline id is a 16-bit movz immediate");

JavaVM* g_vm = nullptr;

// The bridge the container created. Platform imports are registered on the
// container's registry, not on the bridge, and they need the bridge's object
// tables to make sense of a Java reference the guest is holding.
std::atomic<JniBridge*> g_bridge{nullptr};

struct PendingRef {
    std::uint32_t handle = 0;
    // A slot can be freed by the guest and handed out again inside the same
    // native call; the generation tells the two apart.
    std::uint32_t generation = 0;
    // Whether the guest owns this reference (NewGlobalRef) or the call does.
    bool guest_owned = false;
};

// Handles the bridge hands out while one native call runs. They are the guest's
// local references: they die when that call returns, as they would in a real
// JNI frame. Each entry is a handle index; the stack nests because a Java
// method the guest called can call back into another native.
thread_local std::vector<std::vector<PendingRef>> g_local_frames;

// The handle a native just returned. Its reference has to outlive the native
// call itself -- ART turns it into a Java value after the call returns -- so it
// is released when this thread enters the next native call. A thread that
// exits after its last native call has no next call: its exit hands the handle
// to the orphan list, and the next native call on any thread releases it.
// Before, each such Java thread kept one global reference for good.
struct OwnedRef {
    PendingRef ref;
    const void* owner = nullptr;  // the JniBridge::Impl whose handle it is
};

struct OrphanedReturns {
    std::mutex mutex;
    std::vector<OwnedRef> returns;
    // returns.size(), read without the lock so a native call pays nothing when
    // no thread has exited.
    std::atomic<std::size_t> count{0};
};

// Never destroyed: a thread may exit while the process runs its static
// destructors.
OrphanedReturns& Orphans() {
    static auto* orphans = new OrphanedReturns;
    return *orphans;
}

struct DeferredReturn {
    OwnedRef pending;
    ~DeferredReturn() {
        if (pending.ref.handle == 0) {
            return;
        }
        OrphanedReturns& orphans = Orphans();
        const std::lock_guard lock(orphans.mutex);
        orphans.returns.push_back(pending);
        orphans.count.store(orphans.returns.size(), std::memory_order_release);
    }
};

thread_local DeferredReturn g_deferred_return;

// The last time this thread made mirrored buffers equal on both sides
// (SyncDirectBuffers), 0 once it made another env call since.
thread_local std::uint64_t t_last_pass = 0;

// Handles this thread made on the guest's behalf. A guest thread that runs its
// own native loop never enters Java, so no frame ever returns to release them,
// and an archive that decodes its images through Java hands out a pixel array
// per file. The platform drops a thread's local references when the thread
// detaches; DetachHostThread asks the bridge to do the same, which is the only
// thing that gives an image loader's memory back.
// Each entry carries the slot's generation: a slot is handed out again once
// enough others were freed after it, and the entry must not release the newer
// reference that took it over.
thread_local std::vector<PendingRef> g_thread_refs;

// The newest references the guest deleted inside a native call that has not
// returned yet (see MarkDeleted). Only the last few have to outlive the delete;
// a call that never returns -- a Java thread that runs the engine's own loop
// inside one native method -- would otherwise keep every deleted reference
// until ART's global table overflows (SF3: 51200 entries, mostly classes Unity
// made global and deleted again).
constexpr std::size_t kDeferredDeletes = 64;
thread_local std::deque<PendingRef> g_recent_deletes;

void Log(const std::string& line) {
    ARMBAT_LOG_TEXT(LogLevel::Info, "Armbat", line);
}

// The calling thread's environment while it is inside one guest JNI call
// (HandleSvc), null outside. Not kept longer: other parts of the container
// attach and detach threads on their own, and a detached thread's environment
// is gone.
thread_local JNIEnv* t_call_env = nullptr;

JNIEnv* HostEnv() {
    if (t_call_env != nullptr) {
        return t_call_env;
    }
    if (g_vm == nullptr) {
        return nullptr;
    }
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        return nullptr;
    }
    return env;
}

// A table that only grows and whose entries never move. Appending is the
// owner's to serialise; an index below size() may be read at any time without a
// lock. Chunk n holds kFirst << n entries.
template <typename T>
class StableTable {
public:
    StableTable() = default;
    StableTable(const StableTable&) = delete;
    StableTable& operator=(const StableTable&) = delete;
    ~StableTable() {
        for (auto& chunk : chunks_) {
            delete[] chunk.load(std::memory_order_relaxed);
        }
    }

    std::size_t size() const { return size_.load(std::memory_order_acquire); }

    T& operator[](std::size_t index) const {
        const std::size_t biased = index + kFirst;
        const int chunk = std::bit_width(biased) - std::bit_width(kFirst);
        return chunks_[static_cast<std::size_t>(chunk)].load(
            std::memory_order_acquire)[biased - (kFirst << chunk)];
    }

    // `fill` writes the new entry before any other thread can see it. The
    // entry's 1-based position is the answer.
    template <typename Fill>
    std::uint32_t Append(Fill&& fill) {
        const std::size_t index = size_.load(std::memory_order_relaxed);
        const std::size_t biased = index + kFirst;
        const int number = std::bit_width(biased) - std::bit_width(kFirst);
        auto& chunk = chunks_[static_cast<std::size_t>(number)];
        if (chunk.load(std::memory_order_relaxed) == nullptr) {
            chunk.store(new T[kFirst << number], std::memory_order_release);
        }
        fill((*this)[index]);
        size_.store(index + 1, std::memory_order_release);
        return static_cast<std::uint32_t>(index + 1);
    }

private:
    static constexpr std::size_t kFirst = 1024;
    // Together more entries than a 32-bit handle can name.
    std::array<std::atomic<T*>, 23> chunks_{};
    std::atomic<std::size_t> size_{0};
};

// The arguments of one Java call. Nearly every method has fewer than the
// inline room; the rest allocate.
class JavaArguments {
public:
    explicit JavaArguments(std::size_t count)
        : heap_(count > kInline ? new jvalue[count] : nullptr), count_(count) {}

    jvalue* data() { return heap_ != nullptr ? heap_.get() : inline_; }
    const jvalue* data() const { return heap_ != nullptr ? heap_.get() : inline_; }
    std::size_t size() const { return count_; }
    const jvalue& operator[](std::size_t index) const { return data()[index]; }

private:
    static constexpr std::size_t kInline = 16;
    jvalue inline_[kInline];
    std::unique_ptr<jvalue[]> heap_;
    std::size_t count_;
};

// One UTF-16 unit in modified UTF-8: zero and the halves of a pair like any
// other unit.
void AppendUnit(std::string* out, unsigned unit) {
    if (unit != 0 && unit < 0x80) {
        *out += static_cast<char>(unit);
    } else if (unit < 0x800) {
        *out += static_cast<char>(0xC0 | (unit >> 6));
        *out += static_cast<char>(0x80 | (unit & 0x3F));
    } else {
        *out += static_cast<char>(0xE0 | (unit >> 12));
        *out += static_cast<char>(0x80 | ((unit >> 6) & 0x3F));
        *out += static_cast<char>(0x80 | (unit & 0x3F));
    }
}

bool IsAscii(const std::string& text) {
    unsigned char bits = 0;
    for (const char c : text) {
        bits |= static_cast<unsigned char>(c);
    }
    return bits < 0x80;
}

// The guest's bytes as modified UTF-8, with the characters ART reads in them.
// ART takes any lead byte for as many bytes as its top bits ask and never looks
// at the marks of the others; only a sequence the text ends in the middle of is
// a '?' (art/runtime/jni/jni_internal.cc, VisitUtf8Chars). With CheckJNI on,
// which a debuggable app has, it ends the process for such a text instead
// (Angry Birds Go's "StatusCode \374"), so it never gets one.
std::string ModifiedUtf8(const std::string& bytes) {
    std::string text;
    text.reserve(bytes.size() + 8);
    for (std::size_t at = 0; at < bytes.size();) {
        const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(bytes[at + i]); };
        const unsigned lead = byte(0);
        const std::size_t size = lead < 0x80 ? 1 : (lead & 0x20) == 0 ? 2 : (lead & 0x10) == 0 ? 3 : 4;
        if (size > bytes.size() - at) {
            text += '?';
            break;
        }
        unsigned code = size == 1 ? lead : lead & (size == 2 ? 0x1F : 0x0F);
        for (std::size_t i = 1; i < size; ++i) {
            code = (code << 6) | (byte(i) & 0x3F);
        }
        if (size == 4) {
            AppendUnit(&text, ((code >> 10) + 0xD7C0) & 0xFFFF);
            code = (code & 0x3FF) + 0xDC00;
        }
        AppendUnit(&text, code);
        at += size;
    }
    return text;
}

// A text argument of a guest JNI call, fit to hand to ART.
std::string ArgString(HleCall& call, std::uint32_t address) {
    std::string text;
    call.ReadCString(address, text, 0xffffffffu);
    if (!IsAscii(text)) {
        text = ModifiedUtf8(text);
    }
    return text;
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

// Array access is type-dispatched once, here, so the registrations below stay
// one line per entry point. The guest never sees a Java array: it gets a block
// of the HLE data area, and Release copies it back.
template <typename T>
void HostGetArrayRegion(JNIEnv* env, jarray array, jsize start, jsize length, T* buffer) {
    if constexpr (std::is_same_v<T, jboolean>) {
        env->GetBooleanArrayRegion(static_cast<jbooleanArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jbyte>) {
        env->GetByteArrayRegion(static_cast<jbyteArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jchar>) {
        env->GetCharArrayRegion(static_cast<jcharArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jshort>) {
        env->GetShortArrayRegion(static_cast<jshortArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jint>) {
        env->GetIntArrayRegion(static_cast<jintArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jlong>) {
        env->GetLongArrayRegion(static_cast<jlongArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jfloat>) {
        env->GetFloatArrayRegion(static_cast<jfloatArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jdouble>) {
        env->GetDoubleArrayRegion(static_cast<jdoubleArray>(array), start, length, buffer);
    }
}

template <typename T>
void HostSetArrayRegion(JNIEnv* env, jarray array, jsize start, jsize length, const T* buffer) {
    if constexpr (std::is_same_v<T, jboolean>) {
        env->SetBooleanArrayRegion(static_cast<jbooleanArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jbyte>) {
        env->SetByteArrayRegion(static_cast<jbyteArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jchar>) {
        env->SetCharArrayRegion(static_cast<jcharArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jshort>) {
        env->SetShortArrayRegion(static_cast<jshortArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jint>) {
        env->SetIntArrayRegion(static_cast<jintArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jlong>) {
        env->SetLongArrayRegion(static_cast<jlongArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jfloat>) {
        env->SetFloatArrayRegion(static_cast<jfloatArray>(array), start, length, buffer);
    } else if constexpr (std::is_same_v<T, jdouble>) {
        env->SetDoubleArrayRegion(static_cast<jdoubleArray>(array), start, length, buffer);
    }
}

template <typename T>
jarray HostNewArray(JNIEnv* env, jsize length) {
    if constexpr (std::is_same_v<T, jboolean>) {
        return env->NewBooleanArray(length);
    } else if constexpr (std::is_same_v<T, jbyte>) {
        return env->NewByteArray(length);
    } else if constexpr (std::is_same_v<T, jchar>) {
        return env->NewCharArray(length);
    } else if constexpr (std::is_same_v<T, jshort>) {
        return env->NewShortArray(length);
    } else if constexpr (std::is_same_v<T, jint>) {
        return env->NewIntArray(length);
    } else if constexpr (std::is_same_v<T, jlong>) {
        return env->NewLongArray(length);
    } else if constexpr (std::is_same_v<T, jfloat>) {
        return env->NewFloatArray(length);
    } else if constexpr (std::is_same_v<T, jdouble>) {
        return env->NewDoubleArray(length);
    }
}

// JNI function index inside struct JNINativeInterface, computed from the header
// so the table cannot drift from the ABI.
#define JNI_IDX(name) (offsetof(struct JNINativeInterface, name) / sizeof(void*))
#define JNI_VM_IDX(name) (offsetof(struct JNIInvokeInterface, name) / sizeof(void*))

std::string BinaryName(const std::string& descriptor) {
    std::string name = descriptor;
    if (!name.empty() && name[0] == 'L' && name.back() == ';') {
        name = name.substr(1, name.size() - 2);
    }
    // JNI FindClass takes "java/lang/String", loadClass takes
    // "java.lang.String". Arrays keep their descriptor form and are resolved by
    // Class.forName below.
    std::replace(name.begin(), name.end(), '/', '.');
    return name;
}

// The JNI `_0xxxx` escape: four hex digits after `_0` name one UTF-16 code
// unit, written here as UTF-8. Nested classes need it: `$` is `_00024`.
// `at` is the index of the `0`; false when the four digits are not there.
bool DecodeUnicodeEscape(const std::string& text, std::size_t at, std::string* out) {
    if (at + 4 >= text.size() || text[at] != '0') {
        return false;
    }
    unsigned value = 0;
    for (std::size_t i = at + 1; i <= at + 4; ++i) {
        const char c = text[i];
        unsigned digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<unsigned>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<unsigned>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<unsigned>(c - 'A' + 10);
        } else {
            return false;
        }
        value = value * 16 + digit;
    }
    AppendUnit(out, value);
    return true;
}

std::string DecodeMangled(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '_') {
            out += text[i];
            continue;
        }
        if (i + 1 < text.size()) {
            const char next = text[i + 1];
            if (next == '1') {
                out += '_';
                i += 1;
                continue;
            }
            if (next == '2') {
                out += ';';
                i += 1;
                continue;
            }
            if (next == '3') {
                out += '[';
                i += 1;
                continue;
            }
            if (next == '0' && DecodeUnicodeEscape(text, i + 1, &out)) {
                i += 5;
                continue;
            }
        }
        out += '/';
    }
    return out;
}

// Splits a Java_* symbol into its package segments, the method name and, when the
// method is overloaded, the mangled signature. `_0xxxx`, `_1`, `_2` and `_3` are
// escapes, a plain `_` separates names and `__` introduces the signature.
// `signature` stays unset without a `__`; `foo__` names the foo without parameters.
bool SplitJavaSymbol(const std::string& symbol, std::vector<std::string>* segments,
                     std::optional<std::string>* signature) {
    if (symbol.rfind("Java_", 0) != 0) {
        return false;
    }
    std::string current;
    std::size_t i = 5;
    while (i < symbol.size()) {
        const char c = symbol[i];
        if (c != '_') {
            current += c;
            ++i;
            continue;
        }
        if (i + 1 < symbol.size()) {
            const char next = symbol[i + 1];
            if (next == '1') {
                current += '_';
                i += 2;
                continue;
            }
            if (next == '2') {
                current += ';';
                i += 2;
                continue;
            }
            if (next == '3') {
                current += '[';
                i += 2;
                continue;
            }
            if (next == '0' && DecodeUnicodeEscape(symbol, i + 1, &current)) {
                i += 6;
                continue;
            }
            // `__` starts the signature, except before `_1` or `_0xxxx`: no
            // mangled signature starts with an escaped `_` or a Unicode escape,
            // so there it is a separator and the next name starts with that
            // escape (JNA's Native._getPointer is Native__1getPointer).
            const bool escape_follows =
                i + 2 < symbol.size() && (symbol[i + 2] == '1' || symbol[i + 2] == '0');
            if (next == '_' && !escape_follows) {
                // Overloaded method: the rest is the mangled signature.
                if (!current.empty()) {
                    segments->push_back(current);
                }
                *signature = DecodeMangled(symbol.substr(i + 2));
                return !segments->empty();
            }
        }
        if (!current.empty()) {
            segments->push_back(current);
        }
        current.clear();
        ++i;
    }
    if (!current.empty()) {
        segments->push_back(current);
    }
    return segments->size() >= 2;
}

// Open LibraryEntryScopes on this thread, and the class loader of the innermost.
thread_local int g_library_entries = 0;
thread_local jobject g_entry_loader = nullptr;

// True when `type` comes from the boot class path, the only place the
// platform hides members in. Android's Class.getClassLoader() answers the
// BootClassLoader instance for a boot class, not null, so the loader is
// compared with the one java.lang.Object has.
bool IsBootClass(JNIEnv* env, jclass type) {
    struct Boot {
        jmethodID get_loader = nullptr;
        jobject loader = nullptr;
    };
    static const Boot boot = [env] {
        Boot found;
        jclass klass = env->FindClass("java/lang/Class");
        jclass object = env->FindClass("java/lang/Object");
        if (klass != nullptr && object != nullptr) {
            found.get_loader =
                env->GetMethodID(klass, "getClassLoader", "()Ljava/lang/ClassLoader;");
        }
        if (found.get_loader != nullptr) {
            jobject loader = env->CallObjectMethod(object, found.get_loader);
            if (loader != nullptr) {
                found.loader = env->NewGlobalRef(loader);
                env->DeleteLocalRef(loader);
            }
        }
        env->ExceptionClear();
        if (klass != nullptr) {
            env->DeleteLocalRef(klass);
        }
        if (object != nullptr) {
            env->DeleteLocalRef(object);
        }
        return found;
    }();
    if (boot.get_loader == nullptr) {
        return false;
    }
    jobject loader = env->CallObjectMethod(type, boot.get_loader);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    if (loader == nullptr) {
        return true;
    }
    const bool is_boot = env->IsSameObject(loader, boot.loader) == JNI_TRUE;
    env->DeleteLocalRef(loader);
    return is_boot;
}

// Makes a field or method lookup the hidden-API check refused again, as the
// platform's own frame would make it, when the thread is inside a guest
// library's JNI_OnLoad (LibraryEntryScope). The runtime checks a JNI lookup
// against the first Java frame on the calling thread's stack and trusts a
// thread that has none, so the lookup runs on a native thread attached for it.
// `type` is a global reference: the guest's handles all are. Only boot classes
// are retried: the other thread waits for a class still being initialised, and
// JNA's entry runs inside Native.<clinit> and looks its own classes up, but no
// guest entry runs inside a boot class's initialiser. Null when the thread is
// outside an entry or the lookup fails there too.
template <typename Id, typename Lookup>
Id TrustedLookup(JNIEnv* env, jclass type, const char* what, const std::string& name,
                 const std::string& signature, Lookup lookup) {
    if (g_library_entries == 0 || g_vm == nullptr) {
        return nullptr;
    }
    if (!IsBootClass(env, type)) {
        Log(std::string("jni: ") + what + " " + name + signature +
            " not found in a library entry; not a boot class, not retried");
        return nullptr;
    }
    Id id = nullptr;
    std::thread([&] {
        JNIEnv* trusted = nullptr;
        JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>("armbat-jni-entry"), nullptr};
        if (g_vm->AttachCurrentThread(&trusted, &args) != JNI_OK) {
            return;
        }
        id = lookup(trusted);
        if (trusted->ExceptionCheck()) {
            trusted->ExceptionClear();
        }
        g_vm->DetachCurrentThread();
    }).join();
    Log(std::string("jni: ") + what + " " + name + signature +
        (id != nullptr ? " refused to the caller's frame, found as a library entry"
                       : " not found as a library entry either"));
    return id;
}

}  // namespace

void DetachHostThread() {
    if (g_vm == nullptr) {
        return;
    }
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
        return;
    }
    // A reference the bridge made is a global one, which the runtime does not
    // touch when the thread goes: the guest's thread-local references have to be
    // dropped here, at the point where the platform would have dropped them.
    if (JniBridge* bridge = CurrentJniBridge()) {
        bridge->ReleaseThreadReferences();
    }
    t_call_env = nullptr;
    g_vm->DetachCurrentThread();
}

LibraryEntryScope::LibraryEntryScope(jobject loader) : outer_(g_entry_loader) {
    ++g_library_entries;
    g_entry_loader = loader;
}

LibraryEntryScope::~LibraryEntryScope() {
    --g_library_entries;
    g_entry_loader = outer_;
}

struct JniBridge::Impl {
    explicit Impl(GuestContainer& world)
        : container(world),
          machine(world.Machine()),
          arena(world.Arena()),
          imports(world.Imports()) {}

    struct NativeMethod {
        std::uint32_t entry = 0;
        std::string signature;
        std::string name;     // Java_* symbol, or the RegisterNatives method name
        bool called = false;  // set once, through atomic_ref, by the first call
    };

    struct MethodRef {
        jmethodID method = nullptr;
        std::string name;
        std::string signature;
        bool is_static = false;
        // Read out of `signature` once (ParseSignature): one letter per
        // parameter, 'L' for every object and array.
        std::string parameters;
        bool parsed = false;            // false: not a method signature
        char returns = 'V';             // first letter of the result's descriptor
        std::size_t result_at = 0;      // where that descriptor starts; 0 for none
        bool is_get_file_data = false;  // named getFileDataBytes, see CallThrough
        // One of the calls the bridge may answer itself, see SpecialCall.
        enum class Special : std::uint8_t { kNo, kPost, kPostDelayed, kRemove, kRate, kShow, kPending };
        Special special = Special::kNo;
        // kShow, kPending: the static method of ui_class or pending_class called instead.
        jmethodID instead = nullptr;

        const char* ResultDescriptor() const {
            return result_at != 0 ? signature.c_str() + result_at : nullptr;
        }
    };

    struct FieldRef {
        jfieldID field = nullptr;
        std::string signature;
        bool is_static = false;
    };

    // The bridge whose trampolines are executing. There is one guest world per
    // process, so one instance.
    static Impl* current;

    GuestContainer& container;
    A32Machine& machine;
    GuestArena& arena;
    HleRegistry& imports;

    // Guest references. Index 0 is null, so a handle is 1-based. A slot whose
    // object is null is free and can be reused; a global entry belongs to the
    // guest until it calls DeleteGlobalRef.
    // Changed under refs_mutex only; Resolve reads `object` and marks
    // `touched` without it.
    struct Ref {
        std::atomic<jobject> object{nullptr};
        bool guest_owned = false;
        std::uint32_t generation = 0;
        bool deleted = false;
        // Set when the guest resolves the handle, cleared by every budget pass.
        // A reference the guest keeps using survives; one it made and left
        // behind is dropped on the second pass.
        std::atomic<bool> touched{false};
        // Shallow Java size this reference keeps alive, when it is known. Arrays
        // are the ones that matter: a decoded image is a quarter of a megabyte.
        std::uint32_t bytes = 0;
        // A weak global reference (NewWeakGlobalRef). It is handed to the
        // host as it is: ART reads a cleared one as null, which is what
        // IsSameObject(weak, NULL) has to answer.
        bool weak = false;

        void Set(jobject new_object, bool owned, std::uint32_t new_generation) {
            guest_owned = owned;
            generation = new_generation;
            deleted = false;
            bytes = 0;
            weak = false;
            touched.store(false, std::memory_order_relaxed);
            object.store(new_object, std::memory_order_release);
        }
    };
    StableTable<Ref> refs;
    // Freed slots, oldest first. A slot is handed out again only once
    // kRecycleDelay newer ones were freed after it (see ReleaseRefLocked).
    std::deque<std::uint32_t> free_refs;
    static constexpr std::size_t kRecycleDelay = 65536;
    std::uint32_t next_generation = 0;
    std::unordered_map<jobject, std::uint32_t> ref_ids;

    // Local references the guest has handed out and not deleted. The platform
    // frees them when the native call that made them returns; the container
    // cannot see every such point -- a native activity's own event loop makes
    // JNI calls without ever entering Java -- and code that counts on the frame
    // (Unity builds two arrays per touch event and deletes only the class
    // references) would otherwise fill ART's global table and abort the process.
    // The budget gives those references the lifetime the platform gives them:
    // when too many are alive, the ones the guest has stopped resolving go,
    // and a cache it keeps using survives.
    static constexpr std::size_t kLocalRefBudget = 16384;
    // References made in the last few calls are never dropped: a routine creates
    // an argument array and uses it two calls later, and the budget runs before
    // that use.
    static constexpr std::size_t kLocalRefRecent = 4096;
    // The same budget in bytes. One reference can name a 256 KiB pixel array --
    // an image loader that decodes through Java hands one out per file and then
    // never deletes it -- so the count budget alone would let a few hundred
    // files pin the whole Java heap. Arrays below kTrackedArrayBytes are left to
    // the count budget; they cannot starve the heap at that size.
    static constexpr std::size_t kLocalRefBytes = 48u * 1024u * 1024u;
    static constexpr std::size_t kTrackedArrayBytes = 4096;
    // A pass runs before every call while the table is over budget, so the
    // overshoot is one pass. Arrays are created and consumed within a few calls,
    // hence the much smaller window when the byte budget is what blew.
    static constexpr std::size_t kLocalRefRecentLarge = 256;
    std::vector<PendingRef> local_refs;   // guarded by refs_mutex
    std::atomic<std::size_t> local_ref_count{0};
    std::atomic<std::size_t> local_ref_history{0};
    std::atomic<std::size_t> local_ref_bytes{0};
    // What the last pass left alive, or less since: the next one waits until
    // a slack more was made.
    std::atomic<std::size_t> local_ref_kept{0};
    std::atomic<std::size_t> local_ref_kept_bytes{0};
    StableTable<MethodRef> method_refs;  // appended to under refs_mutex
    // Real JNI answers the same jmethodID for the same method for the life of the
    // VM. Callers key their own caches by it (Unity's proxy bridge does), so a
    // fresh index per call turns a cached method into an unknown one.
    std::unordered_map<jmethodID, std::uint32_t> method_ids;
    StableTable<FieldRef> field_refs;  // appended to under refs_mutex
    std::unordered_map<jfieldID, std::uint32_t> field_ids;  // as method_ids

    jobject loader = nullptr;
    jmethodID loader_load_class = nullptr;

    // Set by ShowThrough: Dialog.show and Toast.show and what takes them.
    struct Shown {
        jmethodID original = nullptr;
        jmethodID instead = nullptr;
    };
    Shown shown[2];
    jclass ui_class = nullptr;

    // Set by MakePendingThrough: PendingIntent's factories, by their own method.
    std::unordered_map<jmethodID, jmethodID> pending_made;
    jclass pending_class = nullptr;

    std::vector<std::function<void(HleCall&)>> jni_calls;
    std::vector<std::function<void(HleCall&)>> vm_calls;
    // Set by the first call of each entry, on whichever thread makes it.
    std::array<std::atomic<bool>, kJniTableSize> warned{};
    std::array<std::atomic<bool>, kJniTableSize> seen{};
    int main_calls = 0;

    std::uint32_t env_pointer = 0;
    std::uint32_t vm_pointer = 0;

    // The executable view the platform calls, and the view trampolines are
    // written through. The two are the same mapping only when the memfd
    // could not be mapped twice (see MapTrampolines).
    std::uint8_t* trampolines = nullptr;
    std::uint8_t* trampoline_writes = nullptr;
    std::size_t trampolines_used = 0;
    bool trampolines_sealed = false;
    // A deque, not a vector: a native method that is running can make its own
    // library register more natives (Unity's libunity does exactly this the
    // second time JNI_OnLoad runs), and a vector reallocation would leave the
    // caller holding a reference to freed storage. Registration then decided
    // the return convention from a dangling string and ART received 0 instead
    // of the guest's answer.
    std::deque<NativeMethod> natives;
    // The classes a method has guest code in, by its name and signature
    // (IsBound). Guarded by mutex.
    std::unordered_map<std::string, std::vector<jweak>> bound_methods;

    // A direct buffer Java allocated lives in host memory that only the JVM can
    // address, while the guest can address nothing but the arena. The guest
    // therefore gets an arena copy of it, refreshed when it asks for the
    // address and written back once control passes to Java. The key is the host
    // address: it names the memory itself, so a buffer the collector frees and a
    // later one reuses the same block still maps to the right contents.
    //
    // A mirror lives only as long as its buffer. ByteBuffer.allocateDirect's
    // memory is a non-movable array in ART's own heap; once the collector frees
    // it, a write-back lands on whatever dlmalloc put there next, chunk headers
    // included. Apple Flinger (libGDX) died that way after two minutes: "Corrupt
    // heap detected in: dispose_chunk" in the next collection.
    struct DirectMirror {
        std::byte* host = nullptr;
        std::uint32_t guest = 0;
        std::uint64_t capacity = 0;
        // The buffers whose memory `host` is: a duplicate and its original are
        // one memory, and the guest may keep the address of either.
        std::vector<jweak> buffers;
        // The memory is not a Java array (Buffer.hasArray() is false): native
        // code lent it to Java and takes it back on its own schedule. A camera
        // Image plane is the case: after Image.close() the camera fills the same
        // memory with a later frame while the closed plane's buffer object can
        // live on until the next collection. Writing the guest's copy back then
        // would lay a stale frame over a new one, so such a mirror is written
        // back once after each refresh, not at every boundary.
        bool external = false;
        // Refreshed from Java's memory since its last write-back: the guest may
        // still be working on these bytes.
        bool unsynced = false;
        // For a Java array: the bytes both sides had when they were last found
        // different and made equal. Tells who changed a byte.
        std::vector<std::byte> synced;
        std::uint64_t asked_in = 0;  // see t_last_pass
    };
    std::vector<DirectMirror> mirrors;
    std::mutex mirrors_mutex;
    std::uint64_t passes = 0;  // SyncDirectBuffers calls; under mirrors_mutex
    // Read without the lock on every JNI call: the answer to "is there anything
    // to write back" is no nearly always, and a lock there would sit on the path
    // every guest JNI call takes.
    std::atomic<std::size_t> mirror_count{0};
    bool mirror_refused = false;

    std::mutex mutex;

    // Guest threads call JNI concurrently: the reference tables are shared, and
    // an unsynchronized push_back here reallocates host memory under another
    // thread's feet (that is how a guest pointer ended up inside the loader).
    mutable std::recursive_mutex refs_mutex;

    // ---- references -------------------------------------------------------

    // Called from an env stub; diagnostics name the stub that produced a null.
    // Guest threads call JNI at the same time, so these are per-thread: a shared
    // string names a null after whichever call happened to run last elsewhere,
    // which is worse than no name at all.
    inline static thread_local std::size_t current_env_index = 0;
    inline static thread_local std::uint32_t current_env_lr = 0;
    // The Java method being called, null outside one. Its name is only put
    // together for a log line (CurrentCallNote).
    inline static thread_local const MethodRef* current_call = nullptr;

    // " from <name><signature>", or nothing outside a method call.
    static std::string CurrentCallNote() {
        return current_call != nullptr
                   ? " from " + current_call->name + current_call->signature
                   : std::string();
    }

    // Names the throwable the framework left pending, if any. A pending
    // exception makes every later JNI call return zero, so it has to show up in
    // the log next to the value it spoiled.
    static std::string PendingException(JNIEnv* env) {
        if (!env->ExceptionCheck()) {
            return std::string();
        }
        // CheckJNI aborts on any lookup made with the exception pending, so it
        // comes off the thread while it is named and goes back on afterwards.
        jthrowable thrown = env->ExceptionOccurred();
        env->ExceptionClear();
        std::string name = "?";
        jclass type = thrown != nullptr ? env->GetObjectClass(thrown) : nullptr;
        if (type != nullptr) {
            // getName belongs to Class; on the throwable it raises
            // NoSuchMethodError, which would replace the exception being named.
            jclass class_class = env->GetObjectClass(type);
            jmethodID get_name =
                class_class != nullptr
                    ? env->GetMethodID(class_class, "getName", "()Ljava/lang/String;")
                    : nullptr;
            if (get_name != nullptr) {
                auto text = static_cast<jstring>(env->CallObjectMethod(type, get_name));
                if (text != nullptr) {
                    const char* chars = env->GetStringUTFChars(text, nullptr);
                    if (chars != nullptr) {
                        name = chars;
                        env->ReleaseStringUTFChars(text, chars);
                    }
                }
            }
            if (class_class != nullptr) {
                env->DeleteLocalRef(class_class);
            }
            env->DeleteLocalRef(type);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        if (thrown != nullptr) {
            // The guest decides what to do with a framework failure, exactly as
            // on a device: the exception stays pending, only described here.
            env->Throw(thrown);
            env->DeleteLocalRef(thrown);
        }
        return name;
    }

    // Guest native code cannot handle a Java exception: there is no catch block
    // in C, and code of the archive's era almost never checks for one. Left
    // pending, the throwable follows the guest into its next JNI call, where
    // CheckJNI ends the whole process -- and that next call could not have done
    // anything useful with an exception pending anyway. The framework's refusal
    // is therefore logged and dropped, and the call that follows answers what
    // the platform of that era answered: null. ExceptionCheck and the other
    // three inspection entries are exempt, so a guest that looks first still
    // sees it.
    //
    // `context` names where the throwable was found: a guest env call, or the
    // return to the Java half of this process, which is the same trap seen from
    // the other side.
    static void DropPendingException(JNIEnv* env, const char* context) {
        if (!env->ExceptionCheck()) {
            return;
        }
        jthrowable thrown = env->ExceptionOccurred();
        env->ExceptionClear();
        if (thrown == nullptr) {
            return;
        }
        // With the throwable no longer pending, the calls below are ordinary
        // JNI. `getName` is a method of Class, not of the throwable, and asking
        // for it on the throwable itself raises a NoSuchMethodError that would
        // replace the exception this log line is about.
        std::string type_name = "?";
        std::string message;
        jclass type = env->GetObjectClass(thrown);
        if (type != nullptr) {
            jclass class_class = env->GetObjectClass(type);
            if (class_class != nullptr) {
                jmethodID get_name =
                    env->GetMethodID(class_class, "getName", "()Ljava/lang/String;");
                if (get_name != nullptr) {
                    auto text = static_cast<jstring>(env->CallObjectMethod(type, get_name));
                    type_name = StringOf(env, text);
                    if (text != nullptr) {
                        env->DeleteLocalRef(text);
                    }
                }
                env->DeleteLocalRef(class_class);
            }
            jmethodID get_message = env->GetMethodID(type, "getMessage", "()Ljava/lang/String;");
            if (get_message != nullptr) {
                auto text = static_cast<jstring>(env->CallObjectMethod(thrown, get_message));
                message = StringOf(env, text);
                if (text != nullptr) {
                    env->DeleteLocalRef(text);
                }
            }
            env->DeleteLocalRef(type);
        }
        if (LogAllowed("jni-pending", 16)) {
            ARMBAT_LOG_WARN("Armbat",
                                "jni: dropped %s%s%s from the guest's native side %s",
                                type_name.c_str(), message.empty() ? "" : ": ", message.c_str(),
                                context);
        }
        env->DeleteLocalRef(thrown);
    }

    // The JNI functions the specification lets native code call with an
    // exception pending. The bridge's own handlers for them may still make
    // other host calls (a release copies the guest's buffer back), so the
    // throwable is taken off the thread around the handler and put back after.
    static bool SafeWithPendingException(std::size_t index) {
        switch (index) {
            case JNI_IDX(PushLocalFrame):
            case JNI_IDX(PopLocalFrame):
            case JNI_IDX(DeleteGlobalRef):
            case JNI_IDX(DeleteLocalRef):
            case JNI_IDX(DeleteWeakGlobalRef):
            case JNI_IDX(MonitorExit):
            case JNI_IDX(ReleaseStringChars):
            case JNI_IDX(ReleaseStringUTFChars):
            case JNI_IDX(ReleaseStringCritical):
            case JNI_IDX(ReleasePrimitiveArrayCritical):
            case JNI_IDX(ReleaseBooleanArrayElements):
            case JNI_IDX(ReleaseByteArrayElements):
            case JNI_IDX(ReleaseCharArrayElements):
            case JNI_IDX(ReleaseShortArrayElements):
            case JNI_IDX(ReleaseIntArrayElements):
            case JNI_IDX(ReleaseLongArrayElements):
            case JNI_IDX(ReleaseFloatArrayElements):
            case JNI_IDX(ReleaseDoubleArrayElements):
                return true;
            default:
                return false;
        }
    }

    // The env calls that can run Java code on the calling thread: method calls,
    // constructors, and the lookups and static field accesses that initialize
    // a class. A mirrored direct buffer is written back before these, not before
    // every env call: ShootAR's camera thread had 30 Image-plane mirrors (40 MB)
    // and Unity's main thread wraps its JNI work in PushLocalFrame,
    // ExceptionCheck and PopLocalFrame, so each of those copied 40 MB and the
    // game drew no frame after the camera started.
    static bool EntersJava(std::size_t index) {
        if ((index >= JNI_IDX(CallObjectMethod) && index <= JNI_IDX(CallNonvirtualVoidMethodA)) ||
            (index >= JNI_IDX(CallStaticObjectMethod) && index <= JNI_IDX(CallStaticVoidMethodA)) ||
            (index >= JNI_IDX(GetStaticFieldID) && index <= JNI_IDX(SetStaticDoubleField))) {
            return true;
        }
        switch (index) {
            case JNI_IDX(DefineClass):
            case JNI_IDX(FindClass):
            case JNI_IDX(ThrowNew):
            case JNI_IDX(ExceptionDescribe):
            case JNI_IDX(AllocObject):
            case JNI_IDX(NewObject):
            case JNI_IDX(NewObjectV):
            case JNI_IDX(NewObjectA):
            case JNI_IDX(GetMethodID):
            case JNI_IDX(GetFieldID):
            case JNI_IDX(GetStaticMethodID):
                return true;
            default:
                return false;
        }
    }

    static jthrowable HoldPendingException(JNIEnv* env) {
        if (env == nullptr || !env->ExceptionCheck()) {
            return nullptr;
        }
        jthrowable thrown = env->ExceptionOccurred();
        env->ExceptionClear();
        return thrown;
    }

    // The guest's own exception wins over anything the handler raised: on a
    // device these calls do not touch the pending one at all.
    static void RestoreHeldException(JNIEnv* env, jthrowable held) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->Throw(held);
        env->DeleteLocalRef(held);
    }

    // Shallow size of an array the guest is being handed. Only arrays big enough
    // to matter for the byte budget are counted; a decoded 256x256 image is
    // exactly the case that fills the heap (int[65538] is 256 KiB plus header).
    static std::size_t ArrayBytesOf(JNIEnv* env, jobject object, const char* descriptor) {
        if (object == nullptr || descriptor == nullptr || descriptor[0] != '[' ||
            env->ExceptionCheck()) {
            return 0;
        }
        std::size_t width = sizeof(void*);
        switch (descriptor[1]) {
            case 'Z':
            case 'B': width = 1; break;
            case 'C':
            case 'S': width = 2; break;
            case 'I':
            case 'F': width = 4; break;
            case 'J':
            case 'D': width = 8; break;
            default: break;
        }
        const jsize length = env->GetArrayLength(static_cast<jarray>(object));
        const std::size_t elements = static_cast<std::size_t>(length) * width;
        return elements >= kTrackedArrayBytes ? elements + 16 : 0;
    }

    // ART answers a call that returns an object with a *local* reference: an
    // entry in the calling thread's local table, released when a native call
    // returns to Java. A guest thread that runs its own loop never returns to
    // Java, so that entry stays forever -- and it is not the handle the guest
    // uses anyway, the global reference made below is. A heap dump of a guest
    // that decodes images through Java showed 921 image arrays (229 MB) sitting
    // in one thread's local table while the handles accounted for 32 MB.
    static void ReleaseIfLocal(JNIEnv* env, jobject object) {
        if (object != nullptr && env->GetObjectRefType(object) == JNILocalRefType) {
            env->DeleteLocalRef(object);
        }
    }

    // `own_local` says whether the caller obtained `object` from a JNI call it
    // made (and so may delete the local reference ART made for it). A reference
    // ART passes into a native method belongs to the Java frame and is left
    // alone.
    std::uint32_t Handle(JNIEnv* env, jobject object, std::size_t bytes = 0,
                         bool own_local = true) {
        if (env->ExceptionCheck()) {
            // CheckJNI kills the process when a global ref is made with a pending
            // exception; a device running the same app non-debuggable would just
            // keep it pending. Hand the exception back to the guest and answer
            // with a null handle.
            jthrowable thrown = env->ExceptionOccurred();
            env->ExceptionClear();
            if (thrown != nullptr) {
                env->Throw(thrown);
                env->DeleteLocalRef(thrown);
            }
            return 0;
        }
        if (object == nullptr) {
            // A null from ExceptionOccurred means "no exception", which is the
            // normal answer, not a failure worth a log line. A null the Java
            // frame passes into a native method (own_local false) is an
            // argument, not a JNI result: current_env_index then still names
            // the guest's previous call. Dropbox logged "#23 produced a null
            // object" (23 is DeleteLocalRef, which makes no object) next to the
            // first calls of its natives that take object arguments, and the
            // sweep took it for the app's first error. The rest is a
            // bounded sample per JNI function: a guest that reads optional files
            // produces them by the dozen and each one buries a line that
            // matters, and one busy call site (JNA's callback) must not use up
            // the sample of every other.
            if (own_local && current_env_index != 0 && current_env_index != JNI_IDX(ExceptionOccurred) &&
                LogAllowed(("jni-null-" + std::to_string(current_env_index)).c_str(), 10)) {
                const std::string thrown = PendingException(env);
                if (thrown.empty()) {
                    ARMBAT_LOG_ERROR("Armbat",
                                        "jni: #%zu at 0x%08x produced a null object%s",
                                        current_env_index, current_env_lr,
                                        CurrentCallNote().c_str());
                } else {
                    ARMBAT_LOG_ERROR("Armbat",
                                        "jni: #%zu at 0x%08x produced a null object%s with %s",
                                        current_env_index, current_env_lr,
                                        CurrentCallNote().c_str(), thrown.c_str());
                }
            }
            return 0;
        }
        const std::lock_guard lock(refs_mutex);
        const auto known = ref_ids.find(object);
        if (known != ref_ids.end()) {
            // ART answers a different reference for the same object on different
            // calls, and a reference slot can name another object once the frame
            // that owned it pops, so a key is verified and not trusted.
            if (env->IsSameObject(refs[known->second - 1].object, object)) {
                // The handle exists; the local reference ART just made is still
                // ours to drop.
                if (own_local) {
                    ReleaseIfLocal(env, object);
                }
                return known->second;
            }
            ref_ids.erase(known);
        }
        // Every handle is a real global reference. The guest hands handles to
        // other threads and gives them back to Java after the call that made
        // them (Unity's proxy return does exactly that); a local reference is
        // dead in both cases.
        jobject kept = env->NewGlobalRef(object);
        if (kept == nullptr) {
            ARMBAT_LOG_ERROR("Armbat",
                                "jni: #%zu could not make a ref of %p (refs=%zu)",
                                current_env_index, static_cast<void*>(object), refs.size());
            return 0;
        }
        const std::uint32_t handle = InsertRef(kept, false);
        ref_ids.emplace(kept, handle);
        if (bytes != 0) {
            const std::uint32_t tracked =
                static_cast<std::uint32_t>(bytes > 0xFFFFFFFFu ? 0xFFFFFFFFu : bytes);
            refs[handle - 1].bytes = tracked;
            local_ref_bytes.fetch_add(tracked, std::memory_order_relaxed);
        }
        const PendingRef made{handle, refs[handle - 1].generation, false};
        if (!g_local_frames.empty()) {
            // The frame owns it: ReleaseLocalFrame hands it back when the native
            // call that made it returns.
            AddToFrame(made);
        } else {
            // Nothing else will hand it back: the guest runs its own loop and
            // never returns to Java, so only the thread's exit can release it.
            g_thread_refs.push_back(made);
        }
        local_refs.push_back(made);
        local_ref_count.fetch_add(1, std::memory_order_relaxed);
        local_ref_history.store(local_refs.size(), std::memory_order_relaxed);
        if (own_local) {
            ReleaseIfLocal(env, object);
        }
        return handle;
    }

    // Caller holds refs_mutex. A native method that runs an engine's whole loop
    // never returns, so its frame drops the released references itself before it
    // grows: the list is never longer than twice what is alive.
    void AddToFrame(const PendingRef& ref) {
        std::vector<PendingRef>& frame = g_local_frames.back();
        if (frame.size() >= 1024 && frame.size() == frame.capacity()) {
            std::erase_if(frame, [this](const PendingRef& made) {
                const Ref& entry = refs[made.handle - 1];
                return entry.object == nullptr || entry.generation != made.generation;
            });
            frame.reserve(frame.size() * 2);
        }
        frame.push_back(ref);
    }

    // A handle the guest keeps for the life of the process. The reference is
    // made in the caller's frame but never released by it: the platform hands
    // an activity object to native code once and the archive uses it from every
    // thread afterwards.
    std::uint32_t PersistentHandle(JNIEnv* env, jobject object) {
        if (object == nullptr) {
            return 0;
        }
        const std::lock_guard lock(refs_mutex);
        const auto known = ref_ids.find(object);
        if (known != ref_ids.end() &&
            env->IsSameObject(refs[known->second - 1].object, object)) {
            return known->second;
        }
        jobject kept = env->NewGlobalRef(object);
        if (kept == nullptr) {
            return 0;
        }
        const std::uint32_t handle = InsertRef(kept, true);
        ref_ids.emplace(kept, handle);
        return handle;
    }

    // Caller holds refs_mutex.
    std::uint32_t InsertRef(jobject object, bool guest_owned) {
        ++next_generation;
        if (free_refs.size() > kRecycleDelay) {
            const std::uint32_t handle = free_refs.front();
            free_refs.pop_front();
            refs[handle - 1].Set(object, guest_owned, next_generation);
            return handle;
        }
        return refs.Append(
            [&](Ref& entry) { entry.Set(object, guest_owned, next_generation); });
    }

    // Frees one handle. A handle of the other kind was not ours to free: the
    // guest is deleting a reference it never owned. A generation of zero means
    // "whatever occupies the slot now", which is what an explicit
    // DeleteLocalRef/DeleteGlobalRef from the guest asks for.
    void ReleaseRef(std::uint32_t handle, bool guest_owned, std::uint32_t generation = 0) {
        JNIEnv* env = HostEnv();
        if (env == nullptr) {
            return;
        }
        const std::lock_guard lock(refs_mutex);
        ReleaseRefLocked(handle, guest_owned, generation);
    }

    // Caller holds refs_mutex. A local reference leaves the live count as it
    // goes: the budget is about how many are alive, not how many were ever made.
    void ReleaseRefLocked(std::uint32_t handle, bool guest_owned,
                          std::uint32_t generation = 0) {
        JNIEnv* env = HostEnv();
        if (env == nullptr || handle == 0 || handle > refs.size()) {
            return;
        }
        Ref& entry = refs[handle - 1];
        if (entry.object == nullptr || entry.guest_owned != guest_owned) {
            return;
        }
        if (generation != 0 && entry.generation != generation) {
            return;
        }
        FreeRefLocked(env, handle, entry.object.exchange(nullptr));
    }

    // Caller holds refs_mutex and has taken `object` out of the entry, so that
    // Resolve no longer hands it out when ART frees it.
    void FreeRefLocked(JNIEnv* env, std::uint32_t handle, jobject object) {
        Ref& entry = refs[handle - 1];
        const bool guest_owned = entry.guest_owned;
        if (entry.bytes != 0) {
            // Under refs_mutex, so the counter is only ever changed by one thread
            // at a time; the read-modify-write cannot lose another release.
            const std::size_t tracked = local_ref_bytes.load(std::memory_order_relaxed);
            local_ref_bytes.store(tracked >= entry.bytes ? tracked - entry.bytes : 0,
                                  std::memory_order_relaxed);
        }
        if (entry.weak) {
            env->DeleteWeakGlobalRef(static_cast<jweak>(object));
        } else {
            env->DeleteGlobalRef(object);
            ref_ids.erase(object);
        }
        entry.Set(nullptr, false, 0);
        if (!guest_owned) {
            const std::size_t live = local_ref_count.load(std::memory_order_relaxed);
            if (live > 0) {
                local_ref_count.store(live - 1, std::memory_order_relaxed);
            }
        }
        // A freed slot is handed out again, but only after kRecycleDelay newer
        // ones were freed. A guest that keeps a handle past the call that made
        // it is broken, and the cheapest way to say so is a null reference: a
        // slot recycled at once would hand it a live but unrelated object, which
        // reads as a random type error deep inside the app. Never recycling grew
        // the table by one Ref per handle ever made: libGDX makes one per GL
        // call from Java, and Apple Flinger's table took about 100 MB a minute.
        free_refs.push_back(handle);
    }

    // A reference the guest deletes is released when the call that deleted it
    // returns, not at the delete itself. Unity's proxy return deletes the boxed
    // result and then hands the same reference back to Java; a device without
    // CheckJNI reads the freed slot and gets away with it, so the container has
    // to keep the reference alive until the call is over.
    void MarkDeleted(std::uint32_t handle, bool guest_owned) {
        const std::lock_guard lock(refs_mutex);
        if (handle == 0 || handle > refs.size()) {
            return;
        }
        Ref& entry = refs[handle - 1];
        if (entry.object == nullptr || entry.guest_owned != guest_owned || entry.deleted) {
            return;
        }
        entry.deleted = true;
        ref_ids.erase(entry.object);
        if (!g_local_frames.empty()) {
            const PendingRef pending{handle, entry.generation, guest_owned};
            AddToFrame(pending);
            g_recent_deletes.push_back(pending);
            if (g_recent_deletes.size() > kDeferredDeletes) {
                // Released now; the frame's later release finds the slot empty
                // (or of another generation) and leaves it alone.
                const PendingRef oldest = g_recent_deletes.front();
                g_recent_deletes.pop_front();
                ReleaseRefLocked(oldest.handle, oldest.guest_owned, oldest.generation);
            }
            return;
        }
        ReleaseRef(handle, guest_owned, entry.generation);
    }

    // Caller holds refs_mutex. Takes the object out of an entry nobody resolved
    // since the last pass; null, and nothing changed, when somebody did. Resolve
    // takes no lock: it marks the entry, then reads the object. This hides the
    // object, then reads the mark, so one of the two sees the other: the entry
    // stays, or Resolve finds null and looks again under the lock. That needs
    // all four to be sequentially consistent.
    static jobject TakeUnused(Ref& entry) {
        if (entry.touched.load()) {
            return nullptr;
        }
        const jobject object = entry.object.exchange(nullptr);
        if (entry.touched.load()) {
            entry.object.store(object);
            return nullptr;
        }
        return object;
    }

    // Drops the local references the guest stopped using once its list is over
    // budget, oldest first. Pure global references are never touched: the guest
    // owns those. Nothing is dropped while the guest holds fewer than the budget,
    // so a normal session never sees this run at all.
    void TrimLocalRefs() {
        // Trimmed only once the table is well past the budget, so the scan is
        // rare: a call that runs every time the count sits at the limit turns
        // the whole JNI path into a table walk. The history list is compacted
        // on its own, larger limit: released slots stay in it until then.
        static constexpr std::size_t kSlack = 4096;
        static constexpr std::size_t kListLimit = 65536;
        const std::size_t live_now = local_ref_count.load(std::memory_order_relaxed);
        const std::size_t kept_before = local_ref_kept.load(std::memory_order_relaxed);
        if (live_now < kept_before) {
            local_ref_kept.store(live_now, std::memory_order_relaxed);
        }
        const bool over_budget = live_now > std::max(kLocalRefBudget, kept_before) + kSlack;
        // Memory, not the count, is what an image-sized array spends: a thousand
        // of them sit far below the count budget and still fill the heap.
        const std::size_t bytes_now = local_ref_bytes.load(std::memory_order_relaxed);
        const std::size_t bytes_before = local_ref_kept_bytes.load(std::memory_order_relaxed);
        if (bytes_now < bytes_before) {
            local_ref_kept_bytes.store(bytes_now, std::memory_order_relaxed);
        }
        const bool over_bytes = bytes_now > kLocalRefBytes && bytes_now > bytes_before + kLocalRefBytes / 4;
        if (!over_budget && !over_bytes &&
            local_ref_history.load(std::memory_order_relaxed) <= kListLimit) {
            return;
        }
        std::size_t kept_count = 0;
        std::size_t dropped_count = 0;
        JNIEnv* const env = HostEnv();
        if (env == nullptr) {
            return;
        }
        {
            const std::lock_guard lock(refs_mutex);
            // One pass, in place: the list keeps its order (creation order).
            std::size_t write = 0;
            const std::size_t recent = over_bytes ? kLocalRefRecentLarge : kLocalRefRecent;
            const std::size_t recent_from =
                local_refs.size() > recent ? local_refs.size() - recent : 0;
            for (std::size_t i = 0; i < local_refs.size(); ++i) {
                const PendingRef made = local_refs[i];
                const std::uint32_t handle = made.handle;
                if (handle == 0 || handle > refs.size()) {
                    continue;
                }
                Ref& entry = refs[handle - 1];
                if (entry.object == nullptr || entry.guest_owned ||
                    entry.generation != made.generation) {
                    continue;   // already released by the guest
                }
                // A compaction pass drops nothing: only a table over budget may
                // retire a reference the guest has not resolved lately.
                const jobject unused = (over_budget || over_bytes) && i < recent_from
                                           ? TakeUnused(entry)
                                           : nullptr;
                if (unused == nullptr) {
                    if (over_budget || over_bytes) {
                        entry.touched = false;
                    }
                    local_refs[write++] = made;
                } else {
                    FreeRefLocked(env, handle, unused);
                    ++dropped_count;
                }
            }
            local_refs.resize(write);
            kept_count = local_refs.size();
            local_ref_count.store(kept_count, std::memory_order_relaxed);
            local_ref_history.store(kept_count, std::memory_order_relaxed);
            local_ref_kept.store(kept_count, std::memory_order_relaxed);
            local_ref_kept_bytes.store(local_ref_bytes.load(std::memory_order_relaxed),
                                       std::memory_order_relaxed);
            // A reference the guest released itself leaves a dead handle in this
            // thread's exit list. Compact it so a long session does not keep a
            // word per handle it ever made.
            if (g_thread_refs.size() > 1024) {
                std::size_t keep = 0;
                for (const PendingRef& made : g_thread_refs) {
                    const bool live = made.handle != 0 && made.handle <= refs.size() &&
                                      refs[made.handle - 1].object != nullptr &&
                                      refs[made.handle - 1].generation == made.generation;
                    if (live) {
                        g_thread_refs[keep++] = made;
                    }
                }
                g_thread_refs.resize(keep);
            }
        }
        if (dropped_count != 0 && LogAllowed("jni-budget", 8)) {
            ARMBAT_LOG_INFO("Armbat",
                            "jni: released %zu local references the guest never deleted (%zu "
                            "kept, %zu KiB of objects still held)",
                            dropped_count, kept_count,
                            local_ref_bytes.load(std::memory_order_relaxed) / 1024);
        }
    }

    // Drops the references this thread made and the guest never deleted. A
    // native activity's own thread never returns to Java, so this is the only
    // point at which its references -- an image-sized array per loaded file --
    // can be handed back; the platform does the same at DetachCurrentThread.
    void ReleaseThreadRefs() {
        if (g_thread_refs.empty()) {
            return;
        }
        std::vector<PendingRef> handles;
        handles.swap(g_thread_refs);
        JNIEnv* env = HostEnv();
        if (env == nullptr) {
            return;
        }
        const std::lock_guard lock(refs_mutex);
        for (const PendingRef& made : handles) {
            ReleaseRefLocked(made.handle, false, made.generation);
        }
    }

    // Drops every reference the native call that just returned had handed out.
    // Without this each proxy callback left a Method, an Object[], a Long and a
    // Class behind until ART's global table overflowed. `base` is the depth the
    // call started at: a guest that pushed a frame and never popped it is
    // cleaned up here as well, and its references cannot outlive the call's.
    void ReleaseLocalFrame(std::size_t base) {
        while (g_local_frames.size() > base) {
            std::vector<PendingRef> pending = std::move(g_local_frames.back());
            g_local_frames.pop_back();
            for (const PendingRef& ref : pending) {
                ReleaseRef(ref.handle, ref.guest_owned, ref.generation);
            }
        }
    }

    // Takes the returned handle out of the call's frame: it must stay valid one
    // step longer than everything else this call created, because ART turns it
    // into a Java value after the call returns.
    // `base` is the call's own frame; the guest may have pushed more on it.
    void DeferReturn(std::uint32_t handle, std::size_t base) {
        for (std::size_t i = base; i < g_local_frames.size(); ++i) {
            std::vector<PendingRef>& frame = g_local_frames[i];
            for (auto it = frame.begin(); it != frame.end();) {
                if (it->handle != handle) {
                    ++it;
                    continue;
                }
                // A native method called inside this one left its answer here;
                // Java has had that object since.
                if (const PendingRef inner = g_deferred_return.pending.ref; inner.handle != handle) {
                    ReleaseRef(inner.handle, inner.guest_owned, inner.generation);
                }
                g_deferred_return.pending = OwnedRef{*it, this};
                it = frame.erase(it);
            }
        }
    }

    // Releases the returns of threads that exited after their last native call
    // (see DeferredReturn). A handle of another bridge -- one this process had
    // before the container was rebuilt -- went with that bridge's tables.
    void ReleaseOrphanedReturns() {
        OrphanedReturns& orphans = Orphans();
        if (orphans.count.load(std::memory_order_acquire) == 0) {
            return;
        }
        std::vector<OwnedRef> returns;
        {
            const std::lock_guard lock(orphans.mutex);
            returns.swap(orphans.returns);
            orphans.count.store(0, std::memory_order_release);
        }
        for (const OwnedRef& orphan : returns) {
            if (orphan.owner == this) {
                ReleaseRef(orphan.ref.handle, orphan.ref.guest_owned, orphan.ref.generation);
            }
        }
    }

    // The host reference behind a guest handle. No lock: an entry never moves,
    // and a handle another thread releases during the call was as dangling the
    // moment a lock here would have been let go. The mark comes before the read,
    // see TakeUnused.
    jobject Resolve(std::uint32_t handle) const {
        if (handle == 0 || handle > refs.size()) {
            if (handle != 0) {
                ARMBAT_LOG_ERROR("Armbat",
                                    "jni: #%zu at 0x%08x has a bad handle %u (refs=%zu)",
                                    current_env_index, current_env_lr, handle, refs.size());
            }
            return nullptr;
        }
        Ref& entry = refs[handle - 1];
        // Read first: most calls name a reference that is marked already, and
        // the entries of many threads share a cache line.
        if (!entry.touched.load()) {
            entry.touched.store(true);
        }
        jobject object = entry.object.load();
        if (object == nullptr) [[unlikely]] {
            const std::lock_guard lock(refs_mutex);
            object = entry.object.load();
        }
        if (object == nullptr && LogAllowed("jni-released", 40)) {
            // The guest kept a handle past its release, and Java now sees null
            // where the guest passed an object.
            ARMBAT_LOG_ERROR("Armbat", "jni: #%zu at 0x%08x uses released handle %u",
                             current_env_index, current_env_lr, handle);
        }
        return object;
    }

    // ---- guest tables -----------------------------------------------------

    std::uint32_t MakeTrap(std::uint32_t svc) {
        const std::uint32_t stub = imports.AllocateData(8);
        if (stub == 0) {
            return 0;
        }
        auto* code = reinterpret_cast<std::uint32_t*>(arena.Ptr(stub));
        code[0] = 0xEF000000u | (svc & 0x00FFFFFFu);
        code[1] = 0xE12FFF1Eu;  // bx lr
        return stub;
    }

    std::uint32_t BuildTable(std::uint32_t base, std::size_t count) {
        const std::uint32_t table = imports.AllocateData(static_cast<std::uint32_t>((4 + count) * 4));
        if (table == 0) {
            return 0;
        }
        auto* slots = reinterpret_cast<std::uint32_t*>(arena.Ptr(table));
        // Element n of the array is function n of the interface: the guest
        // indexes the table directly, and a trap must dispatch the handler
        // registered under that same number.
        for (std::size_t i = 0; i < count; ++i) {
            slots[i] = MakeTrap(base + static_cast<std::uint32_t>(i));
        }
        return table;
    }

    // ---- direct buffers ---------------------------------------------------

    // A camera plane is refreshed once a frame. Nine refreshes of large external
    // memory from the 100th and from the 1000th on (three frames' planes each)
    // are sampled into the log: 0/0/0 is a frame nobody filled, a luma plane
    // near 16 a covered lens. Called with mirrors_mutex held.
    unsigned int external_refreshes = 0;
    void NoteExternalRefresh(const std::byte* host, std::uint64_t capacity) {
        if (capacity < 320 * 240 / 2) {
            return;
        }
        const unsigned int count = ++external_refreshes;
        if ((count < 100 || count > 108) && (count < 1000 || count > 1008)) {
            return;
        }
        unsigned int low = 255;
        unsigned int high = 0;
        unsigned int sum = 0;
        for (std::uint64_t i = 0; i < 1024; ++i) {
            const auto value = std::to_integer<unsigned int>(host[i * capacity / 1024]);
            low = std::min(low, value);
            high = std::max(high, value);
            sum += value;
        }
        ARMBAT_LOG_INFO("Armbat", "jni: external buffer refresh %u, %llu bytes, min/mean/max %u/%u/%u",
                        count, static_cast<unsigned long long>(capacity), low, sum / 1024, high);
    }

    // The arena address of a direct buffer's contents. A buffer that already
    // lives in the arena (one the guest made with NewDirectByteBuffer) answers
    // with its own offset; a buffer Java allocated is copied into an arena block
    // the guest can read, and remembered so the copy is written back before Java
    // looks at it again.
    //
    // Copying in on request is what brings Java's bytes over: Java refills its
    // buffer between two native calls, and the guest has to see them. Memory
    // Java does not own is copied in on every request after a write-back; a
    // Java array's mirror keeps the guest's copy (see the reuse branch). A
    // buffer of the same size that the collector frees and the allocator reuses
    // is the same memory, so the existing mirror is refreshed and reused
    // instead of leaking a new one.
    std::uint32_t DirectBufferAddress(JNIEnv* env, jobject buffer) {
        auto* host = static_cast<std::byte*>(env->GetDirectBufferAddress(buffer));
        if (host == nullptr) {
            return 0;
        }
        const auto bytes = reinterpret_cast<std::uintptr_t>(host);
        const auto base = reinterpret_cast<std::uintptr_t>(arena.Base());
        if (bytes >= base && bytes < base + arena.Size()) {
            return static_cast<std::uint32_t>(bytes - base);
        }
        const jlong capacity = env->GetDirectBufferCapacity(buffer);
        if (capacity <= 0) {
            return 0;
        }
        const std::uint64_t bytes_needed = DirectBufferBytes(env, buffer, capacity);
        if (bytes_needed == 0 || bytes_needed > 0x7fffffffULL) {
            return 0;
        }
        const bool external = ExternalMemory(env, buffer);
        const std::lock_guard lock(mirrors_mutex);
        for (auto it = mirrors.begin(); it != mirrors.end(); ++it) {
            if (it->host != host || it->capacity != bytes_needed) {
                continue;
            }
            const jobject alive = AliveBuffer(env, *it);
            if (alive == nullptr) {
                // Its buffers are gone and this one took over the memory.
                DropMirror(env, *it);
                mirrors.erase(it);
                break;
            }
            env->DeleteLocalRef(alive);
            KeepWithBuffer(env, *it, buffer);
            if (it->external && !it->unsynced) {
                // Written back already: what the owner put there since is newer.
                std::memcpy(arena.Ptr(it->guest), host, it->capacity);
                it->unsynced = true;
                NoteExternalRefresh(host, it->capacity);
            } else if (!it->external) {
                // Right after a crossing the two are equal already, the first
                // time a native method asks.
                if (t_last_pass == 0 || it->asked_in == t_last_pass) {
                    SyncMirror(*it);
                }
                it->asked_in = t_last_pass;
            }
            return it->guest;
        }
        const std::uint32_t guest = container.Heap().Allocate(static_cast<std::uint32_t>(bytes_needed));
        if (guest == 0) {
            mirror_count.store(mirrors.size(), std::memory_order_release);
            // Answering null is what the old code did for every host buffer, and
            // the guest dereferences it; there is nothing better to hand out.
            if (!mirror_refused) {
                mirror_refused = true;
                ARMBAT_LOG_WARN("Armbat",
                                "jni: no arena room to mirror a %lld-byte direct buffer",
                                static_cast<long long>(bytes_needed));
            }
            return 0;
        }
        for (DirectMirror& other : mirrors) {
            // A slice and its whole are the same memory: the guest's writes
            // through the one are in the copy for the other.
            if (!other.external && Overlap(other, host, bytes_needed)) {
                SyncMirror(other);
            }
        }
        std::memcpy(arena.Ptr(guest), host, static_cast<std::size_t>(bytes_needed));
        mirrors.push_back(DirectMirror{host, guest, bytes_needed, {env->NewWeakGlobalRef(buffer)},
                                       external, external, {}, t_last_pass});
        if (!external) {
            mirrors.back().synced.assign(host, host + bytes_needed);
        }
        mirror_count.store(mirrors.size(), std::memory_order_release);
        // Every live mirror is visited at every Java boundary, so a count that
        // keeps doubling is time and memory a session loses.
        const std::size_t count = mirrors.size();
        if (count >= 64 && (count & (count - 1)) == 0) {
            std::uint64_t total = 0;
            for (const DirectMirror& mirror : mirrors) {
                total += mirror.capacity;
            }
            ARMBAT_LOG_INFO("Armbat", "jni: %zu direct buffers mirrored, %llu KiB", count,
                            static_cast<unsigned long long>(total / 1024));
        }
        return guest;
    }

    // ByteBuffer and its hasArray(), looked up once.
    std::once_flag byte_buffer_once;
    jclass byte_buffer_class = nullptr;
    jmethodID byte_buffer_has_array = nullptr;

    // True for a ByteBuffer whose memory is not a Java array. On ART,
    // ByteBuffer.allocateDirect memory is a non-movable byte[] and hasArray()
    // answers true; a buffer native code made with NewDirectByteBuffer (an
    // Image plane) or a mapped file has no array. A view such as
    // asFloatBuffer() is not a ByteBuffer and keeps the Java-array rule, as
    // does anything the lookup fails on.
    bool ExternalMemory(JNIEnv* env, jobject buffer) {
        if (env->ExceptionCheck()) {
            return false;
        }
        std::call_once(byte_buffer_once, [&] {
            jclass type = env->FindClass("java/nio/ByteBuffer");
            if (type == nullptr) {
                env->ExceptionClear();
                return;
            }
            byte_buffer_has_array = env->GetMethodID(type, "hasArray", "()Z");
            if (byte_buffer_has_array == nullptr) {
                env->ExceptionClear();
            } else {
                byte_buffer_class = static_cast<jclass>(env->NewGlobalRef(type));
            }
            env->DeleteLocalRef(type);
        });
        if (byte_buffer_class == nullptr || !env->IsInstanceOf(buffer, byte_buffer_class)) {
            return false;
        }
        const jboolean has_array = env->CallBooleanMethod(buffer, byte_buffer_has_array);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return false;
        }
        return has_array == JNI_FALSE;
    }

    // Makes the two sides equal again: a byte one of them changed goes to the
    // other, and the guest's wins when both did. Mostly nobody wrote anything,
    // and looking at the two costs less than the copy that used to be made here.
    // True when Java's memory changed. Caller holds mirrors_mutex.
    bool SyncMirror(DirectMirror& mirror) {
        constexpr std::size_t kBlock = 4096;
        auto* const guest = reinterpret_cast<std::byte*>(arena.Ptr(mirror.guest));
        std::byte* const synced = mirror.synced.data();
        bool changed_java = false;
        const auto meet = [&]<typename Unit>(std::size_t at, Unit) {
            Unit ours;
            Unit java;
            Unit last;
            std::memcpy(&ours, guest + at, sizeof(Unit));
            std::memcpy(&java, mirror.host + at, sizeof(Unit));
            std::memcpy(&last, synced + at, sizeof(Unit));
            if (sizeof(Unit) > 1 && ours != java && ours != last && java != last) {
                return false;  // both wrote here: byte by byte
            }
            if (ours != java && ours == last) {
                std::memcpy(guest + at, &java, sizeof(Unit));
                ours = java;
            } else if (ours != java) {
                std::memcpy(mirror.host + at, &ours, sizeof(Unit));
                changed_java = true;
            }
            std::memcpy(synced + at, &ours, sizeof(Unit));
            return true;
        };
        for (std::size_t block = 0; block < mirror.capacity; block += kBlock) {
            const std::size_t end = std::min<std::size_t>(block + kBlock, mirror.capacity);
            if (std::memcmp(guest + block, mirror.host + block, end - block) == 0) {
                continue;
            }
            for (std::size_t at = block; at < end;) {
                if (end - at >= 8 && meet(at, std::uint64_t{})) {
                    at += 8;
                    continue;
                }
                for (const std::size_t stop = std::min(at + 8, end); at < stop; ++at) {
                    meet(at, std::uint8_t{});
                }
            }
        }
        return changed_java;
    }

    // Caller holds mirrors_mutex.
    void DropMirror(JNIEnv* env, DirectMirror& mirror) {
        container.Heap().Release(mirror.guest);
        for (const jweak buffer : mirror.buffers) {
            env->DeleteWeakGlobalRef(buffer);
        }
        mirror = DirectMirror{};
    }

    static bool Overlap(const DirectMirror& mirror, const std::byte* host, std::uint64_t size) {
        return mirror.host < host + size && host < mirror.host + mirror.capacity;
    }

    // A local reference to a buffer of the mirror's memory, null when all were
    // collected. Caller holds mirrors_mutex.
    static jobject AliveBuffer(JNIEnv* env, const DirectMirror& mirror) {
        for (const jweak buffer : mirror.buffers) {
            if (jobject alive = env->NewLocalRef(buffer); alive != nullptr) {
                return alive;
            }
        }
        return nullptr;
    }

    // The mirror lives as long as `buffer` does, too. Caller holds mirrors_mutex.
    static void KeepWithBuffer(JNIEnv* env, DirectMirror& mirror, jobject buffer) {
        bool known = false;
        std::erase_if(mirror.buffers, [&](jweak other) {
            if (env->IsSameObject(other, nullptr)) {
                env->DeleteWeakGlobalRef(other);
                return true;
            }
            known = known || env->IsSameObject(other, buffer);
            return false;
        });
        if (!known) {
            mirror.buffers.push_back(env->NewWeakGlobalRef(buffer));
        }
    }

    // JNI counts a direct buffer's capacity in elements, not bytes: an IntBuffer
    // of 4096 names a 16 KiB region. A guest native that receives one writes
    // four bytes per element, so a mirror sized by the capacity alone would be
    // overrun. The class name is the only place the element width is visible.
    std::uint64_t DirectBufferBytes(JNIEnv* env, jobject buffer, jlong capacity) {
        const std::uint64_t elements = static_cast<std::uint64_t>(capacity);
        jclass type = env->GetObjectClass(buffer);
        if (type == nullptr) {
            return elements;
        }
        const std::string name = ClassDescriptor(env, type);
        env->DeleteLocalRef(type);
        std::uint64_t width = 1;
        if (name.find("Buffer") != std::string::npos) {
            if (name.find("ShortBuffer") != std::string::npos ||
                name.find("CharBuffer") != std::string::npos) {
                width = 2;
            } else if (name.find("IntBuffer") != std::string::npos ||
                       name.find("FloatBuffer") != std::string::npos) {
                width = 4;
            } else if (name.find("LongBuffer") != std::string::npos ||
                       name.find("DoubleBuffer") != std::string::npos) {
                width = 8;
            }
        }
        return elements * width;
    }

    // Carries what the guest and Java wrote into mirrored buffers to the other
    // side. Called where control passes between the two: at both ends of a
    // native method, and around an env call that can run Java code (`to_java`:
    // Java is next). Without it the guest's writes would stay in the arena copy
    // and Java's in its own memory. Memory Java does not own is only written,
    // once after each refresh.
    //
    // Each buffer is held by a local reference while its bytes are written, so
    // the collector cannot free it under the copy; a buffer already collected
    // loses its mirror instead of being written. A pending exception is set
    // aside meanwhile: NewLocalRef is not one of the calls JNI allows with one.
    void SyncDirectBuffers(bool to_java) {
        t_last_pass = 0;
        if (mirror_count.load(std::memory_order_acquire) == 0) {
            return;
        }
        JNIEnv* env = HostEnv();
        if (env == nullptr) {
            return;
        }
        jthrowable pending = env->ExceptionOccurred();
        if (pending != nullptr) {
            env->ExceptionClear();
        }
        {
            const std::lock_guard lock(mirrors_mutex);
            std::size_t keep = 0;
            for (std::size_t i = 0; i < mirrors.size(); ++i) {
                DirectMirror& mirror = mirrors[i];
                jobject alive = AliveBuffer(env, mirror);
                if (alive == nullptr) {
                    DropMirror(env, mirror);
                    continue;
                }
                if (!mirror.external) {
                    if (SyncMirror(mirror)) {
                        // The copies of a slice and its whole meet here, too.
                        for (std::size_t j = 0; j < keep; ++j) {
                            if (!mirrors[j].external && Overlap(mirrors[j], mirror.host, mirror.capacity)) {
                                SyncMirror(mirrors[j]);
                            }
                        }
                    }
                } else if (to_java && mirror.unsynced) {
                    std::memcpy(mirror.host, arena.Ptr(mirror.guest), mirror.capacity);
                    mirror.unsynced = false;
                }
                env->DeleteLocalRef(alive);
                if (keep != i) {
                    mirrors[keep] = std::move(mirror);
                }
                ++keep;
            }
            mirrors.resize(keep);
            mirror_count.store(keep, std::memory_order_release);
            t_last_pass = ++passes;
        }
        if (pending != nullptr) {
            env->Throw(pending);
            env->DeleteLocalRef(pending);
        }
    }

    bool Prepare(std::string* error) {
        jni_calls.assign(kJniTableSize, nullptr);
        vm_calls.assign(8, nullptr);

        const std::uint32_t env_table = BuildTable(kJniEnvBase, kJniTableSize);
        if (env_table == 0) {
            *error = "cannot build the guest JNIEnv table";
            return false;
        }
        env_pointer = imports.AllocateData(4);
        *reinterpret_cast<std::uint32_t*>(arena.Ptr(env_pointer)) = env_table;

        const std::uint32_t vm_table = BuildTable(kJniVmBase, vm_calls.size());
        if (vm_table == 0) {
            *error = "cannot build the guest JavaVM table";
            return false;
        }
        vm_pointer = imports.AllocateData(4);
        *reinterpret_cast<std::uint32_t*>(arena.Ptr(vm_pointer)) = vm_table;

        if (!MapTrampolines(error)) {
            return false;
        }

        InstallFunctions();
        return true;
    }

    // One memfd mapped twice: trampolines are written through a writable view
    // and run from a read-only executable one, the way ART keeps its JIT
    // cache. A guest thread that registers natives (a late JNI_OnLoad, an
    // SDK's RegisterNatives) then never changes the protection of code another
    // thread may be running: with one mapping flipped writable for the write,
    // Stack Ball's render thread faulted on the first instruction of its
    // nativeRender trampoline while ByteDance's npth registered its natives.
    // A process that cannot map the memfd executable keeps the one private
    // mapping and its sealing (UnsealTrampolines), as before.
    bool MapTrampolines(std::string* error) {
        const std::size_t size = kTrampolineStride * kTrampolineCount;
        const int fd = static_cast<int>(::syscall(__NR_memfd_create, "armbat-jni-trampolines", MFD_CLOEXEC));
        if (fd >= 0) {
            void* write_view = MAP_FAILED;
            void* exec_view = MAP_FAILED;
            if (ftruncate(fd, static_cast<off_t>(size)) == 0) {
                write_view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                exec_view = mmap(nullptr, size, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
            }
            close(fd);
            if (write_view != MAP_FAILED && exec_view != MAP_FAILED) {
                trampolines = static_cast<std::uint8_t*>(exec_view);
                trampoline_writes = static_cast<std::uint8_t*>(write_view);
                ARMBAT_LOG_INFO("Armbat", "jni: trampolines at %p, written at %p (%zu x %zu bytes)",
                                exec_view, write_view, static_cast<std::size_t>(kTrampolineCount),
                                static_cast<std::size_t>(kTrampolineStride));
                return true;
            }
            if (write_view != MAP_FAILED) {
                munmap(write_view, size);
            }
            if (exec_view != MAP_FAILED) {
                munmap(exec_view, size);
            }
        }
        ARMBAT_LOG_WARN("Armbat", "jni: trampoline memfd cannot be mapped twice (errno %d); sealing one mapping",
                        errno);
        void* code = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (code == MAP_FAILED) {
            *error = "cannot reserve trampolines";
            return false;
        }
        trampolines = static_cast<std::uint8_t*>(code);
        trampoline_writes = trampolines;
        ARMBAT_LOG_INFO("Armbat", "jni: trampolines at %p (%zu x %zu bytes)", code,
                        static_cast<std::size_t>(kTrampolineCount),
                        static_cast<std::size_t>(kTrampolineStride));
        return true;
    }

    // ---- host side of the guest environment --------------------------------

    void InstallFunctions() {
        const auto add = [this](std::size_t index, std::function<void(HleCall&)> function) {
            if (index < jni_calls.size()) {
                jni_calls[index] = std::move(function);
            }
        };
        const auto add_vm = [this](std::size_t index, std::function<void(HleCall&)> function) {
            if (index < vm_calls.size()) {
                vm_calls[index] = std::move(function);
            }
        };

        add(JNI_IDX(GetVersion), [](HleCall& call) { call.Return(JNI_VERSION_1_6); });

        add(JNI_IDX(FindClass), [this](HleCall& call) {
            const std::string name = ArgString(call, call.Arg(1));
            // Inside a library's entry the loader the library is loaded for comes first.
            jclass type = g_entry_loader != nullptr ? GuestClass(name, g_entry_loader) : nullptr;
            if (type == nullptr) {
                type = GuestClass(name, loader);
            }
            // Not on the archive's loader: ART's own lookup, which inside a JNI_OnLoad uses the loading
            // library's class loader (a library a DexClassLoader loads registers on that loader's classes).
            if (type == nullptr && HostEnv() != nullptr) {
                type = HostEnv()->FindClass(name.c_str());
                if (HostEnv()->ExceptionCheck()) {
                    HostEnv()->ExceptionClear();
                    type = nullptr;
                }
            }
            if (type == nullptr) {
                ARMBAT_LOG_INFO("Armbat", "jni: no class %s", name.c_str());
            }
            call.Return(Handle(HostEnv(), type));
        });

        add(JNI_IDX(GetObjectClass), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            jobject object = Resolve(call.Arg(1));
            if (object == nullptr) {
                call.Return(0);
                return;
            }
            call.Return(Handle(env, env->GetObjectClass(object)));
        });

        add(JNI_IDX(GetSuperclass), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            if (type == nullptr) {
                call.Return(0);
                return;
            }
            call.Return(Handle(env, env->GetSuperclass(type)));
        });

        add(JNI_IDX(IsAssignableFrom), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass from = static_cast<jclass>(Resolve(call.Arg(1)));
            const jclass to = static_cast<jclass>(Resolve(call.Arg(2)));
            if (from == nullptr || to == nullptr) {
                MissingClass("IsAssignableFrom", std::string(), std::string());
                call.Return(0);
                return;
            }
            call.Return(env->IsAssignableFrom(from, to) ? 1 : 0);
        });

        add(JNI_IDX(IsInstanceOf), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(2)));
            if (type == nullptr) {
                MissingClass("IsInstanceOf", std::string(), std::string());
                call.Return(0);
                return;
            }
            call.Return(env->IsInstanceOf(Resolve(call.Arg(1)), type) ? 1 : 0);
        });

        add(JNI_IDX(IsSameObject), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            call.Return(env->IsSameObject(Resolve(call.Arg(1)), Resolve(call.Arg(2))) ? 1 : 0);
        });

        add(JNI_IDX(NewGlobalRef), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            jobject object = Resolve(call.Arg(1));
            if (object == nullptr) {
                call.Return(0);
                return;
            }
            // The guest owns this one until DeleteGlobalRef, so it must not be
            // collected with the locals of the call that created it.
            jobject global = env->NewGlobalRef(object);
            if (global == nullptr) {
                call.Return(0);
                return;
            }
            const std::lock_guard lock(refs_mutex);
            const std::uint32_t handle = InsertRef(global, true);
            ref_ids.emplace(global, handle);
            call.Return(handle);
        });
        add(JNI_IDX(NewWeakGlobalRef), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            jobject object = Resolve(call.Arg(1));
            if (object == nullptr) {
                call.Return(0);
                return;
            }
            jweak weak = env->NewWeakGlobalRef(object);
            if (weak == nullptr) {
                call.Return(0);
                return;
            }
            // Guest owned like a global, and kept out of ref_ids: a lookup
            // there hands the handle out as a strong reference.
            const std::lock_guard lock(refs_mutex);
            const std::uint32_t handle = InsertRef(weak, true);
            refs[handle - 1].weak = true;
            call.Return(handle);
        });
        add(JNI_IDX(DeleteWeakGlobalRef), [this](HleCall& call) {
            MarkDeleted(call.Arg(1), true);
        });
        add(JNI_IDX(GetObjectRefType), [this](HleCall& call) {
            const std::uint32_t handle = call.Arg(1);
            const std::lock_guard lock(refs_mutex);
            if (handle == 0 || handle > refs.size() || refs[handle - 1].object == nullptr ||
                refs[handle - 1].deleted) {
                call.Return(JNIInvalidRefType);
                return;
            }
            const Ref& entry = refs[handle - 1];
            call.Return(entry.weak          ? JNIWeakGlobalRefType
                        : entry.guest_owned ? JNIGlobalRefType
                                            : JNILocalRefType);
        });
        add(JNI_IDX(NewLocalRef), [this](HleCall& call) {
            // ART answers a reference of its own, which the guest deletes on
            // its own. Gecko's LocalRef copies through NewLocalRef and then
            // deletes the source; one shared handle died with the source.
            JNIEnv* env = HostEnv();
            jobject object = Resolve(call.Arg(1));
            if (object == nullptr) {
                call.Return(0);
                return;
            }
            call.Return(Handle(env, env->NewLocalRef(object)));
        });
        add(JNI_IDX(DeleteGlobalRef), [this](HleCall& call) {
            MarkDeleted(call.Arg(1), true);
        });
        add(JNI_IDX(DeleteLocalRef), [this](HleCall& call) {
            MarkDeleted(call.Arg(1), false);
        });
        add(JNI_IDX(EnsureLocalCapacity), [](HleCall& call) { call.Return(0); });
        add(JNI_IDX(PushLocalFrame), [](HleCall& call) {
            // A frame of the guest's own: everything it creates until the pop is
            // released there, the way ART releases it. Without it a routine that
            // counts on the frame -- native input code builds a couple of arrays
            // per event and relies on exactly this -- leaves every reference
            // behind until the global table overflows.
            g_local_frames.emplace_back();
            call.Return(static_cast<std::uint32_t>(JNI_OK));
        });
        add(JNI_IDX(PopLocalFrame), [this](HleCall& call) {
            // PopLocalFrame returns the object it was asked to keep, and that one
            // must outlive the frame it came from: it is handed back in the frame
            // below, which is where a device puts it too.
            if (g_local_frames.empty()) {
                call.Return(call.Arg(1));
                return;
            }
            // The kept handle is usually one of the frame's own, and releasing
            // the frame deletes the global reference behind it. ART's local
            // reference holds the object across that release; the dead global
            // itself went into NewGlobalRef, which CheckJNI aborts on (Hungry
            // Shark's UbiServices bridge, in injectActivity).
            JNIEnv* env = HostEnv();
            jobject resolved = Resolve(call.Arg(1));
            jobject kept = resolved != nullptr ? env->NewLocalRef(resolved) : nullptr;
            ReleaseLocalFrame(g_local_frames.size() - 1);
            // Handle() drops the local reference once its own global is made.
            call.Return(kept == nullptr ? 0u : Handle(env, kept));
        });

        add(JNI_IDX(NewStringUTF), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            if (call.Arg(1) == 0) {
                call.Return(0);  // as ART answers it
                return;
            }
            call.Return(Handle(env, env->NewStringUTF(ArgString(call, call.Arg(1)).c_str())));
        });

        add(JNI_IDX(GetStringUTFLength), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            call.Return(static_cast<std::uint32_t>(env->GetStringUTFLength(
                static_cast<jstring>(Resolve(call.Arg(1))))));
        });

        add(JNI_IDX(GetStringLength), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            call.Return(
                static_cast<std::uint32_t>(env->GetStringLength(static_cast<jstring>(Resolve(call.Arg(1))))));
        });

        add(JNI_IDX(GetStringUTFChars), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const std::uint32_t handle = call.Arg(1);
            const jstring text = static_cast<jstring>(Resolve(handle));
            if (text == nullptr) {
                // The guest asked for the characters of a null string. JNI marks
                // that as undefined, and on a device it takes the thread down:
                // here it did exactly that, in the middle of a level load. Mono
                // kept the dead thread in its list, the next collection stopped
                // the world for a thread that could never answer, and the whole
                // guest parked in futex with nothing left to restart it.
                //
                // A pointer is only null on failure, so the empty string is the
                // honest answer to a caller that lost its reference: the copy it
                // makes is empty, and it stays alive to finish its work.
                ARMBAT_LOG_WARN("Armbat",
                                    "jni: GetStringUTFChars on a null string (handle=%u, at 0x%08x)",
                                    handle, current_env_lr);
                const std::uint32_t empty = imports.AllocateData(1);
                if (empty != 0) {
                    *reinterpret_cast<char*>(arena.Ptr(empty)) = '\0';
                }
                call.Return(empty);
                return;
            }
            const char* chars = env->GetStringUTFChars(text, nullptr);
            if (chars == nullptr) {
                call.Return(0);
                return;
            }
            const std::size_t length = std::strlen(chars) + 1;
            const std::uint32_t cell = imports.AllocateData(static_cast<std::uint32_t>(length));
            // Every string the guest reads is this call, so the line is capped
            // rather than printed per call.
            if (LogAllowed("jni-string", 40)) {
                ARMBAT_LOG_INFO("Armbat",
                                    "jni: GetStringUTFChars \"%s\" len=%zu -> 0x%08x", chars,
                                    length, cell);
            }
            if (cell == 0) {
                ARMBAT_LOG_ERROR("Armbat",
                                    "jni: no room for a %zu byte string", length);
            } else {
                std::memcpy(arena.Ptr(cell), chars, length);
                if (call.Arg(2) != 0) {
                    const std::uint8_t is_copy = 1;
                    call.CopyOut(call.Arg(2), &is_copy, 1);
                }
            }
            env->ReleaseStringUTFChars(static_cast<jstring>(Resolve(call.Arg(1))), chars);
            call.Return(cell);
        });
        add(JNI_IDX(ReleaseStringUTFChars), [this](HleCall& call) {
            if (LogAllowed("jni-release-string", 8)) {
                ARMBAT_LOG_INFO("Armbat",
                                    "jni: ReleaseStringUTFChars 0x%08x", call.Arg(2));
            }
            // The pointer GetStringUTFChars handed out is a block of the HLE
            // data area; not returning it leaks the area one string at a time.
            imports.ReleaseData(call.Arg(2));
        });

        // UTF-16 strings work like the UTF-8 ones: the guest gets a block of the
        // data area, NUL terminated, and gives it back.
        add(JNI_IDX(NewString), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jsize length = static_cast<jsize>(call.Arg(2));
            const std::uint64_t bytes = static_cast<std::uint64_t>(length) * sizeof(jchar);
            if (length < 0 || (length > 0 && !arena.IsMapped(call.Arg(1), bytes))) {
                call.Return(0);
                return;
            }
            call.Return(Handle(env, env->NewString(
                                       reinterpret_cast<const jchar*>(arena.Ptr(call.Arg(1))),
                                       length)));
        });
        // GetStringCritical is GetStringChars without the right to call JNI in
        // between; a copy honours both, and ART hands out a copy for a
        // compressed string too, so the guest is told *isCopy = JNI_TRUE.
        const auto get_string_chars = [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jstring text = static_cast<jstring>(Resolve(call.Arg(1)));
            if (text == nullptr) {
                call.Return(0);
                return;
            }
            const jsize length = env->GetStringLength(text);
            const std::uint32_t block =
                imports.AllocateData(static_cast<std::uint32_t>((length + 1) * sizeof(jchar)));
            if (block == 0) {
                call.Return(0);
                return;
            }
            auto* chars = reinterpret_cast<jchar*>(arena.Ptr(block));
            if (length > 0) {
                env->GetStringRegion(text, 0, length, chars);
            }
            chars[length] = 0;
            if (call.Arg(2) != 0) {
                const std::uint8_t is_copy = 1;
                call.CopyOut(call.Arg(2), &is_copy, 1);
            }
            call.Return(block);
        };
        const auto release_string_chars = [this](HleCall& call) {
            imports.ReleaseData(call.Arg(2));
        };
        add(JNI_IDX(GetStringChars), get_string_chars);
        add(JNI_IDX(ReleaseStringChars), release_string_chars);
        add(JNI_IDX(GetStringCritical), get_string_chars);
        add(JNI_IDX(ReleaseStringCritical), release_string_chars);
        // ART does not define classes from bytes either: it logs and answers
        // null without an exception (jni_internal.cc DefineClass).
        add(JNI_IDX(DefineClass), [](HleCall& call) {
            ARMBAT_LOG_WARN("Armbat", "jni: JNI DefineClass is not supported");
            call.Return(0);
        });
        add(JNI_IDX(GetStringRegion), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jstring text = static_cast<jstring>(Resolve(call.Arg(1)));
            const jsize start = static_cast<jsize>(call.Arg(2));
            const jsize length = static_cast<jsize>(call.Arg(3));
            const std::uint64_t bytes = static_cast<std::uint64_t>(length) * sizeof(jchar);
            if (text == nullptr || start < 0 || length < 0 ||
                (length > 0 && !arena.IsMapped(call.Arg(4), bytes))) {
                return;
            }
            env->GetStringRegion(text, start, length,
                                 reinterpret_cast<jchar*>(arena.Ptr(call.Arg(4))));
        });
        add(JNI_IDX(GetStringUTFRegion), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jstring text = static_cast<jstring>(Resolve(call.Arg(1)));
            const jsize start = static_cast<jsize>(call.Arg(2));
            const jsize length = static_cast<jsize>(call.Arg(3));
            if (text == nullptr || start < 0 || length < 0 ||
                (length > 0 && !arena.IsMapped(call.Arg(4), static_cast<std::uint64_t>(length)))) {
                return;
            }
            env->GetStringUTFRegion(text, start, length,
                                    reinterpret_cast<char*>(arena.Ptr(call.Arg(4))));
        });

        add(JNI_IDX(FromReflectedMethod), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            jobject reflected = static_cast<jobject>(Resolve(call.Arg(1)));
            if (reflected == nullptr) {
                call.Return(0);
                return;
            }
            const jmethodID method = env->FromReflectedMethod(reflected);
            if (method == nullptr) {
                env->ExceptionClear();
                call.Return(0);
                return;
            }
            std::string name, signature;
            bool is_static = false;
            if (!DescribeMethod(env, reflected, &name, &signature, &is_static)) {
                call.Return(0);
                return;
            }
            call.Return(AddMethod(env, method, name, signature, is_static));
        });

        add(JNI_IDX(ToReflectedMethod), [this](HleCall& call) {
            // Unity's proxy bridge turns a method id back into a java.lang.reflect
            // Method and invokes the target through it; without this it gets null
            // and its proxy answer is null too.
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            const std::uint32_t method_id = call.Arg(2);
            if (type == nullptr || method_id == 0 || method_id > method_refs.size()) {
                call.Return(0);
                return;
            }
            const MethodRef& ref = method_refs[method_id - 1];
            if (ref.method == nullptr) {
                call.Return(0);
                return;
            }
            jobject reflected =
                env->ToReflectedMethod(type, ref.method, ref.is_static ? JNI_TRUE : JNI_FALSE);
            if (reflected == nullptr) {
                env->ExceptionClear();
                call.Return(0);
                return;
            }
            call.Return(Handle(env, reflected));
        });

        add(JNI_IDX(FromReflectedField), [this](HleCall& call) {
            // Unity's managed AndroidJavaObject finds a field through
            // java.lang.reflect (the signature it would pass is the generic
            // object one) and converts the Field here. Answering null leaves
            // every managed read with a zero field id, whose value is null,
            // so the wrapper's constructor throws instead of returning data.
            JNIEnv* env = HostEnv();
            jobject reflected = static_cast<jobject>(Resolve(call.Arg(1)));
            if (reflected == nullptr) {
                call.Return(0);
                return;
            }
            const jfieldID field = env->FromReflectedField(reflected);
            if (field == nullptr) {
                env->ExceptionClear();
                call.Return(0);
                return;
            }
            std::string name, signature;
            bool is_static = false;
            if (!DescribeField(env, reflected, &name, &signature, &is_static)) {
                call.Return(0);
                return;
            }
            call.Return(AddField(field, signature, is_static));
        });

        add(JNI_IDX(ToReflectedField), [this](HleCall& call) {
            // The mirror of FromReflectedField: a field id from this table back
            // as the java.lang.reflect.Field object.
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            const std::uint32_t field_id = call.Arg(2);
            if (type == nullptr || field_id == 0 || field_id > field_refs.size()) {
                call.Return(0);
                return;
            }
            const FieldRef& ref = field_refs[field_id - 1];
            if (ref.field == nullptr) {
                call.Return(0);
                return;
            }
            jobject reflected =
                env->ToReflectedField(type, ref.field, ref.is_static ? JNI_TRUE : JNI_FALSE);
            if (reflected == nullptr) {
                env->ExceptionClear();
                call.Return(0);
                return;
            }
            call.Return(Handle(env, reflected));
        });

        add(JNI_IDX(GetMethodID), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            if (type == nullptr) {
                call.Return(0);
                return;
            }
            const std::string name = ArgString(call, call.Arg(2));
            const std::string signature = ArgString(call, call.Arg(3));
            jmethodID method = env->GetMethodID(type, name.c_str(), signature.c_str());
            if (method == nullptr) {
                env->ExceptionClear();
                method = TrustedLookup<jmethodID>(env, type, "GetMethodID", name, signature, [&](JNIEnv* trusted) {
                    return trusted->GetMethodID(type, name.c_str(), signature.c_str());
                });
                if (method == nullptr) {
                    call.Return(0);
                    return;
                }
            }
            call.Return(AddMethod(env, method, name, signature, false));
        });

        add(JNI_IDX(GetStaticMethodID), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            if (type == nullptr) {
                call.Return(0);
                return;
            }
            const std::string name = ArgString(call, call.Arg(2));
            const std::string signature = ArgString(call, call.Arg(3));
            jmethodID method = env->GetStaticMethodID(type, name.c_str(), signature.c_str());
            if (method == nullptr) {
                env->ExceptionClear();
                method = TrustedLookup<jmethodID>(env, type, "GetStaticMethodID", name, signature, [&](JNIEnv* trusted) {
                    return trusted->GetStaticMethodID(type, name.c_str(), signature.c_str());
                });
                if (method == nullptr) {
                    call.Return(0);
                    return;
                }
            }
            // The one static method whose answer is a host address the guest
            // cannot use as it is (GuestBasePointer).
            if (name == "getBasePointer" && signature == "(Ljava/nio/Buffer;)J" &&
                ClassDescriptor(env, type).find("java/nio/NIOAccess") != std::string::npos) {
                nio_base_pointer.store(method, std::memory_order_release);
            }
            call.Return(AddMethod(env, method, name, signature, true));
        });

        add(JNI_IDX(GetFieldID), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            const std::string name = ArgString(call, call.Arg(2));
            const std::string signature = ArgString(call, call.Arg(3));
            if (type == nullptr) {
                MissingClass("GetFieldID", name, signature);
                call.Return(0);
                return;
            }
            jfieldID field = env->GetFieldID(type, name.c_str(), signature.c_str());
            if (field == nullptr) {
                env->ExceptionClear();
                field = TrustedLookup<jfieldID>(env, type, "GetFieldID", name, signature, [&](JNIEnv* trusted) {
                    return trusted->GetFieldID(type, name.c_str(), signature.c_str());
                });
                if (field == nullptr) {
                    call.Return(0);
                    return;
                }
            }
            call.Return(AddField(field, signature, false));
        });

        add(JNI_IDX(GetStaticFieldID), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            const std::string name = ArgString(call, call.Arg(2));
            const std::string signature = ArgString(call, call.Arg(3));
            if (type == nullptr) {
                MissingClass("GetStaticFieldID", name, signature);
                call.Return(0);
                return;
            }
            jfieldID field = env->GetStaticFieldID(type, name.c_str(), signature.c_str());
            if (field == nullptr) {
                env->ExceptionClear();
                field = TrustedLookup<jfieldID>(env, type, "GetStaticFieldID", name, signature, [&](JNIEnv* trusted) {
                    return trusted->GetStaticFieldID(type, name.c_str(), signature.c_str());
                });
                if (field == nullptr) {
                    call.Return(0);
                    return;
                }
            }
            call.Return(AddField(field, signature, true));
        });

        add(JNI_IDX(ExceptionCheck), [](HleCall& call) {
            call.Return(HostEnv()->ExceptionCheck() ? 1 : 0);
        });
        add(JNI_IDX(ExceptionOccurred), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            // The one reference that exists while an exception is pending is the
            // exception itself, so Handle() cannot make it the usual way: it
            // refuses a pending state on purpose (CheckJNI aborts when a global
            // reference is created with an exception thrown). Taking the
            // exception out, referencing it, and putting it back gives the guest
            // the reference it asked for and leaves the thread exactly as the
            // device would: still throwing.
            jobject thrown = env->ExceptionOccurred();
            env->ExceptionClear();
            // The reference is thrown again below, so it is not ours to delete
            // here; the explicit delete at the end owns it.
            const std::uint32_t handle = Handle(env, thrown, 0, false);
            if (thrown != nullptr) {
                env->Throw(static_cast<jthrowable>(thrown));
                env->DeleteLocalRef(thrown);
            }
            call.Return(handle);
        });
        add(JNI_IDX(ExceptionDescribe), [](HleCall&) { HostEnv()->ExceptionDescribe(); });
        add(JNI_IDX(ExceptionClear), [](HleCall&) { HostEnv()->ExceptionClear(); });
        // ART logs the message and aborts the process; so does the container,
        // after the message is on disk: it is the guest's only explanation.
        add(JNI_IDX(FatalError), [](HleCall& call) {
            const std::string message = ArgString(call, call.Arg(1));
            ARMBAT_LOG_ERROR("Armbat", "jni: FatalError called by the guest at 0x%08x: %s",
                             current_env_lr, message.c_str());
            LogFlush();
            HostEnv()->FatalError(message.c_str());
        });
        add(JNI_IDX(Throw), [this](HleCall& call) {
            jobject exception = Resolve(call.Arg(1));
            if (exception == nullptr) {
                // "Throw nothing" is not a throw. ART treats a null throwable as
                // a fatal JNI misuse and aborts the process, which for a
                // container means the whole app dies with the guest's mistake.
                ARMBAT_LOG_WARN("Armbat",
                                    "jni: Throw of a null throwable ignored at 0x%08x",
                                    current_env_lr);
                call.Return(0);
                return;
            }
            call.Return(static_cast<std::uint32_t>(
                HostEnv()->Throw(static_cast<jthrowable>(exception))));
        });
        add(JNI_IDX(ThrowNew), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            if (type == nullptr) {
                ARMBAT_LOG_WARN("Armbat",
                                    "jni: ThrowNew of a null class ignored at 0x%08x",
                                    current_env_lr);
                call.Return(0);
                return;
            }
            call.Return(static_cast<std::uint32_t>(
                env->ThrowNew(type, ArgString(call, call.Arg(2)).c_str())));
        });

        add(JNI_IDX(GetJavaVM), [this](HleCall& call) {
            const std::uint32_t value = vm_pointer;
            call.CopyOut(call.Arg(1), &value, sizeof(value));
            call.Return(0);
        });

        add(JNI_IDX(MonitorEnter), [this](HleCall& call) {
            call.Return(static_cast<std::uint32_t>(HostEnv()->MonitorEnter(Resolve(call.Arg(1)))));
        });
        add(JNI_IDX(MonitorExit), [this](HleCall& call) {
            call.Return(static_cast<std::uint32_t>(HostEnv()->MonitorExit(Resolve(call.Arg(1)))));
        });

        add(JNI_IDX(GetArrayLength), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            call.Return(static_cast<std::uint32_t>(
                env->GetArrayLength(static_cast<jarray>(Resolve(call.Arg(1))))));
        });

        AddArrayType<jboolean>(add, JNI_IDX(GetBooleanArrayElements),
                               JNI_IDX(ReleaseBooleanArrayElements),
                               JNI_IDX(GetBooleanArrayRegion), JNI_IDX(SetBooleanArrayRegion),
                               JNI_IDX(NewBooleanArray));
        AddArrayType<jbyte>(add, JNI_IDX(GetByteArrayElements), JNI_IDX(ReleaseByteArrayElements),
                            JNI_IDX(GetByteArrayRegion), JNI_IDX(SetByteArrayRegion),
                            JNI_IDX(NewByteArray));
        AddArrayType<jchar>(add, JNI_IDX(GetCharArrayElements), JNI_IDX(ReleaseCharArrayElements),
                            JNI_IDX(GetCharArrayRegion), JNI_IDX(SetCharArrayRegion),
                            JNI_IDX(NewCharArray));
        AddArrayType<jshort>(add, JNI_IDX(GetShortArrayElements), JNI_IDX(ReleaseShortArrayElements),
                             JNI_IDX(GetShortArrayRegion), JNI_IDX(SetShortArrayRegion),
                             JNI_IDX(NewShortArray));
        AddArrayType<jint>(add, JNI_IDX(GetIntArrayElements), JNI_IDX(ReleaseIntArrayElements),
                           JNI_IDX(GetIntArrayRegion), JNI_IDX(SetIntArrayRegion),
                           JNI_IDX(NewIntArray));
        AddArrayType<jlong>(add, JNI_IDX(GetLongArrayElements), JNI_IDX(ReleaseLongArrayElements),
                            JNI_IDX(GetLongArrayRegion), JNI_IDX(SetLongArrayRegion),
                            JNI_IDX(NewLongArray));
        AddArrayType<jfloat>(add, JNI_IDX(GetFloatArrayElements), JNI_IDX(ReleaseFloatArrayElements),
                             JNI_IDX(GetFloatArrayRegion), JNI_IDX(SetFloatArrayRegion),
                             JNI_IDX(NewFloatArray));
        AddArrayType<jdouble>(add, JNI_IDX(GetDoubleArrayElements),
                              JNI_IDX(ReleaseDoubleArrayElements), JNI_IDX(GetDoubleArrayRegion),
                              JNI_IDX(SetDoubleArrayRegion), JNI_IDX(NewDoubleArray));

        // GetPrimitiveArrayCritical is the path native code takes for per-frame
        // data: Unity copies the pointer-id and coordinate arrays through it on
        // every touch, and writing into the null it was answered with is a
        // fault. A guest block cannot alias a host array, so this is the
        // copying form, which the specification allows as long as isCopy says
        // so; the block goes back into the array on release.
        add(JNI_IDX(GetPrimitiveArrayCritical), [this](HleCall& call) {
            switch (ArrayKindOf(HostEnv(), Resolve(call.Arg(1)))) {
                case ArrayKind::kBoolean: ArrayElements<jboolean>(call); return;
                case ArrayKind::kByte: ArrayElements<jbyte>(call); return;
                case ArrayKind::kChar: ArrayElements<jchar>(call); return;
                case ArrayKind::kShort: ArrayElements<jshort>(call); return;
                case ArrayKind::kInt: ArrayElements<jint>(call); return;
                case ArrayKind::kLong: ArrayElements<jlong>(call); return;
                case ArrayKind::kFloat: ArrayElements<jfloat>(call); return;
                case ArrayKind::kDouble: ArrayElements<jdouble>(call); return;
                case ArrayKind::kNone: call.Return(0); return;
            }
            call.Return(0);
        });
        add(JNI_IDX(ReleasePrimitiveArrayCritical), [this](HleCall& call) {
            switch (ArrayKindOf(HostEnv(), Resolve(call.Arg(1)))) {
                case ArrayKind::kBoolean: ReleaseArrayElements<jboolean>(call); return;
                case ArrayKind::kByte: ReleaseArrayElements<jbyte>(call); return;
                case ArrayKind::kChar: ReleaseArrayElements<jchar>(call); return;
                case ArrayKind::kShort: ReleaseArrayElements<jshort>(call); return;
                case ArrayKind::kInt: ReleaseArrayElements<jint>(call); return;
                case ArrayKind::kLong: ReleaseArrayElements<jlong>(call); return;
                case ArrayKind::kFloat: ReleaseArrayElements<jfloat>(call); return;
                case ArrayKind::kDouble: ReleaseArrayElements<jdouble>(call); return;
                case ArrayKind::kNone: return;
            }
        });

        add(JNI_IDX(NewObjectArray), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jsize length = static_cast<jsize>(call.Arg(1));
            const std::size_t bytes =
                length > 0 ? static_cast<std::size_t>(length) * sizeof(void*) + 16 : 0;
            const jclass element = static_cast<jclass>(Resolve(call.Arg(2)));
            if (element == nullptr) {
                MissingClass("NewObjectArray", std::string(), std::string());
                call.Return(0);
                return;
            }
            const jobject array = env->NewObjectArray(length, element, Resolve(call.Arg(3)));
            call.Return(Handle(env, array, bytes));
        });

        add(JNI_IDX(AllocObject), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            if (type == nullptr) {
                call.Return(0);
                return;
            }
            call.Return(Handle(env, env->AllocObject(type)));
        });

        // Direct buffers are the guest's own memory seen through a Java object,
        // so the address handed to the guest is its arena offset, not the host
        // pointer the JVM stores.
        // The capacity is a jlong, so it arrives in r2:r3. A native library
        // that claims more than it mapped (old libgdx FreeType sizes a glyph
        // bitmap as rows*width*|pitch|) gets a buffer cut at the end of the
        // mapping: a device would trust the number, and null is an NPE.
        add(JNI_IDX(NewDirectByteBuffer), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const std::uint32_t address = call.Arg(1);
            std::uint64_t capacity = static_cast<std::uint64_t>(call.Arg(2)) |
                                     (static_cast<std::uint64_t>(call.Arg(3)) << 32);
            if (capacity != 0 && !arena.IsMapped(address, capacity)) {
                if (!arena.IsMapped(address)) {
                    ARMBAT_LOG_WARN("Armbat",
                                    "jni: NewDirectByteBuffer at unmapped 0x%08x (capacity %llu)",
                                    address, static_cast<unsigned long long>(capacity));
                    call.Return(0);
                    return;
                }
                const std::uint64_t mapped = arena.MappedEnd(address) - address;
                static std::atomic<int> reported{0};
                if (reported.fetch_add(1, std::memory_order_relaxed) < 4) {
                    ARMBAT_LOG_WARN("Armbat",
                                    "jni: NewDirectByteBuffer 0x%08x capacity %llu runs past "
                                    "the mapping, cut to %llu",
                                    address, static_cast<unsigned long long>(capacity),
                                    static_cast<unsigned long long>(mapped));
                }
                capacity = mapped;
            }
            call.Return(Handle(env, env->NewDirectByteBuffer(arena.Ptr(address),
                                                             static_cast<jlong>(capacity))));
        });
        add(JNI_IDX(GetDirectBufferAddress), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jobject buffer = Resolve(call.Arg(1));
            call.Return(buffer == nullptr ? 0 : DirectBufferAddress(env, buffer));
        });
        add(JNI_IDX(GetDirectBufferCapacity), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            const jobject buffer = Resolve(call.Arg(1));
            const jlong capacity =
                buffer == nullptr ? -1 : env->GetDirectBufferCapacity(buffer);
            call.ReturnPair(static_cast<std::uint32_t>(static_cast<std::uint64_t>(capacity)),
                            static_cast<std::uint32_t>(static_cast<std::uint64_t>(capacity) >> 32));
        });
        add(JNI_IDX(GetObjectArrayElement), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            call.Return(Handle(env, env->GetObjectArrayElement(
                                       static_cast<jobjectArray>(Resolve(call.Arg(1))),
                                       static_cast<jsize>(call.Arg(2)))));
        });
        add(JNI_IDX(SetObjectArrayElement), [this](HleCall& call) {
            JNIEnv* env = HostEnv();
            env->SetObjectArrayElement(static_cast<jobjectArray>(Resolve(call.Arg(1))),
                                       static_cast<jsize>(call.Arg(2)), Resolve(call.Arg(3)));
        });

        add(JNI_IDX(RegisterNatives), [this](HleCall& call) {
            call.Return(RegisterGuestNatives(call));
        });
        add(JNI_IDX(UnregisterNatives), [this](HleCall& call) {
            jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
            if (type == nullptr) {
                call.Return(static_cast<std::uint32_t>(JNI_ERR));
                return;
            }
            const std::lock_guard lock(mutex);
            ForgetBound(HostEnv(), type);
            call.Return(static_cast<std::uint32_t>(HostEnv()->UnregisterNatives(type)));
        });

        add(JNI_IDX(NewObject), [this](HleCall& call) { NewObjectThrough(call, 0); });
        add(JNI_IDX(NewObjectV), [this](HleCall& call) { NewObjectThrough(call, 1); });
        add(JNI_IDX(NewObjectA), [this](HleCall& call) { NewObjectThrough(call, 2); });

        for (int kind = 0; kind < 9; ++kind) {
            add(95 + kind, [this](HleCall& call) { FieldThrough(call, false, false); });
            add(104 + kind, [this](HleCall& call) { FieldThrough(call, false, true); });
            add(145 + kind, [this](HleCall& call) { FieldThrough(call, true, false); });
            add(154 + kind, [this](HleCall& call) { FieldThrough(call, true, true); });
        }

        // Every Call<Type>Method entry point, in the three shapes JNI defines
        // for it: plain, V (va_list) and A (jvalue array).
        constexpr char kResultTypes[10] = {'L', 'Z', 'B', 'C', 'S', 'I', 'J', 'F', 'D', 'V'};
        for (int type = 0; type < 10; ++type) {
            for (int form = 0; form < 3; ++form) {
                const char result = kResultTypes[type];
                add(34 + 3 * type + form, [this, result, form](HleCall& call) {
                    CallThrough(call, result, form, 0);
                });
                add(64 + 3 * type + form, [this, result, form](HleCall& call) {
                    CallThrough(call, result, form, 1);
                });
                add(114 + 3 * type + form, [this, result, form](HleCall& call) {
                    CallThrough(call, result, form, 2);
                });
            }
        }

        add_vm(JNI_VM_IDX(AttachCurrentThread), [this](HleCall& call) {
            const std::uint32_t value = env_pointer;
            call.CopyOut(call.Arg(1), &value, sizeof(value));
            call.Return(0);  // JNI_OK
        });
        add_vm(JNI_VM_IDX(AttachCurrentThreadAsDaemon), [this](HleCall& call) {
            const std::uint32_t value = env_pointer;
            call.CopyOut(call.Arg(1), &value, sizeof(value));
            call.Return(0);
        });
        add_vm(JNI_VM_IDX(DetachCurrentThread), [](HleCall& call) { call.Return(0); });
        add_vm(JNI_VM_IDX(GetEnv), [this](HleCall& call) {
            const std::uint32_t value = env_pointer;
            call.CopyOut(call.Arg(1), &value, sizeof(value));
            call.Return(0);
        });
        add_vm(JNI_VM_IDX(DestroyJavaVM), [](HleCall& call) { call.Return(0); });
    }

    std::uint32_t AddMethod(JNIEnv* env, jmethodID method, const std::string& name,
                            const std::string& signature, bool is_static) {
        // The host method id is not usable from the guest, so the table position
        // is what the guest gets back.
        const std::lock_guard lock(refs_mutex);
        if (const auto found = method_ids.find(method); found != method_ids.end()) {
            return found->second;
        }
        const std::uint32_t id = method_refs.Append([&](MethodRef& ref) {
            ref.method = method;
            ref.name = name;
            ref.signature = signature;
            ref.is_static = is_static;
            ref.is_get_file_data = name == "getFileDataBytes";
            ref.special = SpecialKind(name, signature);
            // A subclass without a show() of its own has the same method.
            for (const Shown& each : shown) {
                if (each.instead != nullptr && each.original == method) {
                    ref.special = MethodRef::Special::kShow;
                    ref.instead = each.instead;
                }
            }
            if (const auto made = pending_made.find(method); made != pending_made.end()) {
                ref.special = MethodRef::Special::kPending;
                ref.instead = made->second;
            }
            ParseSignature(ref);
        });
        method_ids.emplace(method, id);
        return id;
    }

    std::uint32_t AddField(jfieldID field, const std::string& signature, bool is_static) {
        const std::lock_guard lock(refs_mutex);
        if (const auto found = field_ids.find(field); found != field_ids.end()) {
            return found->second;
        }
        const std::uint32_t id = field_refs.Append([&](FieldRef& ref) {
            ref.field = field;
            ref.signature = signature;
            ref.is_static = is_static;
        });
        field_ids.emplace(field, id);
        return id;
    }

    static MethodRef::Special SpecialKind(const std::string& name, const std::string& signature) {
        using Special = MethodRef::Special;
        return name == "postFrameCallback" && signature == "(Landroid/view/Choreographer$FrameCallback;)V"
                   ? Special::kPost
               : name == "postFrameCallbackDelayed" &&
                       signature == "(Landroid/view/Choreographer$FrameCallback;J)V"
                   ? Special::kPostDelayed
               : name == "removeFrameCallback" && signature == "(Landroid/view/Choreographer$FrameCallback;)V"
                   ? Special::kRemove
               : name == "getRefreshRate" && signature == "()F" ? Special::kRate
                                                                 : Special::kNo;
    }

    void ShowThrough(JNIEnv* env, jclass ui) {
        const std::lock_guard lock(refs_mutex);
        if (ui_class != nullptr) {
            env->DeleteGlobalRef(ui_class);
        }
        ui_class = ui != nullptr ? static_cast<jclass>(env->NewGlobalRef(ui)) : nullptr;
        static constexpr const char* kTypes[] = {"android/app/Dialog", "android/widget/Toast"};
        for (std::size_t i = 0; i < std::size(shown); ++i) {
            shown[i] = Shown{};
            if (ui_class == nullptr) {
                continue;
            }
            Shown found;
            if (jclass const type = env->FindClass(kTypes[i])) {
                found.original = env->GetMethodID(type, "show", "()V");
                if (found.original != nullptr) {
                    const std::string signature = std::string("(L") + kTypes[i] + ";)V";
                    found.instead = env->GetStaticMethodID(ui_class, "show", signature.c_str());
                }
                env->DeleteLocalRef(type);
            }
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                ARMBAT_LOG_WARN("Armbat", "jni: a native %s.show() stays the platform's", kTypes[i]);
                continue;
            }
            shown[i] = found;
        }
    }

    void MakePendingThrough(JNIEnv* env, jclass maker) {
        const std::lock_guard lock(refs_mutex);
        pending_made.clear();
        if (pending_class != nullptr) {
            env->DeleteGlobalRef(pending_class);
        }
        pending_class = maker != nullptr ? static_cast<jclass>(env->NewGlobalRef(maker)) : nullptr;
        if (pending_class == nullptr) {
            return;
        }
#define ONE "(Landroid/content/Context;ILandroid/content/Intent;I"
#define SOME "(Landroid/content/Context;I[Landroid/content/Intent;I"
#define PENDING ")Landroid/app/PendingIntent;"
        static constexpr const char* kFactories[][2] = {
            {"getActivity", ONE PENDING},
            {"getActivity", ONE "Landroid/os/Bundle;" PENDING},
            {"getActivities", SOME PENDING},
            {"getActivities", SOME "Landroid/os/Bundle;" PENDING},
            {"getBroadcast", ONE PENDING},
            {"getService", ONE PENDING},
            {"getForegroundService", ONE PENDING},
        };
#undef ONE
#undef SOME
#undef PENDING
        jclass const type = env->FindClass("android/app/PendingIntent");
        for (const auto& [name, signature] : kFactories) {
            jmethodID const own = type != nullptr ? env->GetStaticMethodID(type, name, signature) : nullptr;
            jmethodID const instead = own != nullptr ? env->GetStaticMethodID(pending_class, name, signature) : nullptr;
            if (instead == nullptr) {
                env->ExceptionClear();
                ARMBAT_LOG_WARN("Armbat", "jni: a native PendingIntent.%s%s stays the platform's", name, signature);
                continue;
            }
            pending_made.emplace(own, instead);
        }
        env->DeleteLocalRef(type);
    }

    // Reads the parameter letters and the result out of a method signature.
    // `parsed` stays false when a parameter is not a JNI descriptor.
    static void ParseSignature(MethodRef& ref) {
        const std::string& signature = ref.signature;
        const std::size_t close = signature.find(')');
        if (close != std::string::npos && close + 1 < signature.size()) {
            ref.result_at = close + 1;
            ref.returns = signature[close + 1];
        }
        std::size_t at = signature.find('(');
        if (at == std::string::npos) {
            return;
        }
        ++at;
        while (at < signature.size() && signature[at] != ')') {
            const std::size_t start = at;
            while (at < signature.size() && signature[at] == '[') {
                ++at;
            }
            if (at >= signature.size()) {
                return;
            }
            const char kind = signature[at];
            if (kind == 'L') {
                while (at < signature.size() && signature[at] != ';') {
                    ++at;
                }
            }
            ++at;
            if (signature[start] == 'L' || signature[start] == '[') {
                ref.parameters += 'L';
            } else if (std::strchr("ZBCSIJFD", kind) != nullptr) {
                ref.parameters += kind;
            } else {
                return;
            }
        }
        ref.parsed = true;
    }

    // JNI descriptor of a Class object. The reflected name of a primitive is its
    // own keyword, an array keeps the '[' prefix it already carries, and every
    // other name is an object type with dots turned into slashes.
    std::string ClassDescriptor(JNIEnv* env, jclass type) {
        if (type == nullptr) {
            return std::string();
        }
        jclass class_class = env->FindClass("java/lang/Class");
        const jmethodID get_name = env->GetMethodID(class_class, "getName", "()Ljava/lang/String;");
        std::string name;
        auto text = static_cast<jstring>(env->CallObjectMethod(type, get_name));
        if (text != nullptr) {
            const char* chars = env->GetStringUTFChars(text, nullptr);
            if (chars != nullptr) {
                name = chars;
                env->ReleaseStringUTFChars(text, chars);
            }
            env->DeleteLocalRef(text);
        }
        env->DeleteLocalRef(class_class);
        static const std::pair<const char*, char> primitives[] = {
            {"void", 'V'},   {"boolean", 'Z'}, {"byte", 'B'},  {"char", 'C'},
            {"short", 'S'},  {"int", 'I'},     {"long", 'J'},  {"float", 'F'},
            {"double", 'D'},
        };
        for (const auto& [keyword, letter] : primitives) {
            if (name == keyword) {
                return std::string(1, letter);
            }
        }
        for (char& character : name) {
            if (character == '.') {
                character = '/';
            }
        }
        if (!name.empty() && name[0] == '[') {
            return name;
        }
        return "L" + name + ";";
    }

    // Name, JNI descriptor and kind of a reflected java.lang.reflect.Field.
    // FromReflectedField has to answer with the same table entry GetFieldID
    // would have produced: the field read handlers pick the marshalling by the
    // descriptor, and a field found through reflection carries only its type.
    bool DescribeField(JNIEnv* env, jobject field, std::string* name, std::string* signature,
                       bool* is_static) {
        jclass field_class = env->FindClass("java/lang/reflect/Field");
        bool done = false;
        if (field_class != nullptr) {
            const jmethodID get_name =
                env->GetMethodID(field_class, "getName", "()Ljava/lang/String;");
            const jmethodID get_type =
                env->GetMethodID(field_class, "getType", "()Ljava/lang/Class;");
            const jmethodID get_modifiers = env->GetMethodID(field_class, "getModifiers", "()I");
            if (get_name != nullptr && get_type != nullptr && get_modifiers != nullptr) {
                auto text = static_cast<jstring>(env->CallObjectMethod(field, get_name));
                if (text != nullptr) {
                    const char* chars = env->GetStringUTFChars(text, nullptr);
                    if (chars != nullptr) {
                        *name = chars;
                        env->ReleaseStringUTFChars(text, chars);
                    }
                    env->DeleteLocalRef(text);
                }
                auto type = static_cast<jclass>(env->CallObjectMethod(field, get_type));
                *signature = ClassDescriptor(env, type);
                if (type != nullptr) {
                    env->DeleteLocalRef(type);
                }
                const jint modifiers = env->CallIntMethod(field, get_modifiers);
                // java.lang.reflect.Modifier.STATIC
                *is_static = (modifiers & 0x0008) != 0;
                done = !name->empty() && !signature->empty();
            }
            env->DeleteLocalRef(field_class);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return false;
        }
        return done;
    }

    // Name, JNI descriptor and kind of a reflected java.lang.reflect.Method.
    // FromReflectedMethod has to answer with the same table entry GetMethodID
    // would have produced, so the whole signature is rebuilt from the types the
    // Method carries: the call handlers marshal arguments by it.
    //
    // The reflected object may also be a Constructor -- FromReflectedMethod
    // accepts both, and asking a Constructor for getName aborts the process
    // under CheckJNI. A constructor is described the way GetMethodID("<init>")
    // would describe it, so NewObjectA finds it in the same table.
    bool DescribeMethod(JNIEnv* env, jobject method, std::string* name, std::string* signature,
                        bool* is_static) {
        jclass method_class = env->FindClass("java/lang/reflect/Method");
        jclass constructor_class = env->FindClass("java/lang/reflect/Constructor");
        bool done = false;
        if (method_class != nullptr && constructor_class != nullptr) {
            const bool is_constructor = env->IsInstanceOf(method, constructor_class) == JNI_TRUE;
            const jclass type_class =
                env->FindClass(is_constructor ? "java/lang/reflect/Constructor"
                                              : "java/lang/reflect/Method");
            const jmethodID get_name =
                is_constructor
                    ? nullptr
                    : env->GetMethodID(type_class, "getName", "()Ljava/lang/String;");
            const jmethodID get_return =
                is_constructor
                    ? nullptr
                    : env->GetMethodID(type_class, "getReturnType", "()Ljava/lang/Class;");
            const jmethodID get_params =
                env->GetMethodID(type_class, "getParameterTypes", "()[Ljava/lang/Class;");
            const jmethodID get_modifiers =
                env->GetMethodID(type_class, "getModifiers", "()I");
            if (get_params != nullptr && get_modifiers != nullptr &&
                (is_constructor || (get_name != nullptr && get_return != nullptr))) {
                if (is_constructor) {
                    *name = "<init>";
                } else {
                    auto text = static_cast<jstring>(env->CallObjectMethod(method, get_name));
                    if (text != nullptr) {
                        const char* chars = env->GetStringUTFChars(text, nullptr);
                        if (chars != nullptr) {
                            *name = chars;
                            env->ReleaseStringUTFChars(text, chars);
                        }
                        env->DeleteLocalRef(text);
                    }
                }
                std::string descriptor = "(";
                auto params = static_cast<jobjectArray>(env->CallObjectMethod(method, get_params));
                if (params != nullptr) {
                    const jsize count = env->GetArrayLength(params);
                    for (jsize i = 0; i < count; ++i) {
                        auto parameter = static_cast<jclass>(env->GetObjectArrayElement(params, i));
                        descriptor += ClassDescriptor(env, parameter);
                        if (parameter != nullptr) {
                            env->DeleteLocalRef(parameter);
                        }
                    }
                    env->DeleteLocalRef(params);
                }
                descriptor += ')';
                if (is_constructor) {
                    descriptor += 'V';
                } else {
                    auto returned = static_cast<jclass>(env->CallObjectMethod(method, get_return));
                    descriptor += ClassDescriptor(env, returned);
                    if (returned != nullptr) {
                        env->DeleteLocalRef(returned);
                    }
                }
                *signature = std::move(descriptor);
                const jint modifiers = env->CallIntMethod(method, get_modifiers);
                // java.lang.reflect.Modifier.STATIC
                *is_static = !is_constructor && (modifiers & 0x0008) != 0;
                done = !name->empty();
            }
            if (type_class != nullptr) {
                env->DeleteLocalRef(type_class);
            }
        }
        if (method_class != nullptr) {
            env->DeleteLocalRef(method_class);
        }
        if (constructor_class != nullptr) {
            env->DeleteLocalRef(constructor_class);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return false;
        }
        return done;
    }

    // ---- arrays -----------------------------------------------------------

    enum class ArrayKind {
        kBoolean,
        kByte,
        kChar,
        kShort,
        kInt,
        kLong,
        kFloat,
        kDouble,
        kNone
    };

    // The element type of a primitive array. A critical section may not call
    // back into the framework, and the guest may hand back any array, so the type
    // is read from the array's own class name ("[I", "[F", ...). Resolving the
    // array classes by FindClass would depend on which class loader the calling
    // thread happens to see, and a wrong answer here is a null block the guest
    // writes into.
    ArrayKind ArrayKindOf(JNIEnv* env, jobject object) {
        if (object == nullptr) {
            if (LogAllowed("jni-array-null", 4)) {
                ARMBAT_LOG_ERROR("Armbat", "jni: %s got a null array",
                                    EnvName(current_env_index));
            }
            return ArrayKind::kNone;
        }
        jclass array_class = env->GetObjectClass(object);
        if (array_class == nullptr) {
            env->ExceptionClear();
            return ArrayKind::kNone;
        }
        jclass class_class = env->GetObjectClass(array_class);
        jmethodID get_name =
            class_class != nullptr ? env->GetMethodID(class_class, "getName", "()Ljava/lang/String;")
                                   : nullptr;
        std::string name;
        if (get_name != nullptr) {
            auto text = static_cast<jstring>(env->CallObjectMethod(array_class, get_name));
            if (text != nullptr) {
                const char* utf = env->GetStringUTFChars(text, nullptr);
                if (utf != nullptr) {
                    name = utf;
                    env->ReleaseStringUTFChars(text, utf);
                }
                env->DeleteLocalRef(text);
            }
        }
        env->DeleteLocalRef(array_class);
        if (class_class != nullptr) {
            env->DeleteLocalRef(class_class);
        }
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return ArrayKind::kNone;
        }
        if (name.size() == 2 && name[0] == '[') {
            switch (name[1]) {
                case 'Z': return ArrayKind::kBoolean;
                case 'B': return ArrayKind::kByte;
                case 'C': return ArrayKind::kChar;
                case 'S': return ArrayKind::kShort;
                case 'I': return ArrayKind::kInt;
                case 'J': return ArrayKind::kLong;
                case 'F': return ArrayKind::kFloat;
                case 'D': return ArrayKind::kDouble;
                default: break;
            }
        }
        if (LogAllowed("jni-array-kind", 4)) {
            ARMBAT_LOG_ERROR("Armbat", "jni: cannot tell the element type of %s",
                                name.empty() ? "an object that is not an array" : name.c_str());
        }
        return ArrayKind::kNone;
    }

    // A guest sees an array as a block of the HLE data area. Elements are
    // copied in on the Get and back on Release unless the guest asks for
    // JNI_ABORT, which is what makes a byte array read from Java usable.
    template <typename T>
    void ArrayElements(HleCall& call) {
        JNIEnv* env = HostEnv();
        jarray array = static_cast<jarray>(Resolve(call.Arg(1)));
        if (array == nullptr) {
            call.Return(0);
            return;
        }
        const jsize length = env->GetArrayLength(array);
        if (length < 0) {
            call.Return(0);
            return;
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(length) * sizeof(T);
        if (bytes > 0x3FFFFFFFu) {
            call.Return(0);
            return;
        }
        const std::uint32_t block =
            imports.AllocateData(bytes == 0 ? 1 : static_cast<std::uint32_t>(bytes));
        if (block == 0) {
            if (LogAllowed("jni-noarray-block", 4)) {
                ARMBAT_LOG_ERROR("Armbat", "jni: no guest block for %d array elements", length);
            }
            call.Return(0);
            return;
        }
        if (length > 0) {
            HostGetArrayRegion<T>(env, array, 0, length,
                                  reinterpret_cast<T*>(arena.Ptr(block)));
        }
        if (call.Arg(2) != 0) {
            const std::uint8_t is_copy = 1;
            call.CopyOut(call.Arg(2), &is_copy, 1);
        }
        call.Return(block);
    }

    template <typename T>
    void ReleaseArrayElements(HleCall& call) {
        JNIEnv* env = HostEnv();
        jarray array = static_cast<jarray>(Resolve(call.Arg(1)));
        // AOSP-style bindings (libGDX's AndroidGL20 getPointer/releasePointer)
        // release at base + buffer offset; ART ignores the pointer, so the
        // block is found by the address it holds, not only its start.
        const std::uint32_t block = imports.LiveDataBase(call.Arg(2));
        if (block == 0) {
            return;
        }
        if (call.Arg(3) != JNI_ABORT && array != nullptr) {
            const jsize length = env->GetArrayLength(array);
            const std::uint64_t bytes = static_cast<std::uint64_t>(length) * sizeof(T);
            if (length > 0 && arena.IsMapped(block, bytes)) {
                HostSetArrayRegion<T>(env, array, 0, length,
                                      reinterpret_cast<const T*>(arena.Ptr(block)));
            }
        }
        // JNI_COMMIT copies back and keeps the elements: the guest goes on using
        // the block and releases it again later. Freeing it here handed the
        // block to the next Get while the guest still wrote into it, and the
        // second release freed it twice.
        if (call.Arg(3) != JNI_COMMIT) {
            imports.ReleaseData(block);
        }
    }

    template <typename T>
    void GetArrayRegion(HleCall& call) {
        JNIEnv* env = HostEnv();
        jarray array = static_cast<jarray>(Resolve(call.Arg(1)));
        const jsize start = static_cast<jsize>(call.Arg(2));
        const jsize length = static_cast<jsize>(call.Arg(3));
        const std::uint32_t block = call.Arg(4);
        const std::uint64_t bytes = static_cast<std::uint64_t>(length) * sizeof(T);
        if (array == nullptr || start < 0 || length < 0 || block == 0 || length == 0 ||
            !arena.IsMapped(block, bytes)) {
            return;
        }
        HostGetArrayRegion<T>(env, array, start, length,
                              reinterpret_cast<T*>(arena.Ptr(block)));
    }

    template <typename T>
    void SetArrayRegion(HleCall& call) {
        JNIEnv* env = HostEnv();
        jarray array = static_cast<jarray>(Resolve(call.Arg(1)));
        const jsize start = static_cast<jsize>(call.Arg(2));
        const jsize length = static_cast<jsize>(call.Arg(3));
        const std::uint32_t block = call.Arg(4);
        const std::uint64_t bytes = static_cast<std::uint64_t>(length) * sizeof(T);
        if (array == nullptr || start < 0 || length < 0 || block == 0 || length == 0 ||
            !arena.IsMapped(block, bytes)) {
            return;
        }
        HostSetArrayRegion<T>(env, array, start, length,
                              reinterpret_cast<const T*>(arena.Ptr(block)));
    }

    template <typename T>
    void NewArray(HleCall& call) {
        JNIEnv* env = HostEnv();
        const jsize length = static_cast<jsize>(call.Arg(1));
        const std::size_t bytes =
            length > 0 ? static_cast<std::size_t>(length) * sizeof(T) + 16 : 0;
        call.Return(Handle(env, HostNewArray<T>(env, length), bytes));
    }

    template <typename T, typename Add>
    void AddArrayType(Add& add, std::size_t elements, std::size_t release, std::size_t get_region,
                      std::size_t set_region, std::size_t create) {
        add(elements, [this](HleCall& call) { ArrayElements<T>(call); });
        add(release, [this](HleCall& call) { ReleaseArrayElements<T>(call); });
        add(get_region, [this](HleCall& call) { GetArrayRegion<T>(call); });
        add(set_region, [this](HleCall& call) { SetArrayRegion<T>(call); });
        add(create, [this](HleCall& call) { NewArray<T>(call); });
    }

    // A null class reaches the id lookups when the guest stores the answer of a
    // FindClass that failed, or keeps a local reference past the call that made
    // it. CheckJNI aborts the whole process for one, and a lookup that cannot
    // name its class answers zero on the platform as well, so it is answered
    // here and named once -- the alternative is a crash report that says
    // nothing about which class the archive lost.
    void MissingClass(const char* entry, const std::string& name,
                      const std::string& signature) {
        static std::mutex mutex;
        static std::set<std::string> logged;
        const std::lock_guard lock(mutex);
        if (logged.size() >= 100 ||
            !logged.insert(std::string(entry) + " " + name + signature).second) {
            return;
        }
        ARMBAT_LOG_INFO("Armbat", "jni: %s on a null class: %s%s", entry, name.c_str(),
                            signature.c_str());
    }

    jclass GuestClass(const std::string& name, jobject class_loader) {
        JNIEnv* env = HostEnv();
        if (env == nullptr || class_loader == nullptr) {
            return nullptr;
        }
        // ClassLoader.loadClass cannot resolve array descriptors ([B,
        // [Ljava/lang/String;), while Class.forName can, and it takes the
        // dotted binary name that BinaryName produces. initialize=false keeps
        // class initializers from running at lookup time, like FindClass.
        jclass class_class = env->FindClass("java/lang/Class");
        if (class_class == nullptr) {
            env->ExceptionClear();
            return nullptr;
        }
        const jmethodID for_name = env->GetStaticMethodID(
            class_class, "forName", "(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;");
        if (for_name == nullptr) {
            env->ExceptionClear();
            env->DeleteLocalRef(class_class);
            return nullptr;
        }
        jstring text = env->NewStringUTF(BinaryName(name).c_str());
        jobject type = env->CallStaticObjectMethod(class_class, for_name, text, JNI_FALSE, class_loader);
        env->DeleteLocalRef(text);
        env->DeleteLocalRef(class_class);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return nullptr;
        }
        return static_cast<jclass>(type);
    }

    // ART looks a native method up by its Java_* name once, when nothing is
    // registered for it, in the libraries in load order. So a later library with
    // the same name (Talking Larry ships its engine twice), or the export of a
    // method the guest registered itself, changes nothing. The caller holds the
    // mutex, here and in the two below.
    bool IsBound(JNIEnv* env, jclass type, const std::string& name, const std::string& signature) const {
        const auto known = bound_methods.find(name + signature);
        return known != bound_methods.end() &&
               std::any_of(known->second.begin(), known->second.end(),
                           [&](jweak each) { return env->IsSameObject(each, type); });
    }

    void MarkBound(JNIEnv* env, jclass type, const std::string& name, const std::string& signature) {
        if (!IsBound(env, type, name, signature)) {
            bound_methods[name + signature].push_back(env->NewWeakGlobalRef(type));
        }
    }

    void ForgetBound(JNIEnv* env, jclass type) {
        for (auto& [method, types] : bound_methods) {
            std::erase_if(types, [&](jweak each) {
                const bool same = env->IsSameObject(each, type);
                if (same) {
                    env->DeleteWeakGlobalRef(each);
                }
                return same;
            });
        }
    }

    // A native method registered by the library itself (JNI_OnLoad path): the
    // array is a guest JNINativeMethod triple of guest pointers.
    std::uint32_t RegisterGuestNatives(HleCall& call) {
        JNIEnv* env = HostEnv();
        // Registration happens from the guest's JNI_OnLoad, i.e. after the
        // startup sweep sealed the trampolines, and several guest threads may
        // do it at once: hold the bridge and keep the region writable.
        const std::lock_guard lock(mutex);
        UnsealTrampolines();
        const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
        const std::uint32_t count = call.Arg(3);
        if (type == nullptr) {
            std::uint32_t name = 0;
            MissingClass("RegisterNatives",
                         count != 0 && call.CopyIn(call.Arg(2), &name, sizeof(name)) ? ArgString(call, name)
                                                                                     : std::string(),
                         " and " + std::to_string(count) + " in all");
            SealTrampolines();
            return static_cast<std::uint32_t>(JNI_ERR);
        }
        std::vector<JNINativeMethod> table;
        std::vector<std::string> names;
        std::vector<std::string> signatures;
        table.reserve(count);
        names.reserve(count);
        signatures.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t entry[3] = {};
            if (!call.CopyIn(call.Arg(2) + i * 12, entry, sizeof(entry))) {
                SealTrampolines();
                return JNI_ERR;
            }
            names.push_back(ArgString(call, entry[0]));
            signatures.push_back(ArgString(call, entry[1]));
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t entry[3] = {};
            call.CopyIn(call.Arg(2) + i * 12, entry, sizeof(entry));
            natives.push_back(NativeMethod{entry[2], signatures[i], names[i]});
            const std::uint32_t id = static_cast<std::uint32_t>(natives.size() - 1);
            void* trampoline = MakeTrampoline(id);
            if (trampoline == nullptr) {
                // A null entry makes ART throw NoSuchMethodError on the
                // guest's thread; a table the runtime cannot take answers
                // JNI_ERR instead, which the guest's JNI_OnLoad can handle.
                ARMBAT_LOG_WARN("Armbat", "jni: no trampoline for %s%s; RegisterNatives fails",
                                names[i].c_str(), signatures[i].c_str());
                SealTrampolines();
                return static_cast<std::uint32_t>(JNI_ERR);
            }
            table.push_back(JNINativeMethod{const_cast<char*>(names[i].c_str()),
                                            const_cast<char*>(signatures[i].c_str()),
                                            trampoline});
        }
        const jint result = env->RegisterNatives(type, table.data(), static_cast<jint>(table.size()));
        if (result == JNI_OK) {
            for (std::uint32_t i = 0; i < count; ++i) {
                // "!" in front is the old mark for a fast native.
                MarkBound(env, type, names[i], signatures[i].substr(signatures[i].rfind('!', 0) == 0 ? 1 : 0));
            }
        }
        SealTrampolines();
        return static_cast<std::uint32_t>(result);
    }

    // ---- trampolines -------------------------------------------------------

    static std::uint32_t StpX(int rt, int rt2, int offset) {
        return 0xA9000000u | (static_cast<std::uint32_t>(offset / 8) << 15) |
               (static_cast<std::uint32_t>(rt2) << 10) | (31u << 5) | static_cast<std::uint32_t>(rt);
    }

    static std::uint32_t StpD(int rt, int rt2, int offset) {
        return 0x6D000000u | (static_cast<std::uint32_t>(offset / 8) << 15) |
               (static_cast<std::uint32_t>(rt2) << 10) | (31u << 5) | static_cast<std::uint32_t>(rt);
    }

    // Writes a dispatcher stub into the next free slot through the writable
    // view (with one mapping, the region has to be unsealed: see
    // UnsealTrampolines) and returns its address in the executable view.
    // Returns nullptr when the slots run out.
    void* MakeTrampoline(std::uint32_t id) {
        if (trampolines == nullptr || trampolines_used >= kTrampolineCount) {
            return nullptr;
        }
        const std::size_t offset = trampolines_used * kTrampolineStride;
        auto* code = reinterpret_cast<std::uint32_t*>(trampoline_writes + offset);
        ++trampolines_used;

        code[0] = 0xD10243FFu;  // sub sp, sp, #0x90
        code[1] = StpX(0, 1, 0);
        code[2] = StpX(2, 3, 16);
        code[3] = StpX(4, 5, 32);
        code[4] = StpX(6, 7, 48);
        code[5] = StpD(0, 1, 64);
        code[6] = StpD(2, 3, 80);
        code[7] = StpD(4, 5, 96);
        code[8] = StpD(6, 7, 112);
        code[9] = 0x910003E0u;                       // mov x0, sp
        code[10] = 0x910243E1u;                      // add x1, sp, #0x90
        code[11] = 0x52800000u | (id << 5) | 2u;     // movz w2, #id

        // The caller's link register lives in the frame: `blr` overwrites lr with
        // the address of the instructions that follow it, so without saving it
        // first the `ret` at the end would jump back into this same trampoline
        // and spin there forever.
        code[12] = 0xF90043FEu;                      // str x30, [sp, #128]

        // The dispatcher address is materialised, not loaded from a literal: a
        // literal after `blr` would sit on the return address and the trampoline
        // would resume in the middle of it (SIGILL).
        const std::uint64_t dispatcher = reinterpret_cast<std::uint64_t>(&ArmBatNativeDispatch);
        code[13] = 0xD2800000u | (static_cast<std::uint32_t>(dispatcher & 0xFFFFu) << 5) | 16u;
        code[14] = 0xF2800000u | (1u << 21) |
                   (static_cast<std::uint32_t>((dispatcher >> 16) & 0xFFFFu) << 5) | 16u;
        code[15] = 0xF2800000u | (2u << 21) |
                   (static_cast<std::uint32_t>((dispatcher >> 32) & 0xFFFFu) << 5) | 16u;
        code[16] = 0xF2800000u | (3u << 21) |
                   (static_cast<std::uint32_t>((dispatcher >> 48) & 0xFFFFu) << 5) | 16u;
        code[17] = 0xD63F0200u;                      // blr x16
        // The dispatcher answers in x0. JNI returns a float or double in d0, so
        // copy the (possibly 64-bit) result there as well: for ints ART ignores
        // it, for floats the low half is already the softfp bit pattern.
        code[18] = 0x9E670000u;                      // fmov d0, x0
        code[19] = 0xF94043FEu;                      // ldr x30, [sp, #128]
        code[20] = 0x910243FFu;                      // add sp, sp, #0x90
        code[21] = 0xD65F03C0u;                      // ret
        // The instruction cache may still hold the slot's old contents (or
        // nothing), and no mprotect flushes it.
        char* entry = reinterpret_cast<char*>(trampolines + offset);
        __builtin___clear_cache(entry, entry + kTrampolineStride);
        return entry;
    }

    static std::uint64_t ArmBatNativeDispatch(std::uint64_t* frame, std::uint64_t* stack_args,
                                              std::uint32_t id);
    std::uint64_t Dispatch(std::uint64_t* frame, std::uint64_t* stack_args, std::uint32_t id);

    void UnsealTrampolines() {
        if (trampolines == nullptr || trampoline_writes != trampolines || !trampolines_sealed) {
            return;
        }
        // The guest's own JNI_OnLoad registers natives long after the startup
        // sweep walked Java_* symbols and sealed the region executable, so a new
        // trampoline has to be writable again before MakeTrampoline touches it.
        mprotect(trampolines, kTrampolineStride * kTrampolineCount, PROT_READ | PROT_WRITE);
        trampolines_sealed = false;
    }

    void SealTrampolines() {
        if (trampolines == nullptr || trampoline_writes != trampolines) {
            return;
        }
        mprotect(trampolines, kTrampolineStride * kTrampolineCount, PROT_READ | PROT_EXEC);
        trampolines_sealed = true;
    }

    // ---- guest calls into the framework ------------------------------------

    // ---- arguments and calls ----------------------------------------------

    // Where the arguments of a Call*Method live: after the fixed arguments, in
    // registers and on the stack (the plain form), or in a va_list / jvalue
    // area in guest memory (the V and A forms). Both are walked by signature,
    // because only the signature says where the 64-bit arguments start.
    struct GuestArguments {
        HleCall& call;
        bool from_memory = false;
        // A jvalue array stores every element in an 8-byte slot; a va_list packs
        // the same values in 4-byte words with 8-byte alignment for pairs.
        bool jvalue = false;
        std::uint32_t address = 0;
        std::size_t word = 3;
        bool ok = true;

        std::uint32_t Word() {
            if (!from_memory) {
                return call.Arg(word++);
            }
            std::uint32_t value = 0;
            if (!call.CopyIn(address, &value, sizeof(value))) {
                ok = false;
                return 0;
            }
            address += jvalue ? 8 : 4;
            return value;
        }

        std::uint64_t Wide() {
            if (from_memory && jvalue) {
                std::uint64_t value = 0;
                if (!call.CopyIn(address, &value, sizeof(value))) {
                    ok = false;
                    return 0;
                }
                address += 8;
                return value;
            }
            if (from_memory) {
                address = (address + 7u) & ~std::uint32_t{7};
            } else if ((word & 1) != 0) {
                ++word;
            }
            const std::uint32_t low = Word();
            const std::uint32_t high = Word();
            return (static_cast<std::uint64_t>(high) << 32) | low;
        }
    };

    // Reads one value per letter of MethodRef::parameters into `out`. False when
    // the guest's argument area is not mapped.
    bool ReadArguments(const std::string& parameters, GuestArguments& in, jvalue* out) {
        for (const char kind : parameters) {
            jvalue value{};
            switch (kind) {
                case 'L': value.l = Resolve(in.Word()); break;
                case 'Z': value.z = static_cast<jboolean>(in.Word()); break;
                case 'B': value.b = static_cast<jbyte>(in.Word()); break;
                case 'C': value.c = static_cast<jchar>(in.Word()); break;
                case 'S': value.s = static_cast<jshort>(in.Word()); break;
                case 'I': value.i = static_cast<jint>(in.Word()); break;
                case 'J': value.j = static_cast<jlong>(in.Wide()); break;
                case 'F': {
                    if (in.jvalue) {
                        const std::uint32_t bits = in.Word();
                        std::memcpy(&value.f, &bits, sizeof(bits));
                    } else {
                        // Variadic float arguments are promoted to double,
                        // which is 8 bytes in r-register pairs.
                        const std::uint64_t bits = in.Wide();
                        double promoted = 0.0;
                        std::memcpy(&promoted, &bits, sizeof(promoted));
                        value.f = static_cast<jfloat>(promoted);
                    }
                    break;
                }
                case 'D': {
                    const std::uint64_t bits = in.Wide();
                    std::memcpy(&value.d, &bits, sizeof(bits));
                    break;
                }
                default: break;
            }
            *out++ = value;
            if (!in.ok) {
                return false;
            }
        }
        return true;
    }

    // java.nio.NIOAccess.getBasePointer(Buffer), as the guest looked it up
    // (GetStaticMethodID); null until then.
    std::atomic<jmethodID> nio_base_pointer{nullptr};

    // NIOAccess.getBasePointer answers the host address of a direct buffer's
    // current position; the platform's own GLES glue and libGDX's AndroidGL20
    // (Apple Flinger) read every Buffer argument that way. A guest pointer is
    // 32 bits, and the host address cut to its low half points into nothing
    // ("gles: glBufferData got unmapped guest range 0xc1b93840+192") or, worse,
    // into some unrelated mapped guest memory. The guest gets the buffer's
    // arena address instead -- its own memory, or its mirror for a buffer Java
    // allocated -- plus the same offset. Zero (not a direct buffer) stays zero.
    jlong GuestBasePointer(JNIEnv* env, jobject buffer, jlong host_pointer) {
        if (host_pointer == 0 || buffer == nullptr) {
            return host_pointer;
        }
        auto* base = static_cast<std::byte*>(env->GetDirectBufferAddress(buffer));
        const std::uint32_t guest = base != nullptr ? DirectBufferAddress(env, buffer) : 0;
        if (guest == 0) {
            return 0;
        }
        const jlong offset = host_pointer - static_cast<jlong>(reinterpret_cast<std::uintptr_t>(base));
        return static_cast<jlong>(guest) + offset;
    }

    // Calls one Java method and hands the result back in the guest's ABI: a
    // float or a double arrives as its bit pattern in r0/r0:r1 (softfp), an
    // object as a reference handle, a long as a pair of words.
    void InvokeCall(HleCall& call, char result, bool is_static, bool nonvirtual,
                    jobject object, jobject type, jmethodID method, jvalue* args,
                    const char* result_descriptor = nullptr) {
        JNIEnv* env = HostEnv();
        switch (result) {
            case 'V':
                if (is_static) {
                    env->CallStaticVoidMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    env->CallNonvirtualVoidMethodA(object, static_cast<jclass>(type), method,
                                                   args);
                } else {
                    env->CallVoidMethodA(object, method, args);
                }
                call.Return(0);
                return;
            case 'Z': {
                jboolean value = 0;
                if (is_static) {
                    value = env->CallStaticBooleanMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualBooleanMethodA(
                        object, static_cast<jclass>(type), method, args);
                } else {
                    value = env->CallBooleanMethodA(object, method, args);
                }
                call.Return(value != JNI_FALSE ? 1 : 0);
                return;
            }
            case 'B': {
                jbyte value = 0;
                if (is_static) {
                    value = env->CallStaticByteMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualByteMethodA(object, static_cast<jclass>(type),
                                                           method, args);
                } else {
                    value = env->CallByteMethodA(object, method, args);
                }
                call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(value)));
                return;
            }
            case 'C': {
                jchar value = 0;
                if (is_static) {
                    value = env->CallStaticCharMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualCharMethodA(object, static_cast<jclass>(type),
                                                           method, args);
                } else {
                    value = env->CallCharMethodA(object, method, args);
                }
                call.Return(value);
                return;
            }
            case 'S': {
                jshort value = 0;
                if (is_static) {
                    value = env->CallStaticShortMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualShortMethodA(object, static_cast<jclass>(type),
                                                            method, args);
                } else {
                    value = env->CallShortMethodA(object, method, args);
                }
                call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(value)));
                return;
            }
            case 'I': {
                jint value = 0;
                if (is_static) {
                    value = env->CallStaticIntMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualIntMethodA(object, static_cast<jclass>(type),
                                                          method, args);
                } else {
                    value = env->CallIntMethodA(object, method, args);
                }
                call.Return(static_cast<std::uint32_t>(value));
                return;
            }
            case 'J': {
                jlong value = 0;
                if (is_static) {
                    value = env->CallStaticLongMethodA(static_cast<jclass>(type), method, args);
                    if (args != nullptr &&
                        method == nio_base_pointer.load(std::memory_order_acquire)) {
                        value = GuestBasePointer(env, args[0].l, value);
                    }
                } else if (nonvirtual) {
                    value = env->CallNonvirtualLongMethodA(object, static_cast<jclass>(type),
                                                           method, args);
                } else {
                    value = env->CallLongMethodA(object, method, args);
                }
                call.ReturnPair(static_cast<std::uint32_t>(value),
                                static_cast<std::uint32_t>(static_cast<std::uint64_t>(value) >> 32));
                return;
            }
            case 'F': {
                jfloat value = 0;
                if (is_static) {
                    value = env->CallStaticFloatMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualFloatMethodA(object, static_cast<jclass>(type),
                                                            method, args);
                } else {
                    value = env->CallFloatMethodA(object, method, args);
                }
                std::uint32_t bits = 0;
                std::memcpy(&bits, &value, sizeof(bits));
                call.Return(bits);
                return;
            }
            case 'D': {
                jdouble value = 0;
                if (is_static) {
                    value = env->CallStaticDoubleMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualDoubleMethodA(object, static_cast<jclass>(type),
                                                             method, args);
                } else {
                    value = env->CallDoubleMethodA(object, method, args);
                }
                std::uint64_t bits = 0;
                std::memcpy(&bits, &value, sizeof(bits));
                call.ReturnPair(static_cast<std::uint32_t>(bits),
                                static_cast<std::uint32_t>(bits >> 32));
                return;
            }
            default: {
                jobject value = nullptr;
                if (is_static) {
                    value = env->CallStaticObjectMethodA(static_cast<jclass>(type), method, args);
                } else if (nonvirtual) {
                    value = env->CallNonvirtualObjectMethodA(object, static_cast<jclass>(type),
                                                             method, args);
                } else {
                    value = env->CallObjectMethodA(object, method, args);
                }
                call.Return(Handle(env, value, ArrayBytesOf(env, value, result_descriptor)));
                return;
            }
        }
    }

    static bool IsA(JNIEnv* env, jobject object, const char* name) {
        jclass const type = env->FindClass(name);
        const bool is = env->IsInstanceOf(object, type) == JNI_TRUE;
        env->DeleteLocalRef(type);
        return is;
    }

    // True: answered here, the platform is not called.
    //
    // An engine that counts refreshes through Java (Unity's own frame pacing
    // posts a Choreographer callback from native code) gets the guest's rate
    // while the panel is faster (armbat/frame_pacing.h). A dialog or a toast a
    // library shows is shown by the container (ShowThrough).
    bool SpecialCall(HleCall& call, JNIEnv* env, const MethodRef& ref, jobject object, const jvalue* values) {
        using Special = MethodRef::Special;
        if (env->ExceptionCheck()) {
            return false;
        }
        switch (ref.special) {
            case Special::kPost:
            case Special::kPostDelayed:
                if (!pacing::PanelOutruns() || !IsA(env, object, "android/view/Choreographer") ||
                    !pacing::PostJavaFrame(env, object, values[0].l,
                                           ref.special == Special::kPostDelayed ? values[1].j : 0)) {
                    return false;
                }
                call.Return(0);
                return true;
            case Special::kRemove:
                // The platform may have it too, from before the panel's change.
                pacing::RemoveJavaFrame(env, values[0].l);
                return false;
            case Special::kRate: {
                if (!IsA(env, object, "android/view/Display") && !IsA(env, object, "android/view/Display$Mode")) {
                    return false;
                }
                const jfloat rate = env->CallFloatMethod(object, ref.method);
                if (env->ExceptionCheck()) {
                    call.Return(0);
                    return true;
                }
                call.Return(std::bit_cast<std::uint32_t>(pacing::ReportedRate(rate)));
                return true;
            }
            case Special::kShow: {
                // What it throws stays pending for the guest, as show()'s would.
                jvalue receiver{};
                receiver.l = object;
                env->CallStaticVoidMethodA(ui_class, ref.instead, &receiver);
                call.Return(0);
                return true;
            }
            case Special::kPending:  // a static method, see CallThrough
            case Special::kNo:
                break;
        }
        return false;
    }

    // `family` is 0 for an instance call, 1 for nonvirtual, 2 for static; `form`
    // is 0 for the plain varargs entry point, 1 for V (va_list) and 2 for A
    // (jvalue array).
    void CallThrough(HleCall& call, char result, int form, int family) {
        JNIEnv* env = HostEnv();
        jobject object = nullptr;
        jobject type = nullptr;
        std::uint32_t method_id = 0;
        std::size_t first_word = 3;
        if (family == 2) {
            type = Resolve(call.Arg(1));
            method_id = call.Arg(2);
        } else if (family == 1) {
            object = Resolve(call.Arg(1));
            type = Resolve(call.Arg(2));
            method_id = call.Arg(3);
            first_word = 4;
        } else {
            object = Resolve(call.Arg(1));
            method_id = call.Arg(2);
        }
        if (method_id == 0 || method_id > method_refs.size()) {
            ARMBAT_LOG_ERROR("Armbat",
                                "jni: call with method id %u of %zu", method_id,
                                method_refs.size());
            call.Return(0);
            return;
        }
        const MethodRef& ref = method_refs[method_id - 1];
        if (ref.method == nullptr || (family != 0 && type == nullptr) || (family != 2 && object == nullptr)) {
            ARMBAT_LOG_ERROR("Armbat",
                                "jni: call %s on null receiver (family=%d)", ref.signature.c_str(),
                                family);
            call.Return(0);
            return;
        }
        GuestArguments arguments{call};
        arguments.word = first_word;
        if (form != 0) {
            arguments.from_memory = true;
            arguments.jvalue = form == 2;
            arguments.address = call.Arg(static_cast<std::size_t>(first_word));
        }
        JavaArguments values(ref.parameters.size());
        if (!ref.parsed || !ReadArguments(ref.parameters, arguments, values.data())) {
            call.Return(0);
            return;
        }
        const char* const result_descriptor = ref.ResultDescriptor();
        // The null-object diagnostic names the method it came from, and says
        // whether the framework threw something the guest then had to deal with.
        // A null answer from the guest's own file reader is silent to the
        // caller, so name the file that was asked for.
        if (ref.is_get_file_data) {
            if (values.size() == 1 && values[0].l != nullptr) {
                if (LogAllowed("getfiledata", 80)) {
                    const std::string path = StringOf(env, static_cast<jstring>(values[0].l));
                    ARMBAT_LOG_INFO("Armbat",
                                        "jni: getFileDataBytes \"%s\"", path.c_str());
                }
            } else if (LogAllowed("getfiledata-null", 8)) {
                ARMBAT_LOG_INFO("Armbat",
                                    "jni: getFileDataBytes with a null name: lr=0x%08x r0=0x%08x "
                                    "r1=0x%08x r2=0x%08x r3=0x%08x",
                                    current_env_lr, call.Machine().Reg(0), call.Machine().Reg(1),
                                    call.Machine().Reg(2), call.Machine().Reg(3));
            }
        }
        if (ref.special != MethodRef::Special::kNo && family == 0 &&
            SpecialCall(call, env, ref, object, values.data())) {
            return;
        }
        const bool pending = ref.special == MethodRef::Special::kPending;
        const MethodRef* const previous = current_call;
        current_call = &ref;
        InvokeCall(call, ref.returns, family == 2, family == 1, object, pending ? pending_class : type,
                   pending ? ref.instead : ref.method,
                   values.size() == 0 ? nullptr : values.data(), result_descriptor);
        current_call = previous;
        TraceCall(env, call, ref, values, ref.returns, result_descriptor);
    }

    // Debug switch debug.armbat.jnicalls: the Java methods guest code calls,
    // their String and number arguments and what each answered, for a guest that waits on
    // Java without saying for what (Critical Ops polls something every frame
    // after its asset-pack queries, and Unity passes each web request's URL to
    // getNetworkProxySettings). The value is a comma list of method-name
    // substrings, or 1 for every method; each method is logged 40 times, so a
    // per-frame poll shows its pattern without using up the rest.
    void TraceCall(JNIEnv* env, HleCall& call, const MethodRef& ref,
                   const JavaArguments& values, char returns,
                   const char* result_descriptor) {
        static const std::string filter = LogSwitch("debug.armbat.jnicalls");
        if (filter.empty() || filter == "0" || !TraceMatches(filter, ref.name) ||
            !LogAllowed(("jnicall-" + ref.name + ref.signature).c_str(), 40)) {
            return;
        }
        const std::uint32_t r0 = call.Machine().Reg(0);
        std::string answer;
        if (returns == 'V') {
            answer = "void";
        } else if (returns == 'J' || returns == 'D') {
            char text[48];
            std::snprintf(text, sizeof(text), "0x%08x%08x", call.Machine().Reg(1), r0);
            answer = text;
        } else if (returns == 'L' || returns == '[') {
            if (r0 == 0) {
                answer = "null";
            } else if (result_descriptor != nullptr &&
                       std::strcmp(result_descriptor, "Ljava/lang/String;") == 0) {
                std::string text = StringOf(env, static_cast<jstring>(Resolve(r0)));
                if (text.size() > 200) {
                    text.resize(200);
                    text += "...";
                }
                answer = "\"" + text + "\"";
            } else {
                answer = "object #" + std::to_string(r0);
            }
        } else {
            answer = std::to_string(static_cast<std::int32_t>(r0));
        }
        ARMBAT_LOG_INFO("Armbat", "jni call: %s%s%s at 0x%08x -> %s", ref.name.c_str(),
                        ref.signature.c_str(), PlainArguments(env, ref.signature, values).c_str(),
                        current_env_lr, answer.c_str());
    }

    // The String, boolean and integer arguments of one call as
    // ` ("a", true, 3)`, in parameter order; objects, arrays and floats are left
    // out, so the line stays short (setGameState's isLoading flag shows when a
    // Unity game thinks it is loading). Empty when there are none.
    static std::string PlainArguments(JNIEnv* env, const std::string& signature,
                                      const JavaArguments& values) {
        static const std::string kString = "Ljava/lang/String;";
        std::string text;
        std::size_t at = signature.find('(');
        if (at == std::string::npos) {
            return text;
        }
        ++at;
        for (std::size_t index = 0; index < values.size() && at < signature.size() &&
                                    signature[at] != ')';
             ++index) {
            const std::size_t start = at;
            while (at < signature.size() && signature[at] == '[') {
                ++at;
            }
            if (at < signature.size() && signature[at] == 'L') {
                at = signature.find(';', at);
                if (at == std::string::npos) {
                    break;
                }
            }
            ++at;
            std::string value;
            if (at - start == 1) {
                switch (signature[start]) {
                    case 'Z': value = values[index].z != JNI_FALSE ? "true" : "false"; break;
                    case 'B': value = std::to_string(values[index].b); break;
                    case 'C': value = std::to_string(values[index].c); break;
                    case 'S': value = std::to_string(values[index].s); break;
                    case 'I': value = std::to_string(values[index].i); break;
                    case 'J': value = std::to_string(static_cast<long long>(values[index].j)); break;
                    default: continue;
                }
            } else if (signature.compare(start, at - start, kString) == 0) {
                value = values[index].l == nullptr
                            ? "null"
                            : "\"" + StringOf(env, static_cast<jstring>(values[index].l)) + "\"";
                if (value.size() > 200) {
                    value.resize(200);
                    value += "...";
                }
            } else {
                continue;
            }
            text += text.empty() ? " (" : ", ";
            text += value;
        }
        if (!text.empty()) {
            text += ")";
        }
        return text;
    }

    static bool TraceMatches(const std::string& filter, const std::string& name) {
        if (filter == "1") {
            return true;
        }
        std::size_t start = 0;
        while (start < filter.size()) {
            const std::size_t end = std::min(filter.find(',', start), filter.size());
            if (end > start && name.find(filter.substr(start, end - start)) != std::string::npos) {
                return true;
            }
            start = end + 1;
        }
        return false;
    }

    // Reads or writes one field. The field id carries the signature, so all
    // four families (instance/static, get/set) go through this one path.
    // NewObject has the same three shapes as the call family: the plain entry
    // point takes its arguments in registers, V a va_list and A a jvalue array.
    // All three end in the host's NewObjectA, because a guest va_list cannot be
    // forwarded to a host variadic function.
    void NewObjectThrough(HleCall& call, int form) {
        JNIEnv* env = HostEnv();
        const jclass type = static_cast<jclass>(Resolve(call.Arg(1)));
        const std::uint32_t method_id = call.Arg(2);
        if (type == nullptr || method_id == 0 || method_id > method_refs.size()) {
            ARMBAT_LOG_ERROR("Armbat",
                                "jni: NewObject with constructor id %u of %zu", method_id,
                                method_refs.size());
            call.Return(0);
            return;
        }
        const MethodRef& ref = method_refs[method_id - 1];
        if (ref.method == nullptr) {
            call.Return(0);
            return;
        }
        GuestArguments arguments{call};
        arguments.word = 3;
        if (form != 0) {
            arguments.from_memory = true;
            arguments.jvalue = form == 2;
            arguments.address = call.Arg(3);
        }
        JavaArguments values(ref.parameters.size());
        if (!ref.parsed || !ReadArguments(ref.parameters, arguments, values.data())) {
            call.Return(0);
            return;
        }
        const MethodRef* const previous = current_call;
        current_call = &ref;
        const jobject created =
            env->NewObjectA(type, ref.method, values.size() == 0 ? nullptr : values.data());
        current_call = previous;
        call.Return(Handle(env, created));
    }

    void FieldThrough(HleCall& call, bool is_static, bool is_set) {
        JNIEnv* env = HostEnv();
        jobject object = nullptr;
        jobject type = nullptr;
        std::uint32_t id = 0;
        if (is_static) {
            type = Resolve(call.Arg(1));
            id = call.Arg(2);
        } else {
            object = Resolve(call.Arg(1));
            id = call.Arg(2);
        }
        if (id == 0 || id > field_refs.size()) {
            call.Return(0);
            return;
        }
        const FieldRef& ref = field_refs[id - 1];
        // A null receiver is what a failed call upstream leaves behind; the
        // host would dereference it, so answer with zero instead.
        if (ref.field == nullptr || (is_static ? type == nullptr : object == nullptr)) {
            ARMBAT_LOG_ERROR("Armbat",
                                "jni: field %s on null receiver (static=%d)", ref.signature.c_str(),
                                is_static ? 1 : 0);
            call.Return(0);
            return;
        }
        const jclass cls = static_cast<jclass>(type);
        const char kind = ref.signature.empty() ? 'I' : ref.signature[0];

        if (is_set) {
            switch (kind) {
                case 'Z': {
                    const jboolean v = call.Arg(3) != 0 ? JNI_TRUE : JNI_FALSE;
                    if (is_static) env->SetStaticBooleanField(cls, ref.field, v);
                    else env->SetBooleanField(object, ref.field, v);
                    break;
                }
                case 'B': {
                    const jbyte v = static_cast<jbyte>(call.Arg(3));
                    if (is_static) env->SetStaticByteField(cls, ref.field, v);
                    else env->SetByteField(object, ref.field, v);
                    break;
                }
                case 'C': {
                    const jchar v = static_cast<jchar>(call.Arg(3));
                    if (is_static) env->SetStaticCharField(cls, ref.field, v);
                    else env->SetCharField(object, ref.field, v);
                    break;
                }
                case 'S': {
                    const jshort v = static_cast<jshort>(call.Arg(3));
                    if (is_static) env->SetStaticShortField(cls, ref.field, v);
                    else env->SetShortField(object, ref.field, v);
                    break;
                }
                case 'I': {
                    const jint v = static_cast<jint>(call.Arg(3));
                    if (is_static) env->SetStaticIntField(cls, ref.field, v);
                    else env->SetIntField(object, ref.field, v);
                    break;
                }
                case 'J': {
                    // env, receiver and field id already fill r0-r3, so AAPCS
                    // has no even register pair left for the value: it arrives
                    // in the first two stack slots, r3 being padding.
                    const jlong v = static_cast<jlong>(
                        (static_cast<std::uint64_t>(call.Arg(5)) << 32) | call.Arg(4));
                    if (is_static) env->SetStaticLongField(cls, ref.field, v);
                    else env->SetLongField(object, ref.field, v);
                    break;
                }
                case 'F': {
                    jfloat v = 0;
                    const std::uint32_t bits = call.Arg(3);
                    std::memcpy(&v, &bits, sizeof(bits));
                    if (is_static) env->SetStaticFloatField(cls, ref.field, v);
                    else env->SetFloatField(object, ref.field, v);
                    break;
                }
                case 'D': {
                    jdouble v = 0;
                    const std::uint64_t bits = (static_cast<std::uint64_t>(call.Arg(5)) << 32) |
                                               call.Arg(4);
                    std::memcpy(&v, &bits, sizeof(bits));
                    if (is_static) env->SetStaticDoubleField(cls, ref.field, v);
                    else env->SetDoubleField(object, ref.field, v);
                    break;
                }
                default: {
                    jobject v = Resolve(call.Arg(3));
                    if (is_static) env->SetStaticObjectField(cls, ref.field, v);
                    else env->SetObjectField(object, ref.field, v);
                    break;
                }
            }
            call.Return(0);
            return;
        }

        switch (kind) {
            case 'Z': {
                const jboolean v = is_static ? env->GetStaticBooleanField(cls, ref.field)
                                             : env->GetBooleanField(object, ref.field);
                call.Return(v != JNI_FALSE ? 1 : 0);
                break;
            }
            case 'B': {
                const jbyte v = is_static ? env->GetStaticByteField(cls, ref.field)
                                          : env->GetByteField(object, ref.field);
                call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(v)));
                break;
            }
            case 'C': {
                const jchar v = is_static ? env->GetStaticCharField(cls, ref.field)
                                          : env->GetCharField(object, ref.field);
                call.Return(v);
                break;
            }
            case 'S': {
                const jshort v = is_static ? env->GetStaticShortField(cls, ref.field)
                                           : env->GetShortField(object, ref.field);
                call.Return(static_cast<std::uint32_t>(static_cast<std::int32_t>(v)));
                break;
            }
            case 'I': {
                const jint v = is_static ? env->GetStaticIntField(cls, ref.field)
                                         : env->GetIntField(object, ref.field);
                call.Return(static_cast<std::uint32_t>(v));
                break;
            }
            case 'J': {
                const jlong v = is_static ? env->GetStaticLongField(cls, ref.field)
                                          : env->GetLongField(object, ref.field);
                call.ReturnPair(static_cast<std::uint32_t>(v),
                                static_cast<std::uint32_t>(static_cast<std::uint64_t>(v) >> 32));
                break;
            }
            case 'F': {
                const jfloat v = is_static ? env->GetStaticFloatField(cls, ref.field)
                                           : env->GetFloatField(object, ref.field);
                std::uint32_t bits = 0;
                std::memcpy(&bits, &v, sizeof(bits));
                call.Return(bits);
                break;
            }
            case 'D': {
                const jdouble v = is_static ? env->GetStaticDoubleField(cls, ref.field)
                                            : env->GetDoubleField(object, ref.field);
                std::uint64_t bits = 0;
                std::memcpy(&bits, &v, sizeof(bits));
                call.ReturnPair(static_cast<std::uint32_t>(bits),
                                static_cast<std::uint32_t>(bits >> 32));
                break;
            }
            default: {
                jobject v = is_static ? env->GetStaticObjectField(cls, ref.field)
                                      : env->GetObjectField(object, ref.field);
                call.Return(Handle(env, v, ArrayBytesOf(env, v, ref.signature.c_str())));
                break;
            }
        }
    }

    // Name of a JNIEnv entry by the number the guest calls it with. A slot with
    // no handler answers null for every request, and the bare number leaves the
    // reader guessing which platform call just disappeared.
    static const char* EnvName(std::size_t index) {
        static const std::array<const char*, kJniTableSize> names = [] {
            std::array<const char*, kJniTableSize> table{};
#include "jni_env_names.inc"
            return table;
        }();
        return index < names.size() ? names[index] : nullptr;
    }

    bool HandleSvc(std::uint32_t svc, A32Machine& machine_ref) {
        if (svc >= kJniVmBase && svc < kJniVmBase + vm_calls.size()) {
            HleCall call(machine_ref, arena);
            const std::size_t index = svc - kJniVmBase;
            if (vm_calls[index]) {
                vm_calls[index](call);
            } else {
                call.Return(0);
            }
            return true;
        }
        if (svc < kJniEnvBase || svc >= kJniEnvBase + kJniTableSize) {
            return false;
        }
        const std::size_t index = svc - kJniEnvBase;
        // A throwable left pending by the previous call cannot cross into this
        // one: every entry point except the four that inspect the exception
        // aborts under CheckJNI. See DropPendingException. The entries the JNI
        // specification allows with an exception pending (frames, reference
        // deletes, releases, MonitorExit) keep it instead: the guest's handler
        // typically pushes a frame before ExceptionOccurred, and dropping the
        // throwable there handed Unity a null exception, which it rethrew and
        // then trapped on.
        //
        // The environment is looked up once for the whole call: HostEnv answers
        // it to everything below until the scope ends.
        struct EnvScope {
            JNIEnv* const outer = std::exchange(t_call_env, nullptr);
            JNIEnv* const env = t_call_env = HostEnv();
            ~EnvScope() { t_call_env = outer; }
        } const scope;
        jthrowable held = nullptr;
        if (SafeWithPendingException(index)) {
            held = HoldPendingException(scope.env);
        } else if (index != JNI_IDX(ExceptionCheck) && index != JNI_IDX(ExceptionOccurred) &&
                   index != JNI_IDX(ExceptionDescribe) && index != JNI_IDX(ExceptionClear) &&
                   scope.env->ExceptionCheck()) {
            char context[48];
            std::snprintf(context, sizeof(context), "before call #%zu", index);
            DropPendingException(scope.env, context);
        }
        const std::uint32_t return_address = machine_ref.Reg(14);
        current_env_index = index;
        current_env_lr = return_address;
        // Both budgets, and the history list's own limit, are checked inside;
        // the check is three relaxed loads. The byte budget is the one an image
        // loader trips: it keeps its reference count low and its arrays huge.
        TrimLocalRefs();
        HleCall call(machine_ref, arena);
        if (!seen[index].load(std::memory_order_relaxed) && !seen[index].exchange(true)) {
            ARMBAT_LOG_INFO("Armbat",
                                "env call #%zu tid=%d r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x", index,
                                ::gettid(), machine_ref.Reg(0), machine_ref.Reg(1),
                                machine_ref.Reg(2), machine_ref.Reg(3));
        }
        {
            // The ring keeps the call's table index and the pc; the name is
            // rendered only if a hang report asks for it. Formatting a string
            // here ran on every JNI call the guest made, and asset loading makes
            // tens of thousands of them.
            imports.RecordJniCall(static_cast<std::uint32_t>(index), return_address);
        }
        if (index < jni_calls.size() && jni_calls[index]) {
            // The guest may be about to hand control to Java: what it wrote into
            // a mirrored direct buffer has to be there before Java reads it.
            // What Java wrote has to be in the mirror before the guest reads on.
            // A static field runs nothing of Java's, but threads tell each other
            // by one that a buffer is ready: one look, on the right side of it.
            const bool enters = EntersJava(index);
            const bool reads_static =
                index >= JNI_IDX(GetStaticObjectField) && index <= JNI_IDX(GetStaticDoubleField);
            const bool writes_static =
                index >= JNI_IDX(SetStaticObjectField) && index <= JNI_IDX(SetStaticDoubleField);
            if (enters && !reads_static) {
                SyncDirectBuffers(true);
            }
            jni_calls[index](call);
            if (index != JNI_IDX(GetDirectBufferAddress)) {
                t_last_pass = 0;
            }
            if (enters && !writes_static) {
                SyncDirectBuffers(reads_static);
            }
        } else {
            if (!warned[index].exchange(true)) {
                // The entry answers 0 to everything the guest asks, which looks
                // like missing platform data rather than a gap in the bridge;
                // name it so a missing entry is readable straight from a log.
                const char* entry = EnvName(index);
                Log("jni: unimplemented JNIEnv entry #" + std::to_string(index) +
                    (entry != nullptr ? std::string(" (") + entry + ")" : std::string(" (?)")) +
                    " answers 0");
            }
            call.Return(0);
        }
        if (held != nullptr) {
            RestoreHeldException(scope.env, held);
        }
        return true;
    }

    // ---- registration ------------------------------------------------------

    std::string RegisterExports(JNIEnv* env, jobject class_loader) {
        this->loader = env->NewGlobalRef(class_loader);
        env->GetJavaVM(&g_vm);
        pacing::PaceJavaSwaps(env);

        std::vector<GuestContainer::GuestExport> exports;
        for (const LoadedLibrary& library : container.Modules().Libraries()) {
            for (const auto& [symbol, address] : container.Loader().Exports(library)) {
                exports.push_back(GuestContainer::GuestExport{symbol, address});
            }
        }
        // The bionic path maps libraries with the guest's own linker, so they
        // never appear in the HLE module list. The container resolved their
        // Java_* entry points with dlsym and hands them over here.
        const std::vector<GuestContainer::GuestExport>& bionic = container.BionicExports();
        exports.insert(exports.end(), bionic.begin(), bionic.end());
        return BindExports(env, exports);
    }

    // Binds each Java_* entry point to the native method of the archive's
    // class it names, through the class loader RegisterExports was given.
    std::string BindExports(JNIEnv* env, const std::vector<GuestContainer::GuestExport>& exports) {
        jclass class_class = env->FindClass("java/lang/Class");
        jclass method_class = env->FindClass("java/lang/reflect/Method");
        jmethodID get_methods = env->GetMethodID(class_class, "getDeclaredMethods",
                                                 "()[Ljava/lang/reflect/Method;");
        jmethodID method_get_name =
            env->GetMethodID(method_class, "getName", "()Ljava/lang/String;");
        jmethodID method_modifiers = env->GetMethodID(method_class, "getModifiers", "()I");
        jmethodID method_return = env->GetMethodID(method_class, "getReturnType", "()Ljava/lang/Class;");
        jmethodID method_params =
            env->GetMethodID(method_class, "getParameterTypes", "()[Ljava/lang/Class;");
        jmethodID class_name = env->GetMethodID(class_class, "getName", "()Ljava/lang/String;");

        std::string report;
        std::size_t registered = 0;
        std::size_t skipped = 0;

        // A library's JNI_OnLoad may already have registered natives and sealed
        // the region again before this sweep runs, so it has to be unsealed for
        // the whole walk and sealed once at the end.
        UnsealTrampolines();

        std::unordered_map<std::string, jclass> classes;
        // Dex files of the archive, read only when reflection fails on a class.
        std::vector<std::vector<std::uint8_t>> dex_files;
        bool dex_read = false;
        std::set<std::string> unlisted_classes;
        auto dex_signatures = [&](const std::string& descriptor,
                                  const std::string& name) -> std::vector<std::string> {
            const GuestApk* apk = container.Apk();
            if (!dex_read && apk != nullptr) {
                for (const GuestApk::Entry& entry : apk->Entries()) {
                    const std::string& file = entry.name;
                    const bool dex = file.rfind("classes", 0) == 0 && file.size() >= 11 &&
                                     file.compare(file.size() - 4, 4, ".dex") == 0 &&
                                     std::all_of(file.begin() + 7, file.end() - 4, [](char c) {
                                         return c >= '0' && c <= '9';
                                     });
                    std::vector<std::uint8_t> bytes;
                    std::string error;
                    if (dex && apk->Read(file, &bytes, &error)) {
                        dex_files.push_back(std::move(bytes));
                    }
                }
            }
            dex_read = true;
            for (const std::vector<std::uint8_t>& dex : dex_files) {
                std::vector<std::string> found = DexNativeSignatures(dex, descriptor, name);
                if (!found.empty()) {
                    return found;
                }
            }
            return {};
        };
        // One Java_* entry point. It can come from a library the HLE loader
        // mapped or - on the bionic path - from a library the guest's own
        // linker loaded, which is why the source is a plain (symbol, address).
        auto consider = [&](const std::string& symbol, std::uint32_t address) {
            if (symbol.rfind("Java_", 0) != 0) {
                return;
            }
            std::vector<std::string> segments;
            std::optional<std::string> wanted_signature;
            if (!SplitJavaSymbol(symbol, &segments, &wanted_signature)) {
                return;
            }
            if (segments.size() < 2) {
                return;
            }

            // The class part may contain underscores, so try the longest split
            // first and keep the first class the loader knows.
            jclass type = nullptr;
            std::string type_name;
            std::string native_name;
            for (std::size_t split = segments.size() - 1; split >= 1; --split) {
                std::string candidate;
                for (std::size_t i = 0; i < split; ++i) {
                    if (i != 0) {
                        candidate += '/';
                    }
                    candidate += segments[i];
                }
                const std::string descriptor = "L" + candidate + ";";
                const auto known = classes.find(descriptor);
                if (known != classes.end()) {
                    type = known->second;
                    type_name = descriptor;
                } else {
                    jclass found = GuestClass(descriptor, loader);
                    classes.emplace(descriptor, found);
                    if (found != nullptr) {
                        type = found;
                        type_name = descriptor;
                    }
                }
                if (type != nullptr) {
                    native_name = segments[split];
                    break;
                }
                if (split == 1) {
                    break;
                }
            }
            if (type == nullptr) {
                ++skipped;
                return;
            }

            // A name can cover several methods: one plain Java method and one
            // native, or several native overloads. RegisterNatives only accepts
            // native methods, so the candidates are filtered by ACC_NATIVE; a
            // mangled argument signature in the symbol then selects the exact
            // overload. A short name that still matches more than one native
            // method binds all of them, which is what dlsym does per method.
            std::vector<std::string> signatures;
            jobjectArray methods =
                static_cast<jobjectArray>(env->CallObjectMethod(type, get_methods));
            if (env->ExceptionCheck()) {
                // getDeclaredMethods resolves every type every method of the
                // class names, and one missing type fails the whole list. The
                // dex still has the signatures, which is all RegisterNatives
                // compares. Nothing may stay pending: the next call aborts.
                const std::string thrown = PendingException(env);
                env->ExceptionClear();
                methods = nullptr;
                for (std::string& found : dex_signatures(type_name, native_name)) {
                    const std::size_t close = found.find(')');
                    if (!wanted_signature ||
                        found.substr(1, close == std::string::npos ? 0 : close - 1) ==
                            wanted_signature) {
                        signatures.push_back(std::move(found));
                    }
                }
                if (unlisted_classes.insert(type_name).second) {
                    ARMBAT_LOG_WARN("Armbat",
                                    "jni: reflection cannot list %s (%s); its natives are bound "
                                    "from the dex",
                                    type_name.c_str(), thrown.c_str());
                }
            }
            const jsize count = methods != nullptr ? env->GetArrayLength(methods) : 0;
            for (jsize i = 0; i < count; ++i) {
                jobject item = env->GetObjectArrayElement(methods, i);
                jstring name = static_cast<jstring>(env->CallObjectMethod(item, method_get_name));
                const bool named = StringOf(env, name) == native_name;
                env->DeleteLocalRef(name);
                if (!named) {
                    env->DeleteLocalRef(item);
                    continue;
                }
                if ((env->CallIntMethod(item, method_modifiers) & 0x0100) == 0) {
                    env->DeleteLocalRef(item);
                    continue;
                }
                std::string found =
                    SignatureOf(env, item, method_return, method_params, class_name);
                env->DeleteLocalRef(item);
                const std::size_t close = found.find(')');
                if (wanted_signature &&
                    found.substr(1, close == std::string::npos ? 0 : close - 1) !=
                        wanted_signature) {
                    continue;
                }
                signatures.push_back(std::move(found));
            }
            if (methods != nullptr) {
                env->DeleteLocalRef(methods);
            }
            if (signatures.empty()) {
                ++skipped;
                return;
            }

            for (const std::string& signature : signatures) {
                if (IsBound(env, type, native_name, signature)) {
                    continue;
                }
                natives.push_back(NativeMethod{address, signature, symbol});
                const std::uint32_t id = static_cast<std::uint32_t>(natives.size() - 1);
                void* trampoline = MakeTrampoline(id);
                if (trampoline == nullptr) {
                    report += "no trampoline for " + symbol + "\n";
                    natives.pop_back();
                    continue;
                }
                JNINativeMethod entry{const_cast<char*>(native_name.c_str()),
                                      const_cast<char*>(signature.c_str()), trampoline};
                if (env->RegisterNatives(type, &entry, 1) != JNI_OK) {
                    env->ExceptionClear();
                    ++skipped;
                    continue;
                }
                MarkBound(env, type, native_name, signature);
                ++registered;
            }
            (void)type_name;
        };

        for (const GuestContainer::GuestExport& entry : exports) {
            consider(entry.symbol, entry.address);
        }

        // The Java caller runs under CheckJNI: an exception a lookup above left
        // behind would abort its very next JNI call.
        DropPendingException(env, "after native registration");
        SealTrampolines();
        report += "natives: " + std::to_string(registered) + " registered, " +
                  std::to_string(skipped) + " skipped\n";
        return report;
    }

    static std::string SignatureOf(JNIEnv* env, jobject method, jmethodID method_return,
                                   jmethodID method_params, jmethodID class_name) {
        std::string signature = "(";
        jobjectArray params =
            static_cast<jobjectArray>(env->CallObjectMethod(method, method_params));
        const jsize count = params != nullptr ? env->GetArrayLength(params) : 0;
        for (jsize i = 0; i < count; ++i) {
            jobject type = env->GetObjectArrayElement(params, i);
            signature += DescriptorOf(env, type, class_name);
            env->DeleteLocalRef(type);
        }
        if (params != nullptr) {
            env->DeleteLocalRef(params);
        }
        signature += ")";
        jobject result = env->CallObjectMethod(method, method_return);
        signature += DescriptorOf(env, result, class_name);
        if (result != nullptr) {
            env->DeleteLocalRef(result);
        }
        return signature;
    }

    static std::string DescriptorOf(JNIEnv* env, jobject type, jmethodID class_name) {
        jstring name = static_cast<jstring>(env->CallObjectMethod(type, class_name));
        const std::string text = StringOf(env, name);
        env->DeleteLocalRef(name);
        if (text == "int") return "I";
        if (text == "long") return "J";
        if (text == "boolean") return "Z";
        if (text == "byte") return "B";
        if (text == "char") return "C";
        if (text == "short") return "S";
        if (text == "float") return "F";
        if (text == "double") return "D";
        if (text == "void") return "V";
        if (!text.empty() && text[0] == '[') {
            std::string array = text;
            std::replace(array.begin(), array.end(), '.', '/');
            return array;
        }
        std::string object = text;
        std::replace(object.begin(), object.end(), '.', '/');
        return "L" + object + ";";
    }

};

JniBridge::Impl* JniBridge::Impl::current = nullptr;

namespace {

// A platform thread -- every ART thread, the engine's own included -- holds
// host registers, a host stack and host TLS, and none of them can carry an
// ARM frame. Such a call gets a guest context on that same thread, so the
// Java methods the guest calls back into still run where Android expects
// them. A call that arrives from a guest thread (a Java method the guest
// called, coming back in) nests on that thread's machine: it is executing
// there and cannot be handed to anybody else. False when every context is
// lent to a live platform thread.
bool RunGuestHere(GuestContainer& container, std::uint32_t entry,
                  const std::vector<std::uint32_t>& args, std::uint32_t* r0, std::uint32_t* r1) {
    A32Machine* const current = CurrentGuestMachine();
    if (current == nullptr) {
        return container.RunOnGuestThread(entry, args, r0, r1);
    }
    if (current->Executing()) {
        current->CallNested(entry, args);
    } else {
        current->CallFunction(entry, args);
    }
    *r0 = current->Reg(0);
    *r1 = current->Reg(1);
    return true;
}

}  // namespace

std::uint64_t JniBridge::Impl::ArmBatNativeDispatch(std::uint64_t* frame,
                                                    std::uint64_t* stack_args, std::uint32_t id) {
    return current->Dispatch(frame, stack_args, id);
}

std::uint64_t JniBridge::Impl::Dispatch(std::uint64_t* frame, std::uint64_t* stack_args,
                                        std::uint32_t id) {
    if (id >= natives.size()) {
        return 0;
    }
    NativeMethod& method = natives[id];
    // Which natives the guest is asked to run, once each: an input or
    // lifecycle callback that never shows up here never reached the guest.
    if (!std::atomic_ref<bool>(method.called).exchange(true, std::memory_order_relaxed)) {
        ARMBAT_LOG_INFO("Armbat", "jni: first call of %s %s on tid %d", method.name.c_str(),
                        method.signature.c_str(), ::gettid());
    }
    JNIEnv* env = HostEnv();
    if (env == nullptr) {
        return 0;
    }

    // ART reads a reference the native returns only after this function is gone,
    // so that one handle is released by the next native call on this thread,
    // and those of threads that exited since by whichever call comes next.
    const PendingRef deferred = g_deferred_return.pending.ref;
    g_deferred_return.pending = OwnedRef{};
    ReleaseRef(deferred.handle, deferred.guest_owned, deferred.generation);
    ReleaseOrphanedReturns();
    // A GL binding releases every handle when its call returns, so the live
    // count never nears the budget while the history list grows by an entry
    // per argument; this is where that list gets compacted (see TrimLocalRefs).
    TrimLocalRefs();

    // Everything this call hands the guest lives for exactly this call.
    const std::size_t frame_base = g_local_frames.size();
    g_local_frames.emplace_back();
    struct LocalFrame {
        Impl* self;
        std::size_t base;
        ~LocalFrame() { self->ReleaseLocalFrame(base); }
    } local_frame{this, frame_base};

    std::vector<std::uint32_t> args;
    args.push_back(env_pointer);
    // The first argument is the receiver, a reference the Java frame owns.
    args.push_back(Handle(env, reinterpret_cast<jobject>(frame[1]), 0, false));

    std::size_t x = 2;      // x0/x1 are env and this
    std::size_t d = 0;
    std::size_t stack = 0;

    const auto next_int = [&]() -> std::uint32_t {
        if (x < 8) {
            return static_cast<std::uint32_t>(frame[x++]);
        }
        return static_cast<std::uint32_t>(stack_args[stack++]);
    };
    const auto next_pointer = [&]() -> std::uintptr_t {
        if (x < 8) {
            return static_cast<std::uintptr_t>(frame[x++]);
        }
        return static_cast<std::uintptr_t>(stack_args[stack++]);
    };
    const auto next_double_bits = [&]() -> std::uint64_t {
        if (d < 8) {
            return frame[8 + d++];
        }
        return stack_args[stack++];
    };

    const std::string& signature = method.signature;
    // Everything read after the call has to be copied out first: the guest may
    // add natives of its own while this one runs (see the deque above).
    const std::uint32_t entry = method.entry;
    const std::size_t close = signature.find(')');
    const char returns = close != std::string::npos && close + 1 < signature.size()
                             ? signature[close + 1]
                             : 'V';
    std::size_t i = 1;  // skip '('
    while (i < signature.size() && signature[i] != ')') {
        const char type = signature[i];
        switch (type) {
        case 'L':
        case '[': {
            // ART hands a native method its real references, not guest handles:
            // an object argument has to be registered with Handle() so the
            // 32-bit guest can name it. Resolve() here looked up the host pointer
            // as if it were one of our handles and produced null, which is how
            // setUpBreakpad(String) kept receiving a null path.
            if (type == 'L') {
                while (i < signature.size() && signature[i] != ';') {
                    ++i;
                }
                ++i;
            } else {
                ++i;
                while (i < signature.size() && signature[i] == '[') {
                    ++i;
                }
                if (i < signature.size() && signature[i] == 'L') {
                    while (i < signature.size() && signature[i] != ';') {
                        ++i;
                    }
                    ++i;
                } else if (i < signature.size()) {
                    ++i;  // primitive element type of an array
                }
            }
            // ART's own reference from the native method's frame: not ours to
            // delete.
            args.push_back(Handle(env, reinterpret_cast<jobject>(next_pointer()), 0, false));
            break;
        }
        case 'F':
            args.push_back(static_cast<std::uint32_t>(next_double_bits()));
            ++i;
            break;
        case 'D': {
            const std::uint64_t bits = next_double_bits();
            if (args.size() % 2 != 0) {
                args.push_back(0);
            }
            args.push_back(static_cast<std::uint32_t>(bits));
            args.push_back(static_cast<std::uint32_t>(bits >> 32));
            ++i;
            break;
        }
        case 'J': {
            // On arm64 a long is one 64-bit x register, not two 32-bit words.
            const std::uint64_t value = next_pointer();
            if (args.size() % 2 != 0) {
                args.push_back(0);  // AAPCS wants 64-bit values on an even slot
            }
            args.push_back(static_cast<std::uint32_t>(value));
            args.push_back(static_cast<std::uint32_t>(value >> 32));
            ++i;
            break;
        }
        case 'Z':
            args.push_back(next_int() & 1u);
            ++i;
            break;
        case 'B':
            args.push_back(static_cast<std::uint32_t>(static_cast<std::int8_t>(next_int())));
            ++i;
            break;
        case 'C':
            args.push_back(next_int() & 0xFFFFu);
            ++i;
            break;
        case 'S':
            args.push_back(static_cast<std::uint32_t>(static_cast<std::int16_t>(next_int())));
            ++i;
            break;
        case 'I':
            args.push_back(next_int());
            ++i;
            break;
        default:
            ++i;
            break;
        }
    }

    std::uint32_t r0 = 0;
    std::uint32_t r1 = 0;
    SyncDirectBuffers(false);
    if (!RunGuestHere(container, entry, args, &r0, &r1)) {
        // Every context is lent to a live platform thread. The engine's own
        // machine is not an alternative: a second thread inside one Jit is what
        // Dynarmic asserts on, and the boot thread's stack and TLS cannot carry
        // this thread's frames anyway. The call is refused, and the Java side
        // sees the null/zero answer a native that ran out of threads would give.
        static std::atomic<int> refused{0};
        if (refused.fetch_add(1, std::memory_order_relaxed) < 8) {
            ARMBAT_LOG_ERROR("Armbat", "jni: no guest context for native 0x%08x %s", entry,
                                signature.c_str());
        }
        r0 = 0;
        r1 = 0;
    }

    // Java reads a direct buffer as soon as this method returns, so anything the
    // guest wrote into the arena copy has to be in Java's own memory by then.
    SyncDirectBuffers(true);

    // The guest answered in its own ABI: int in r0, long/double in r0:r1, an
    // object as one of our handles. ART, on the other side, wants a host jobject
    // in x0 and floating point in d0. Returning the raw r0 handed ART a small
    // handle where it expected a pointer.
    switch (returns) {
        case 'V':
            return 0;
        case 'L':
        case '[': {
            jobject result = Resolve(r0);
            if (result == nullptr) {
                static std::atomic<int> reported{0};
                if (r0 != 0 || reported.fetch_add(1) < 8) {
                    ARMBAT_LOG_WARN("Armbat",
                                        "jni: native 0x%08x %s returned r0=%u (null object)",
                                        entry, signature.c_str(), r0);
                }
            } else {
                DeferReturn(r0, frame_base);
            }
            return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(result));
        }
        case 'Z':
            return (r0 & 0xFFu) != 0 ? 1 : 0;
        case 'J':
        case 'D':
            return (static_cast<std::uint64_t>(r1) << 32) | r0;
        case 'F':
            return r0;  // the trampoline moves these bits into s0
        default:
            return r0;
    }
}

JniBridge::JniBridge(GuestContainer& container) : impl_(std::make_unique<Impl>(container)) {
    g_bridge.store(this, std::memory_order_release);
}

JniBridge::~JniBridge() {
    if (g_bridge.load(std::memory_order_acquire) == this) {
        g_bridge.store(nullptr, std::memory_order_release);
    }
    if (impl_->trampolines != nullptr) {
        munmap(impl_->trampolines, kTrampolineStride * kTrampolineCount);
        if (impl_->trampoline_writes != impl_->trampolines) {
            munmap(impl_->trampoline_writes, kTrampolineStride * kTrampolineCount);
        }
    }
}

JNIEnv* JniBridge::HostEnvironment() const { return HostEnv(); }

void JniBridge::DropGuestException(const char* where) {
    JNIEnv* env = HostEnv();
    if (env == nullptr) {
        return;
    }
    Impl::DropPendingException(env, where);
}

void JniBridge::ReleaseThreadReferences() { impl_->ReleaseThreadRefs(); }

void JniBridge::ShowThrough(JNIEnv* env, jclass ui) { impl_->ShowThrough(env, ui); }

void JniBridge::MakePendingThrough(JNIEnv* env, jclass maker) { impl_->MakePendingThrough(env, maker); }

jobject JniBridge::ResolveGuestObject(std::uint32_t handle) const { return impl_->Resolve(handle); }

std::uint32_t JniBridge::KeepObject(JNIEnv* env, jobject object) {
    return impl_->PersistentHandle(env, object);
}

std::uint32_t JniBridge::GuestObject(JNIEnv* env, jobject object) {
    return impl_->Handle(env, object);
}

bool JniBridge::CallGuest(std::uint32_t entry, const std::vector<std::uint32_t>& args,
                          std::uint32_t* result) {
    std::uint32_t high = 0;
    return RunGuestHere(impl_->container, entry, args, result, &high);
}

JniBridge* CurrentJniBridge() { return g_bridge.load(std::memory_order_acquire); }

bool JniBridge::Prepare(std::string* error) {
    if (!impl_->Prepare(error)) {
        return false;
    }
    const std::uint32_t env = impl_->env_pointer;
    A32Machine& machine = impl_->machine;
    Impl* self = impl_.get();
    machine.AddSvcHandler(
        [self](std::uint32_t svc, A32Machine& target) { return self->HandleSvc(svc, target); });
    (void)env;
    Impl::current = impl_.get();
    return true;
}

void JniBridge::UseVm(JNIEnv* env) { env->GetJavaVM(&g_vm); }

std::string JniBridge::RegisterExports(JNIEnv* env, jobject loader) {
    if (env == nullptr) {
        return "natives: no JNIEnv\n";
    }
    const std::lock_guard lock(impl_->mutex);
    return impl_->RegisterExports(env, loader);
}

std::string JniBridge::BindExports(JNIEnv* env,
                                   const std::vector<GuestContainer::GuestExport>& exports) {
    if (env == nullptr) {
        return "natives: no JNIEnv\n";
    }
    const std::lock_guard lock(impl_->mutex);
    if (impl_->loader == nullptr) {
        return "natives: the archive's class loader is not known yet\n";
    }
    return impl_->BindExports(env, exports);
}

std::string JniBridge::MemoryNote() const {
    std::size_t slots = 0;
    std::size_t free_slots = 0;
    std::size_t local_list = 0;
    std::size_t methods = 0;
    std::size_t fields = 0;
    {
        const std::lock_guard lock(impl_->refs_mutex);
        slots = impl_->refs.size();
        free_slots = impl_->free_refs.size();
        local_list = impl_->local_refs.size();
        methods = impl_->method_refs.size();
        fields = impl_->field_refs.size();
    }
    const std::lock_guard lock(impl_->mirrors_mutex);
    std::uint64_t bytes = 0;
    for (const Impl::DirectMirror& mirror : impl_->mirrors) {
        bytes += mirror.capacity;
    }
    return "mirrors=" + std::to_string(impl_->mirrors.size()) +
           " mirror_kib=" + std::to_string(bytes / 1024) + " ref_slots=" + std::to_string(slots) +
           " ref_free=" + std::to_string(free_slots) + " locals=" +
           std::to_string(impl_->local_ref_count.load(std::memory_order_relaxed)) +
           " local_list=" + std::to_string(local_list) + " methods=" + std::to_string(methods) +
           " fields=" + std::to_string(fields);
}

std::uint32_t JniBridge::GuestEnv() const { return impl_->env_pointer; }

std::uint32_t JniBridge::GuestVm() const { return impl_->vm_pointer; }

}  // namespace armbat

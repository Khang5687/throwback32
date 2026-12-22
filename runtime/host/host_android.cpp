// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Host build only (ARMBAT_HOST_BUILD): the bionic and liblog calls the runtime
// makes that glibc does not have. liblog writes one line per message to
// stderr, "<level>/<tag>(<tid>): <text>"; ARMBAT_HOST_LOGCAT=V|D|I|W|E|F|S
// sets the lowest level shown (default I). glibc has no fdsan: owner tags are
// a table here, set and read the way bionic's are, and a tag exchange that
// expects the wrong owner aborts as a fatal fdsan error does; no close checks
// them. The properties are a fixed table of what a device answers
// for the names the runtime and the guest ask about; every other name is
// unset, as on a device that lacks it.
#include <android/fdsan.h>
#include <android/log.h>
#include <sys/system_properties.h>

#include <unistd.h>

#include <map>
#include <mutex>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

struct prop_info {
    const char* name;
    const char* value;
};

namespace {

constexpr prop_info kProperties[] = {
    {"ro.build.version.sdk", "31"},
    {"ro.build.version.release", "12"},
    {"ro.build.version.codename", "REL"},
    {"ro.product.model", "Throwback32 host"},
    {"ro.product.manufacturer", "Throwback32"},
    {"ro.product.brand", "throwback32"},
    {"ro.product.device", "host"},
    {"ro.product.name", "host"},
    {"ro.hardware", "host"},
#if defined(__aarch64__)
    {"ro.product.cpu.abi", "arm64-v8a"},
#else
    {"ro.product.cpu.abi", "x86_64"},
#endif
};

int MinimumLevel() {
    static const int level = [] {
        const char* env = std::getenv("ARMBAT_HOST_LOGCAT");
        switch (env != nullptr ? env[0] : 'I') {
        case 'V': return static_cast<int>(ANDROID_LOG_VERBOSE);
        case 'D': return static_cast<int>(ANDROID_LOG_DEBUG);
        case 'W': return static_cast<int>(ANDROID_LOG_WARN);
        case 'E': return static_cast<int>(ANDROID_LOG_ERROR);
        case 'F': return static_cast<int>(ANDROID_LOG_FATAL);
        case 'S': return static_cast<int>(ANDROID_LOG_SILENT);
        default: return static_cast<int>(ANDROID_LOG_INFO);
        }
    }();
    return level;
}

char LevelLetter(int prio) {
    static constexpr char kLetters[] = "??VDIWEFS";
    return prio >= 0 && prio <= ANDROID_LOG_SILENT ? kLetters[prio] : '?';
}

int Write(int prio, const char* tag, const char* text) {
    if (prio < MinimumLevel()) {
        return 0;
    }
    // One fprintf per line keeps lines from two threads whole.
    std::fprintf(stderr, "%c/%s(%d): %s\n", LevelLetter(prio), tag != nullptr ? tag : "",
                 static_cast<int>(::gettid()), text != nullptr ? text : "");
    return 1;
}

int VWrite(int prio, const char* tag, const char* fmt, va_list ap) {
    if (prio < MinimumLevel()) {
        return 0;
    }
    va_list copy;
    va_copy(copy, ap);
    const int length = std::vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    std::string text(length > 0 ? static_cast<std::size_t>(length) : 0, '\0');
    if (length > 0) {
        std::vsnprintf(text.data(), text.size() + 1, fmt, ap);
    }
    return Write(prio, tag, text.c_str());
}

}  // namespace

extern "C" {

int __android_log_write(int prio, const char* tag, const char* text) {
    return Write(prio, tag, text);
}

int __android_log_print(int prio, const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int result = VWrite(prio, tag, fmt, ap);
    va_end(ap);
    return result;
}

int __android_log_vprint(int prio, const char* tag, const char* fmt, va_list ap) {
    return VWrite(prio, tag, fmt, ap);
}

void __android_log_assert(const char* cond, const char* tag, const char* fmt, ...) {
    if (fmt != nullptr) {
        va_list ap;
        va_start(ap, fmt);
        VWrite(ANDROID_LOG_FATAL, tag, fmt, ap);
        va_end(ap);
    } else {
        std::string text = "assertion failed";
        if (cond != nullptr) {
            text += ": ";
            text += cond;
        }
        Write(ANDROID_LOG_FATAL, tag, text.c_str());
    }
    std::abort();
}

int __android_log_buf_write(int, int prio, const char* tag, const char* text) {
    return Write(prio, tag, text);
}

int __android_log_buf_print(int, int prio, const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int result = VWrite(prio, tag, fmt, ap);
    va_end(ap);
    return result;
}

int __android_log_is_loggable(int prio, const char*, int default_prio) {
    const int floor = MinimumLevel() > default_prio ? MinimumLevel() : default_prio;
    return prio >= floor ? 1 : 0;
}

int __android_log_is_loggable_len(int prio, const char* tag, size_t, int default_prio) {
    return __android_log_is_loggable(prio, tag, default_prio);
}

namespace {

std::mutex g_owner_tags_mutex;
std::map<int, uint64_t> g_owner_tags;

}  // namespace

uint64_t android_fdsan_create_owner_tag(enum android_fdsan_owner_type type, uint64_t tag) {
    return (static_cast<uint64_t>(type) << 56) | (tag & ((uint64_t{1} << 56) - 1));
}

void android_fdsan_exchange_owner_tag(int fd, uint64_t expected_tag, uint64_t new_tag) {
    const std::lock_guard lock(g_owner_tags_mutex);
    const auto found = g_owner_tags.find(fd);
    const uint64_t current = found == g_owner_tags.end() ? 0 : found->second;
    if (current != expected_tag) {
        std::fprintf(stderr, "fdsan: failed to exchange ownership of fd %d: expected 0x%llx, "
                             "actually 0x%llx\n",
                     fd, static_cast<unsigned long long>(expected_tag),
                     static_cast<unsigned long long>(current));
        std::abort();
    }
    if (new_tag == 0) {
        g_owner_tags.erase(fd);
    } else {
        g_owner_tags[fd] = new_tag;
    }
}

uint64_t android_fdsan_get_owner_tag(int fd) {
    const std::lock_guard lock(g_owner_tags_mutex);
    const auto found = g_owner_tags.find(fd);
    return found == g_owner_tags.end() ? 0 : found->second;
}

const prop_info* __system_property_find(const char* name) {
    for (const prop_info& info : kProperties) {
        if (std::strcmp(info.name, name) == 0) {
            return &info;
        }
    }
    return nullptr;
}

void __system_property_read_callback(const prop_info* pi,
                                     void (*callback)(void* cookie, const char* name,
                                                      const char* value, uint32_t serial),
                                     void* cookie) {
    callback(cookie, pi->name, pi->value, 0);
}

int __system_property_foreach(void (*callback)(const prop_info* pi, void* cookie), void* cookie) {
    for (const prop_info& info : kProperties) {
        callback(&info, cookie);
    }
    return 0;
}

int __system_property_get(const char* name, char* value) {
    // Switches come from the environment: env debug.armbat.jitoff=200 throwback32-run ...
    if (std::strncmp(name, "debug.armbat.", 13) == 0) {
        if (const char* set = std::getenv(name); set != nullptr && std::strlen(set) < PROP_VALUE_MAX) {
            std::strcpy(value, set);
            return static_cast<int>(std::strlen(set));
        }
    }
    const prop_info* info = __system_property_find(name);
    if (info == nullptr) {
        value[0] = '\0';
        return 0;
    }
    const std::size_t length = std::strlen(info->value);
    std::memcpy(value, info->value, length + 1);
    return static_cast<int>(length);
}

uint32_t __system_property_serial(const prop_info*) {
    return 0;
}

}  // extern "C"

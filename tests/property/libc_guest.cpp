// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The small libraries put in front of the guest's own libc and libm
// (runtime/guest/{net,fastmem,fastmath,compat}.c), called in a real guest. What
// they replace is still there behind them: the guest's own function, asked the
// same thing, is the expected answer. No name is looked up: only addresses.
// Run with a cache folder and the bench folder (tb32-names.apk is any app).
#include "property.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "armbat/guest_arena.h"
#include "armbat/guest_container.h"
#include "armbat/hle.h"

namespace {

constexpr std::uint32_t kNow = 2;  // RTLD_NOW
constexpr std::uint32_t kDefault = 0xFFFFFFFFu;  // RTLD_DEFAULT of a 32-bit bionic
constexpr std::uint32_t kDataSize = 0x10000;

armbat::GuestContainer* g_container = nullptr;

struct Guest {
    std::uint32_t dlsym = 0;
    std::uint32_t dlerror = 0;
    std::uint32_t dlopen = 0;
    std::uint32_t errno_cell = 0;
    std::uint32_t data = 0;      // kDataSize bytes, and no memory after them
    std::uint32_t scratch = 0;   // names, hints, results
    std::uint32_t libc = 0;
    std::uint32_t net = 0;
    std::uint32_t mem = 0;
    std::uint32_t math = 0;

    std::uint64_t Call(std::uint32_t function, const std::vector<std::uint32_t>& words) {
        std::uint32_t low = 0;
        std::uint32_t high = 0;
        if (function == 0 || !g_container->RunOnGuestThread(function, words, &low, &high)) {
            std::printf("FAIL a guest call to 0x%x did not run\n", function);
            std::fflush(stdout);
            std::_Exit(1);
        }
        return static_cast<std::uint64_t>(high) << 32 | low;
    }
    std::uint32_t Word(std::uint32_t function, const std::vector<std::uint32_t>& words) {
        return static_cast<std::uint32_t>(Call(function, words));
    }
    template <typename T>
    T Get(std::uint32_t at) {
        T value{};
        std::memcpy(&value, g_container->Arena().Ptr(at), sizeof value);
        return value;
    }
    void Put(std::uint32_t at, const void* from, std::size_t size) {
        std::memcpy(g_container->Arena().Ptr(at), from, size);
    }
    std::uint32_t Text(std::uint32_t at, const std::string& text) {
        Put(at, text.c_str(), text.size() + 1);
        return at;
    }
    std::string TextAt(std::uint32_t at) {
        return at == 0 ? "(null)" : reinterpret_cast<const char*>(g_container->Arena().Ptr(at));
    }
    std::uint32_t Open(const std::string& path) {
        const std::uint32_t handle = Word(dlopen, {Text(scratch, path), kNow});
        if (handle == 0) {
            std::printf("FAIL dlopen %s: %s\n", path.c_str(), TextAt(Word(dlerror, {})).c_str());
            std::fflush(stdout);
            std::_Exit(1);
        }
        return handle;
    }
    std::uint32_t Find(std::uint32_t handle, const std::string& name) {
        return Word(dlsym, {handle, Text(scratch, name)});
    }
};

Guest g_guest;

// --- the resolver ------------------------------------------------------------------------

// The guest's struct addrinfo.
struct AddrInfo {
    std::int32_t flags, family, socktype, protocol;
    std::uint32_t size;
    std::uint32_t name;
    std::uint32_t address;
    std::uint32_t next;
};

constexpr std::int32_t kPassive = 1;
constexpr std::int32_t kCanonName = 2;
constexpr std::int32_t kNumericHost = 4;
constexpr std::int32_t kNumericService = 8;
constexpr std::int32_t kNoData = 7;  // EAI_NODATA
constexpr std::int32_t kNoName = 8;  // EAI_NONAME

std::string AnyHost(prop::Random& random) {
    static const std::vector<std::string> kHosts = {
        "::1", "::", "fe80::1%lo", "fe80::1%1", "fe80::1%nosuch", "fe80::1%", "::ffff:1.2.3.4", "2001:db8::8:800:200c:417a",
        "1.2.3.4.5", "256.1.1.1", "127.1", "0x7f000001", "0x7f.0.0.1", "010.0.0.1", "2130706433", "1.2.3",
        "graph.facebook.com", "localhost", "", " 1.2.3.4", "1.2.3.4 ", ":::1", "12345::1", "1.2.3.4%lo", "a", "ff02::1%lo"};
    if (random.Chance(65)) {
        return random.Pick(kHosts);
    }
    char text[80];
    if (random.Chance(50)) {
        const std::uint32_t word = random.Word();
        std::snprintf(text, sizeof text, "%u.%u.%u.%u", word >> 24, word >> 16 & 255, word >> 8 & 255, word & 255);
        return text;
    }
    std::string out;
    const std::uint32_t gap = random.Below(9);
    for (std::uint32_t i = 0; i < 8; ++i) {
        if (i == gap && i < 7) {
            out += i == 0 ? "::" : ":";
            i += random.Below(7 - i);
            continue;
        }
        std::snprintf(text, sizeof text, "%x", random.Below(random.Chance(50) ? 16 : 65536));
        out += text + std::string(i < 7 ? ":" : "");
    }
    return out;
}

// What a call answered: the error, and each entry with its address in full.
std::string Lookup(std::uint32_t resolve, std::uint32_t release, const std::vector<std::uint32_t>& words,
                   std::uint32_t result) {
    const std::uint32_t none = 0;
    g_guest.Put(result, &none, sizeof none);
    const auto error = static_cast<std::int32_t>(g_guest.Word(resolve, words));
    if (error != 0) {
        // "No address" and "no such name": both libcs' callers treat them alike.
        return "error " + std::to_string(error == kNoData ? kNoName : error);
    }
    std::string out;
    const auto head = g_guest.Get<std::uint32_t>(result);
    for (std::uint32_t at = head; at != 0;) {
        const auto entry = g_guest.Get<AddrInfo>(at);
        char text[80];
        std::snprintf(text, sizeof text, "[family %d type %d protocol %d ", entry.family, entry.socktype, entry.protocol);
        out += text;
        for (std::uint32_t i = 0; i < entry.size; ++i) {
            std::snprintf(text, sizeof text, "%02x", g_guest.Get<std::uint8_t>(entry.address + i));
            out += text;
        }
        // The name is promised on the first entry.
        out += (entry.name != 0 && at == head ? " " + g_guest.TextAt(entry.name) : "") + "]";
        at = entry.next;
    }
    g_guest.Word(release, {head});
    return out;
}

// An address is answered, and anything else refused, as the guest's own
// resolver does it: with AI_NUMERICHOST or no host at all neither asks a server.
std::string ResolverRule(prop::Random& random) {
    static const std::uint32_t shim = g_guest.Find(g_guest.net, "getaddrinfo");
    static const std::uint32_t shim_network = g_guest.Find(g_guest.net, "android_getaddrinfofornet");
    static const std::uint32_t shim_context = g_guest.Find(g_guest.net, "android_getaddrinfofornetcontext");
    static const std::uint32_t shim_free = g_guest.Find(g_guest.net, "freeaddrinfo");
    // The function getaddrinfo is a wrapper of; its network and mark are 0.
    static const std::uint32_t own = g_guest.Find(g_guest.libc, "android_getaddrinfofornet");
    static const std::uint32_t own_free = g_guest.Find(g_guest.libc, "freeaddrinfo");
    static const std::vector<std::int32_t> kFamilies = {0, 0, 2, 10};
    static const std::vector<std::int32_t> kTypes = {1, 1, 2, 0};
    static const std::vector<std::string> kServices = {"80", "0", "65535", "http", "https", "domain", "nosuchservice",
                                                       "65536", "-1", "80x", ""};
    AddrInfo hints{};
    hints.family = random.Pick(kFamilies);
    hints.socktype = random.Pick(kTypes);
    hints.protocol = random.Chance(50) ? 0 : hints.socktype == 1 || (hints.socktype == 0 && random.Chance(50)) ? 6 : 17;
    const bool has_host = random.Chance(80);
    const bool has_service = !has_host || random.Chance(50);
    const std::string host = AnyHost(random);
    const std::string service = random.Pick(kServices);
    hints.flags = has_host ? kNumericHost : 0;
    for (const std::int32_t flag : {kPassive, kNumericService}) {
        hints.flags |= random.Chance(30) ? flag : 0;
    }
    // A canonical name of no host at all is an error of the caller's.
    hints.flags |= has_host && random.Chance(30) ? kCanonName : 0;

    const std::uint32_t at = g_guest.scratch + 256;
    g_guest.Put(at, &hints, sizeof hints);
    const std::uint32_t result = at + 64;
    const std::vector<std::uint32_t> words = {has_host ? g_guest.Text(at + 128, host) : 0,
                                              has_service ? g_guest.Text(at + 256, service) : 0, at, result};
    const std::uint32_t way = random.Below(4);
    const std::string got =
        way == 0   ? Lookup(shim_network, shim_free, {words[0], words[1], words[2], 0, 0, result}, result)
        : way == 1 ? Lookup(shim_context, shim_free, {words[0], words[1], words[2], 0, result}, result)
                   : Lookup(shim, shim_free, words, result);
    const std::string want = Lookup(own, own_free, {words[0], words[1], words[2], 0, 0, words[3]}, result);
    if (got == want) {
        return "";
    }
    char asked[80];
    std::snprintf(asked, sizeof asked, "family %d type %d protocol %d flags 0x%x", hints.family, hints.socktype,
                  hints.protocol, static_cast<unsigned>(hints.flags));
    return (has_host ? "\"" + host + "\"" : "no host") + (has_service ? " service \"" + service + "\"" : "") + ", " +
           asked + ": " + got + ", the guest's own libc " + want;
}

// --- names ------------------------------------------------------------------------------------

// A name found once is found again, at the same address, and one refused is
// refused again with a reason; and code that asks for a function by name gets
// the one that code importing it gets.
std::string NameRule(prop::Random& random) {
    static const std::vector<std::string> kLibc = {
        "malloc", "free", "printf", "strtol", "open", "close", "pthread_create", "mmap", "ioctl", "qsort", "getenv",
        "fopen", "strerror", "poll", "recvfrom", "sigaction", "sem_wait", "localtime_r"};
    static const std::vector<std::string> kElsewhere = {
        "getaddrinfo", "gethostbyname", "gethostbyname2", "gethostbyname_r", "memcpy", "memmove", "memset", "sqrt",
        "sqrtf", "tmpfile", "getentropy", "sin", "glDrawArrays", "eglSwapBuffers", "__android_log_print",
        "ANativeWindow_lock", "AAssetManager_open"};
    static const std::vector<std::string> kNone = {"no_such_function", "getaddrinf", "memcpy_", "", "tb32_property"};
    // The guest libc's own ones ask netd, and a container has none.
    static const std::set<std::string> kResolver = {"getaddrinfo", "gethostbyname", "gethostbyname2", "gethostbyname_r"};
    std::map<std::string, std::uint32_t> first;
    for (int step = 0; step < 40; ++step) {
        const std::uint32_t kind = random.Below(5);
        const std::string name = random.Pick(kind == 0 ? kNone : kind <= 2 ? kLibc : kElsewhere);
        // The default search, or the C library by its handle.
        const bool handle = random.Chance(30);
        const std::uint32_t found = g_guest.Find(handle ? g_guest.libc : kDefault, name);
        const std::uint32_t reason = g_guest.Word(g_guest.dlerror, {});
        const std::string key = (handle ? "libc.so " : "") + name;
        if ((found == 0) != (reason != 0)) {
            return key + " is at " + std::to_string(found) + " with the reason " + g_guest.TextAt(reason);
        }
        const auto before = first.emplace(key, found).first->second;
        if (before != found) {
            return key + " was at " + std::to_string(before) + " and is now at " + std::to_string(found);
        }
        const bool libc_name = std::find(kLibc.begin(), kLibc.end(), name) != kLibc.end();
        if ((kind == 0 && found != 0) || (libc_name && found == 0)) {
            return key + (found != 0 ? " is found, and nothing has it" : " is not found");
        }
        if (kResolver.count(name) != 0 && found != 0) {
            // What an import of the name binds to: the library put in front.
            const std::uint32_t front = g_guest.Find(g_guest.net, name);
            // Another address is fine when it leads there: `ldr pc, [pc]` and the target.
            const std::uint32_t code = (found & ~1u) + ((found & 2) != 0 ? 2 : 0);
            const bool leads = g_guest.Get<std::uint32_t>(code) == 0xF000F8DFu &&
                               g_guest.Get<std::uint32_t>(code + 4) == front;
            if (found != front && !leads) {
                char text[160];
                std::snprintf(text, sizeof text, "%s by dlsym is 0x%x, an import gets 0x%x in libarmbat_net.so",
                              key.c_str(), found, front);
                return text;
            }
        }
    }
    return "";
}

// The app's own library imports these from libc, and the libraries put in front
// answer them: the library's table holds their address, not libc's. Without it
// every lookup of a name asks netd and fails.
std::string ImportRule(prop::Random& random) {
    static const std::vector<std::string> kResolver = {"getaddrinfo", "freeaddrinfo", "gethostbyname", "gethostbyname2",
                                                       "gethostbyname_r"};
    static const std::vector<std::string> kMemory = {"memcmp", "strlen"};
    const bool memory = random.Chance(30);
    const std::string name = random.Pick(memory ? kMemory : kResolver);
    const std::uint32_t front = g_guest.Find(memory ? g_guest.mem : g_guest.net, name);
    const std::uint32_t own = g_guest.Find(g_guest.libc, name);
    static const std::uint32_t start = g_container->FindExport("main") & ~0xFFFu;
    bool holds_front = false;
    bool holds_own = false;
    for (std::uint32_t at = start; at < start + 0x4000; at += 4) {
        if (!g_container->Arena().IsMapped(at, 4)) {
            break;
        }
        const auto word = g_guest.Get<std::uint32_t>(at);
        holds_front = holds_front || word == front;
        holds_own = holds_own || word == own;
    }
    return holds_front && !holds_own ? ""
                                     : "the app's " + name + (holds_own ? " is the guest libc's own" : " is neither one");
}

// --- memory calls ---------------------------------------------------------------------------------

struct MemoryCall {
    const char* name;
    char takes;  // m: to, from, size; s: to, byte, size; c: two and a size; l: a string
};

const std::vector<MemoryCall> kMemoryCalls = {
    {"memcpy", 'm'}, {"memmove", 'm'}, {"memset", 's'}, {"memcmp", 'c'}, {"strlen", 'l'}};

// A fast call leaves the bytes and the answer the guest libc's own one leaves,
// for sizes on both sides of each point where another way of copying begins.
std::string MemoryRule(prop::Random& random) {
    static std::map<std::string, std::pair<std::uint32_t, std::uint32_t>> found;
    const MemoryCall& call = random.Pick(kMemoryCalls);
    auto& [fast, own] = found[call.name];
    if (fast == 0) {
        fast = g_guest.Find(g_guest.mem, call.name);
        own = g_guest.Find(g_guest.libc, call.name);
        if (fast == 0 || own == 0 || fast == own) {
            return std::string(call.name) + " is not replaced";
        }
    }
    constexpr std::uint32_t kSpan = 0x3000;
    static const std::vector<std::uint32_t> kEdges = {0,   4,   8,   16,  32,   64,   128,  192,
                                                      256, 320, 512, 960, 1024, 1984, 2048, 4096};
    std::uint32_t size = random.Chance(60) ? random.Pick(kEdges) + random.Below(5) - 2 : random.Below(2500);
    size = size > kSpan / 2 ? 0 : size;
    // Often the last byte is the last one mapped.
    const auto place = [&] {
        const std::uint32_t last = kSpan - size;
        const bool at_end = random.Chance(40);
        return at_end ? last - random.Below(std::min(last, 3u) + 1) : random.Below(last + 1);
    };
    std::uint32_t to = place();
    if (call.takes == 'l') {
        to = std::min(to, kSpan - 1);  // a string has its terminator, also an empty one
    }
    std::uint32_t from = place();
    if (random.Chance(40)) {
        // Near, so mostly over it: less than one block of a copy away, or two.
        from = std::min(kSpan - size, to + random.Below(280) - std::min(to, 140u));
    }
    static std::uint8_t before[kSpan];
    std::uint64_t bits = 0;
    for (std::uint32_t i = 0; i < kSpan; ++i) {
        bits = i % 8 == 0 ? random.Next() : bits >> 8;
        before[i] = static_cast<std::uint8_t>(bits | (call.takes == 'l' ? 1 : 0));
    }
    if (call.takes == 'c') {
        std::memmove(before + from, before + to, size);
        if (size != 0 && random.Chance(80)) {
            before[from + random.Below(size)] ^= static_cast<std::uint8_t>(1 + random.Below(255));
        }
    }
    if (call.takes == 'l') {
        before[std::min(to + size, kSpan - 1)] = 0;
        before[kSpan - 1] = 0;
    }
    const std::uint32_t base = g_guest.data + kDataSize - kSpan;
    const std::uint32_t byte = random.Below(512);
    std::vector<std::uint32_t> words;
    switch (call.takes) {
    case 's': words = {base + to, byte, size}; break;
    case 'l': words = {base + to}; break;
    default: words = {base + to, base + from, size}; break;
    }
    g_guest.Put(base, before, kSpan);
    const std::uint32_t want = g_guest.Word(own, words);
    static std::uint8_t left[kSpan];
    std::memcpy(left, g_container->Arena().Ptr(base), kSpan);
    g_guest.Put(base, before, kSpan);
    const std::uint32_t got = g_guest.Word(fast, words);
    const auto* const now = reinterpret_cast<const std::uint8_t*>(g_container->Arena().Ptr(base));
    const auto differs = std::mismatch(now, now + kSpan, left).first - now;
    if (got == want && differs == kSpan) {
        return "";
    }
    // C promises nothing for a memcpy onto itself: the libc's bytes, or memmove's.
    if (std::strcmp(call.name, "memcpy") == 0 && (to > from ? to - from : from - to) < size) {
        std::memmove(before + to, before + from, size);
        if (got == want && std::memcmp(now, before, kSpan) == 0) {
            return "";
        }
    }
    char text[200];
    std::snprintf(text, sizeof text, "%s to +%u from +%u size %u: %s at +%lld, answer %d, the libc's %d", call.name, to,
                  from, size, differs == kSpan ? "same bytes" : "another byte", static_cast<long long>(differs),
                  static_cast<int>(got), static_cast<int>(want));
    return text;
}

// --- square roots ----------------------------------------------------------------------------------

// Exact, as IEEE 754 asks of a square root: the host's instruction gives the
// same bits. A negative number gives the core's one NaN, a NaN stays itself.
std::string RootRule(prop::Random& random) {
    static const std::uint32_t wide = g_guest.Find(g_guest.math, "sqrt");
    static const std::uint32_t narrow = g_guest.Find(g_guest.math, "sqrtf");
    const std::uint64_t any = random.Next();
    const std::uint32_t exponent = random.Below(2047);
    const std::uint64_t bits = random.Chance(50)   ? any
                               : random.Chance(50) ? any >> 12 | static_cast<std::uint64_t>(exponent) << 52
                               : random.Chance(50) ? (any >> 12) >> random.Below(52)  // below the normal range
                                                   : static_cast<std::uint64_t>(random.Pick(std::vector<std::uint32_t>{
                                                         0u, 0x80000000u, 0x7FF00000u, 0xFFF00000u, 0x3FF00000u, 0x7FF80000u}))
                                                         << 32;
    double value = 0;
    std::memcpy(&value, &bits, sizeof value);
    const double root = std::sqrt(value);
    std::uint64_t want = 0;
    std::memcpy(&want, &root, sizeof want);
    want = std::isnan(value) ? bits | 1ull << 51 : value < 0 ? 0x7FF8000000000000ull : want;
    const std::uint64_t got = g_guest.Call(wide, {static_cast<std::uint32_t>(bits), static_cast<std::uint32_t>(bits >> 32)});
    char text[160];
    if (got != want) {
        std::snprintf(text, sizeof text, "sqrt of 0x%016llx gave 0x%016llx, not 0x%016llx",
                      static_cast<unsigned long long>(bits), static_cast<unsigned long long>(got),
                      static_cast<unsigned long long>(want));
        return text;
    }
    const std::uint32_t small = random.Chance(70) ? static_cast<std::uint32_t>(any) : random.Word();
    float part = 0;
    std::memcpy(&part, &small, sizeof part);
    const float part_root = std::sqrt(part);
    std::uint32_t part_want = 0;
    std::memcpy(&part_want, &part_root, sizeof part_want);
    part_want = std::isnan(part) ? small | 1u << 22 : part < 0 ? 0x7FC00000u : part_want;
    const std::uint32_t part_got = g_guest.Word(narrow, {small});
    if (part_got != part_want) {
        std::snprintf(text, sizeof text, "sqrtf of 0x%08x gave 0x%08x, not 0x%08x", small, part_got, part_want);
        return text;
    }
    return "";
}

// --- temporary files, and ICU's two names --------------------------------------------------------------

// tmpfile() makes its file in $TMPDIR: an app has no other folder to write to.
std::string TemporaryRule(prop::Random& random, const std::string& cache) {
    static const std::uint32_t compat = g_guest.Open("/system/lib/libthrowback32_compat.so");
    static const std::uint32_t tmpfile = g_guest.Find(compat, "tmpfile");
    static const std::uint32_t setenv = g_guest.Find(g_guest.libc, "setenv");
    static const std::uint32_t fileno = g_guest.Find(g_guest.libc, "fileno");
    static const std::uint32_t fclose = g_guest.Find(g_guest.libc, "fclose");
    std::string folder = cache + "/tmp";
    const std::uint32_t length = random.Below(20);
    for (std::uint32_t i = 0; i <= length; ++i) {
        folder += static_cast<char>("ab c-_.x"[random.Below(8)]);
    }
    folder += "z";
    ::mkdir(folder.c_str(), 0700);
    g_guest.Word(setenv, {g_guest.Text(g_guest.scratch, "TMPDIR"), g_guest.Text(g_guest.scratch + 64, folder), 1});
    const std::uint32_t file = g_guest.Word(tmpfile, {});
    std::string broke = "tmpfile gave none in " + folder;
    if (file != 0) {
        const std::uint32_t number = g_guest.Word(fileno, {file});
        char target[512] = {};
        (void)!::readlink(("/proc/self/fd/" + std::to_string(number)).c_str(), target, sizeof target - 1);
        broke = std::string(target).compare(0, folder.size() + 1, folder + "/") == 0
                    ? ""
                    : "with TMPDIR " + folder + " the file is " + target;
        g_guest.Word(fclose, {file});
    }
    // And it leaves nothing behind.
    if (::rmdir(folder.c_str()) != 0 && broke.empty()) {
        broke = folder + " is not empty after the file is closed";
    }
    return broke;
}

// An app probes ICU's functions by the suffix of the version it was built for:
// _70 is Android 13's, and ours is 76. Both names are one function.
std::string IcuRule(prop::Random& random) {
    static const std::uint32_t common = g_guest.Open("/system/lib/libicuuc.so");
    static const std::uint32_t i18n = g_guest.Open("/system/lib/libicui18n.so");
    static const std::vector<std::string> kCommon = {
        "ucnv_open", "ucnv_close", "ucnv_toUnicode", "ucnv_fromUnicode", "ucnv_getMaxCharSize", "u_strToUTF8",
        "u_strFromUTF8", "u_strlen", "u_toupper", "u_tolower", "u_isalpha", "u_charType", "u_errorName", "u_init",
        "ubrk_open", "ubrk_next", "ubidi_open", "ubidi_setPara", "uloc_getDefault", "uloc_getLanguage", "ures_open",
        "uset_open", "unorm2_getNFCInstance", "unorm2_normalize", "utext_openUTF8", "uscript_getScript", "u_getVersion"};
    static const std::vector<std::string> kI18n = {"ucol_open", "ucol_strcoll", "ucol_getSortKey", "udat_open",
                                                   "udat_format", "unum_open", "unum_format", "ucal_open", "uregex_open",
                                                   "usearch_open", "utrans_openU", "ucsdet_open", "uspoof_open"};
    const bool second = random.Chance(35);
    const std::string name = random.Pick(second ? kI18n : kCommon);
    const std::uint32_t handle = second ? i18n : common;
    const std::uint32_t ours = g_guest.Find(handle, name + "_76");
    const std::uint32_t older = g_guest.Find(handle, name + "_70");
    return ours != 0 && ours == older ? ""
                                      : name + "_76 is at " + std::to_string(ours) + " and _70 at " + std::to_string(older);
}

// Our own answers about the machine are the ones the guest libc gives: a library
// that asks one for its AES routine and the other for its SHA one gets one CPU,
// and a page is 4 KB whatever the phone's is.
std::string MachineRule(prop::Random& random) {
    struct Question {
        const char* name;
        std::uint32_t what;
    };
    static const std::vector<Question> kQuestions = {
        {"getauxval", 16}, {"getauxval", 26}, {"getauxval", 6},  // AT_HWCAP, AT_HWCAP2, AT_PAGESZ
        {"getauxval", 17}, {"getauxval", 23},                    // AT_CLKTCK, AT_SECURE
        {"sysconf", 0x27}, {"sysconf", 0x28}};                   // both names of the page size
    const Question& question = random.Pick(kQuestions);
    const std::uint32_t ours = g_container->Imports().Resolve(question.name);
    const std::uint32_t own = g_guest.Find(g_guest.libc, question.name);
    const std::uint32_t got = g_guest.Word(ours, {question.what});
    const std::uint32_t want = g_guest.Word(own, {question.what});
    char text[120];
    std::snprintf(text, sizeof text, "%s(%u) is 0x%x, the guest's own libc says 0x%x", question.name, question.what, got,
                  want);
    return got == want ? "" : text;
}

void Run(const std::string& cache) {
    g_guest.dlsym = g_container->FindExport("dlsym");
    g_guest.dlerror = g_container->FindExport("dlerror");
    g_guest.dlopen = g_container->FindExport("dlopen");
    // Two mappings, the second one closed: a byte too far faults.
    const std::uint32_t mmap = g_container->FindExport("mmap");
    const std::uint32_t mprotect = g_container->FindExport("mprotect");
    g_guest.data = g_guest.Word(mmap, {0, kDataSize + 0x2000, 3, 0x22, kDefault, 0});
    g_guest.scratch = g_guest.data + kDataSize + 0x1000;
    g_guest.Word(mprotect, {g_guest.data + kDataSize, 0x1000, 0});
    g_guest.libc = g_guest.Open("libc.so");
    g_guest.net = g_guest.Open("libarmbat_net.so");
    g_guest.mem = g_guest.Open("libthrowback32_mem.so");
    g_guest.math = g_guest.Open("libthrowback32_math.so");

    prop::Check("an address by getaddrinfo", 6000, ResolverRule);
    prop::Check("a name by dlsym", 100, NameRule);
    prop::Check("a call the app's library imports", 100, ImportRule);
    prop::Check("fast memory calls", 12000, MemoryRule);
    prop::Check("square roots", 30000, RootRule);
    prop::Check("tmpfile", 100, [&](prop::Random& random) { return TemporaryRule(random, cache); });
    prop::Check("ICU's older names", 400, IcuRule);
    prop::Check("what both libcs say of the machine", 100, MachineRule);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("libc_guest <cache folder> <bench folder>\n");
        return 125;
    }
    armbat::GuestContainer container;
    g_container = &container;
    std::string error;
    if (!container.Start(&error)) {
        std::printf("FAIL start: %s\n", error.c_str());
        return 1;
    }
    const std::string cache = argv[1];
    container.LoadApk(std::string(argv[2]) + "/tb32-names.apk", cache, 0, &error);
    // The app's library is opened by the first question about it.
    if (container.FindExport("main") == 0) {
        std::printf("FAIL load: %s\n", error.c_str());
        return 1;
    }
    std::thread guest([&] { Run(cache); });
    guest.join();
    std::fflush(stdout);
    // The guest's threads are still there: no orderly end.
    std::_Exit(prop::Finish());
}

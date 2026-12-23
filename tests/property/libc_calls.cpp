// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The C library calls the runtime answers itself (runtime/src/hle/{hle,
// guest_libc,guest_extra,guest_stdio}.cpp) give what the host's own C library
// gives for the same input: the result, the bytes written, where a pointer
// ends, and errno. The guest's types are kept: long, size_t and time_t are 32
// bits, long double is double.
#include "property.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

#include <fcntl.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_heap.h"
#include "armbat/guest_libc.h"
#include "armbat/guest_stdio.h"
#include "armbat/hle.h"

namespace {

constexpr std::uint32_t kTrap = 0x00F00000;
constexpr std::uint32_t kStubs = 0x00E00000;
constexpr std::uint32_t kStack = 0x00800000;
constexpr std::uint32_t kStackSize = 0x00010000;
constexpr std::uint32_t kThread = 0x00700000;
constexpr std::uint32_t kErrno = kThread + 8;
// Inputs and outputs of the calls; no page follows, so one byte too many faults.
constexpr std::uint32_t kData = 0x00500000;
constexpr std::uint32_t kDataEnd = kData + 0x4000;
// A caller that keeps both words of a 64-bit result.
constexpr std::uint32_t kCaller = 0x00600000;
constexpr std::uint32_t kPairCell = kCaller + 64;

struct World {
    armbat::GuestArena arena{0x04000000};
    armbat::A32Machine machine{arena};
    armbat::HleRegistry registry{machine, arena, kStubs};
    armbat::GuestHeap heap{arena, 0x02000000, 0x00100000};
    std::unique_ptr<armbat::GuestStdio> stdio;
    std::unique_ptr<armbat::GuestLibc> libc;

    World() {
        const std::uint32_t halt = 0xEFFFFFFFu;
        const std::uint32_t caller[] = {
            0xE52DE008u,  // str lr, [sp, #-8]!
            0xE59FC010u,  // ldr ip, [pc, #16]
            0xE12FFF3Cu,  // blx ip
            0xE59FC00Cu,  // ldr ip, [pc, #12]
            0xE58C0000u,  // str r0, [ip]
            0xE58C1004u,  // str r1, [ip, #4]
            0xE49DF008u,  // ldr pc, [sp], #8
            0u,           // the function
            kPairCell,
        };
        arena.Map(kTrap, 0x1000);
        arena.Map(kStack, kStackSize);
        arena.Map(kThread, 0x1000);
        arena.Map(kData, kDataEnd - kData);
        arena.Map(kCaller, 0x1000);
        std::memcpy(arena.Ptr(kTrap), &halt, sizeof halt);
        std::memcpy(arena.Ptr(kCaller), caller, sizeof caller);
        machine.SetReturnTrap(kTrap);
        machine.SetTlsBase(kThread);
        armbat::RegisterStandardFunctions(registry);
        stdio = std::make_unique<armbat::GuestStdio>(registry);
        libc = std::make_unique<armbat::GuestLibc>(registry, heap);
        std::string error;
        if (!stdio->Install(&error) || !libc->Install(&error) || !registry.Prepare(&error)) {
            std::printf("FAIL prepare: %s\n", error.c_str());
            std::exit(1);
        }
    }

    std::uint32_t Find(const char* name) {
        const std::uint32_t stub = registry.Resolve(name);
        if (stub == 0) {
            std::printf("FAIL %s is not there\n", name);
            std::exit(1);
        }
        return stub;
    }
    std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& words) {
        const std::uint32_t function = Find(name);
        machine.SetSp(kStack + kStackSize - 64);
        return machine.CallFunction(function, words);
    }
    // For a 64-bit result; at most four words of arguments.
    std::uint64_t CallPair(const char* name, const std::vector<std::uint32_t>& words) {
        const std::uint32_t function = Find(name);
        std::memcpy(arena.Ptr(kCaller + 28), &function, sizeof function);
        machine.SetSp(kStack + kStackSize - 64);
        machine.CallFunction(kCaller, words);
        std::uint64_t result = 0;
        std::memcpy(&result, arena.Ptr(kPairCell), sizeof result);
        return result;
    }
    void Put(std::uint32_t address, const void* from, std::size_t size) {
        std::memcpy(arena.Ptr(address), from, size);
    }
    // Text whose terminator is the last byte before the unmapped page.
    std::uint32_t PutAtEnd(const std::string& text) {
        const std::uint32_t at = kDataEnd - static_cast<std::uint32_t>(text.size()) - 1;
        Put(at, text.c_str(), text.size() + 1);
        return at;
    }
    std::uint32_t PutWideAtEnd(const std::wstring& text) {
        const std::uint32_t at = kDataEnd - static_cast<std::uint32_t>(text.size() + 1) * 4;
        Put(at, text.c_str(), (text.size() + 1) * 4);
        return at;
    }
    template <typename T>
    T Get(std::uint32_t address) {
        T value{};
        std::memcpy(&value, arena.Ptr(address), sizeof value);
        return value;
    }
};

World& TheWorld() {
    static World world;
    return world;
}

template <typename T>
std::uint64_t Bits(T value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof value);
    return bits;
}

std::string Quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        char one[8];
        std::snprintf(one, sizeof one, c >= ' ' && c <= '~' && c != '"' && c != '\\' ? "%c" : "\\x%02x",
                      static_cast<unsigned char>(c));
        out += one;
    }
    return out + "\"";
}

// --- strings and memory ----------------------------------------------------------------

// One window of memory, in the guest and on the host, that ends where the
// mapping ends. `a` lies in its first half and `b` in its second, or the other
// way round.
constexpr std::uint32_t kWindow = 192;
constexpr std::uint32_t kWindowAt = kDataEnd - kWindow;

struct TextCall {
    const char* name;
    // What it takes: a and b (addresses), n (a count), m (b's length), c (a character).
    const char* takes;
    // What it gives: v a number, s the sign of one, p an address in the window, - nothing.
    char gives;
    std::uint32_t unit;  // bytes a character: 1, or 4 for wide ones
    // b needs no terminator when n ends the call first.
    bool bounded;
    long long (*host)(char* a, char* b, std::size_t n, std::size_t m, int c);
};

#define HOST(expression) \
    [](char* a, char* b, std::size_t n, std::size_t m, int c) -> long long { \
        (void)a, (void)b, (void)n, (void)m, (void)c; \
        return (long long)(expression); \
    }
#define WIDE(p) reinterpret_cast<wchar_t*>(p)

const TextCall kTextCalls[] = {
    {"strlen", "a", 'v', 1, false, HOST(std::strlen(a))},
    {"strcmp", "ab", 's', 1, false, HOST(std::strcmp(a, b))},
    {"strncmp", "abn", 's', 1, true, HOST(std::strncmp(a, b, n))},
    {"strchr", "ac", 'p', 1, false, HOST(std::strchr(a, c))},
    {"strrchr", "ac", 'p', 1, false, HOST(std::strrchr(a, c))},
    {"strstr", "ab", 'p', 1, false, HOST(std::strstr(a, b))},
    {"strcpy", "ab", 'p', 1, false, HOST(std::strcpy(a, b))},
    {"strncpy", "abn", 'p', 1, true, HOST(std::strncpy(a, b, n))},
    {"strcat", "ab", 'p', 1, false, HOST(std::strcat(a, b))},
    {"strlcpy", "abn", 'v', 1, false, HOST(::strlcpy(a, b, n))},
    {"strspn", "ab", 'v', 1, false, HOST(std::strspn(a, b))},
    {"strcspn", "ab", 'v', 1, false, HOST(std::strcspn(a, b))},
    {"strpbrk", "ab", 'p', 1, false, HOST(std::strpbrk(a, b))},
    {"strcasecmp", "ab", 's', 1, false, HOST(::strcasecmp(a, b))},
    {"strncasecmp", "abn", 's', 1, true, HOST(::strncasecmp(a, b, n))},
    {"strcoll", "ab", 's', 1, false, HOST(std::strcoll(a, b))},
    {"memmem", "anbm", 'p', 1, true, HOST(::memmem(a, n, b, m))},
    {"memchr", "acn", 'p', 1, true, HOST(std::memchr(a, c, n))},
    {"memcmp", "abn", 's', 1, true, HOST(std::memcmp(a, b, n))},
    {"memcpy", "abn", 'p', 1, true, HOST(std::memcpy(a, b, n))},
    {"memmove", "abn", 'p', 1, true, HOST(std::memmove(a, b, n))},
    {"memset", "acn", 'p', 1, true, HOST(std::memset(a, c, n))},
    {"__aeabi_memcpy", "abn", '-', 1, true, HOST(std::memcpy(a, b, n))},
    {"__aeabi_memmove", "abn", '-', 1, true, HOST(std::memmove(a, b, n))},
    // The size comes before the byte here, unlike in memset.
    {"__aeabi_memset", "anc", '-', 1, true, HOST(std::memset(a, c, n))},
    {"__aeabi_memclr", "an", '-', 1, true, HOST(std::memset(a, 0, n))},
    {"wcslen", "a", 'v', 4, false, HOST(std::wcslen(WIDE(a)))},
    {"wmemcpy", "abn", 'p', 4, true, HOST(std::wmemcpy(WIDE(a), WIDE(b), n))},
    {"wmemmove", "abn", 'p', 4, true, HOST(std::wmemmove(WIDE(a), WIDE(b), n))},
    {"wmemset", "acn", 'p', 4, true, HOST(std::wmemset(WIDE(a), c, n))},
    {"wmemchr", "acn", 'p', 4, true, HOST(std::wmemchr(WIDE(a), c, n))},
    {"wmemcmp", "abn", 's', 4, true, HOST(std::wmemcmp(WIDE(a), WIDE(b), n))},
    {"wcscoll", "ab", 's', 4, false, HOST(std::wcscoll(WIDE(a), WIDE(b)))},
};

std::string TextRule(prop::Random& random, const TextCall& call) {
    World& world = TheWorld();
    // Room after the window: a host function may look a vector ahead.
    alignas(16) static char host[kWindow + 64];
    const std::uint32_t unit = call.unit;
    const std::uint32_t half = kWindow / 2 / unit;

    // Few letters, so that strings meet, and some bytes above 127.
    static const std::vector<std::uint32_t> kLetters = {'a', 'b', 'A', 'B', 'a', '_', 0xE9, 0x80};
    std::uint32_t text[kWindow] = {};
    for (std::uint32_t i = 0; i < kWindow / unit; ++i) {
        text[i] = random.Pick(kLetters);
    }
    // Each string: where it begins in its half, and its length. Often it ends
    // with the half, which is where the page ends for one of the two.
    std::uint32_t at[2];
    std::uint32_t length[2];
    const std::uint32_t swapped = random.Below(2);
    for (std::uint32_t i = 0; i < 2; ++i) {
        const bool short_one = random.Chance(50);
        length[i] = random.Below(short_one ? std::min(half / 2 - 1, 6u) : half / 2 - 1);
        at[i] = random.Chance(50) ? half - length[i] - 1 : random.Below(half - length[i]);
        // strcat writes after a's text: b's length fits there.
        if (i == 0) {
            length[i] = std::min(length[i], half / 4 - 1);
            at[i] = std::min(at[i], half / 4);
        }
        at[i] += (i ^ swapped) * half;
    }
    // Both halves tell where the difference is: b often begins as a does.
    if (random.Chance(50)) {
        for (std::uint32_t i = 0; i < std::min(length[0], length[1]); ++i) {
            text[at[1] + i] = text[at[0] + i];
        }
        if (random.Chance(50)) {
            length[1] = length[0] = std::min(length[0], length[1]);
        }
    }
    const bool overlap = std::strstr(call.name, "move") != nullptr && random.Chance(70);
    if (overlap) {
        at[1] = random.Below(kWindow / unit);
        at[0] = random.Below(kWindow / unit);
    }
    const std::uint32_t room_a = overlap ? kWindow / unit - at[0] : ((swapped + 1) * half) - at[0];
    const std::uint32_t room_b = overlap ? kWindow / unit - at[1] : ((1 ^ swapped) + 1) * half - at[1];
    std::uint32_t count = random.Below(random.Chance(50) ? 9 : half + 1);
    std::uint32_t second = std::min(random.Below(4), room_b);
    // A count is what ends the call: no terminator, up to the last mapped byte.
    const bool open = call.bounded && random.Chance(50);
    if (std::strchr(call.takes, 'n') != nullptr) {
        count = std::min(count, room_a);
        if (std::strchr(call.takes, 'b') != nullptr && std::strchr(call.takes, 'm') == nullptr && open) {
            count = random.Chance(50) ? std::min(room_a, room_b) : std::min(count, room_b);
        }
    }
    if (!open) {
        text[at[0] + std::min(length[0], room_a - 1)] = 0;
        text[at[1] + std::min(length[1], room_b - 1)] = 0;
        // The functions that move bytes do not stop at a terminator.
        if (std::strstr(call.name, "mem") != nullptr) {
            count = std::min(count, room_b);
        }
    }
    const int letter = random.Chance(15) ? 0 : static_cast<int>(random.Pick(kLetters));

    for (std::uint32_t i = 0; i < kWindow / unit; ++i) {
        std::memcpy(host + i * unit, &text[i], unit);
    }
    world.Put(kWindowAt, host, kWindow);

    std::vector<std::uint32_t> words;
    std::string shown;
    for (const char* one = call.takes; *one != '\0'; ++one) {
        const std::uint32_t value = *one == 'a'   ? kWindowAt + at[0] * unit
                                    : *one == 'b' ? kWindowAt + at[1] * unit
                                    : *one == 'n' ? count
                                    : *one == 'm' ? second
                                                  : static_cast<std::uint32_t>(letter);
        words.push_back(value);
        shown += (shown.empty() ? "" : ", ") + std::string(1, *one) +
                 (*one == 'a'   ? "+" + std::to_string(at[0])
                  : *one == 'b' ? "+" + std::to_string(at[1])
                                : "=" + std::to_string(value));
    }
    char* const a = host + at[0] * unit;
    char* const b = host + at[1] * unit;
    const std::string before(host, kWindow);
    const long long want = call.host(a, b, count, second, letter);
    const std::uint32_t got = world.Call(call.name, words);

    char verdict[96] = "";
    const auto sign = [](long long value) { return value < 0 ? -1 : value > 0 ? 1 : 0; };
    if (call.gives == 'v' && got != static_cast<std::uint32_t>(want)) {
        std::snprintf(verdict, sizeof verdict, "gave %u, the host %lld", got, want);
    } else if (call.gives == 's' &&
               sign(static_cast<std::int32_t>(got)) != sign(static_cast<std::int32_t>(want))) {
        std::snprintf(verdict, sizeof verdict, "gave %d, the host %lld", static_cast<int>(got), want);
    } else if (call.gives == 'p') {
        const std::uint32_t place =
            want == 0 ? 0 : kWindowAt + static_cast<std::uint32_t>(reinterpret_cast<char*>(want) - host);
        if (got != place) {
            std::snprintf(verdict, sizeof verdict, "gave window%+d, the host window%+d",
                          static_cast<int>(got - kWindowAt), static_cast<int>(place - kWindowAt));
        }
    }
    const std::string after(world.arena.Ptr(kWindowAt) == nullptr
                                ? ""
                                : reinterpret_cast<const char*>(world.arena.Ptr(kWindowAt)),
                            kWindow);
    if (verdict[0] == '\0' && std::memcmp(after.data(), host, kWindow) != 0) {
        std::uint32_t first = 0;
        while (after[first] == host[first]) {
            ++first;
        }
        std::snprintf(verdict, sizeof verdict, "left 0x%02x at byte %u, the host 0x%02x",
                      static_cast<unsigned char>(after[first]), first, static_cast<unsigned char>(host[first]));
    }
    if (verdict[0] == '\0') {
        return "";
    }
    return std::string(call.name) + "(" + shown + ") " + verdict + "; window " + Quoted(before);
}

// --- numbers in text ------------------------------------------------------------------------

std::string NumberText(prop::Random& random, bool real) {
    static const std::vector<std::string> kSpace = {"", "", "", " ", "\t\n ", "  "};
    static const std::vector<std::string> kPrefix = {"", "", "", "0", "0x", "0X", "00"};
    static const std::vector<std::string> kNamed = {"inf", "INFINITY", "nan", "infinit", "nax", ".", "e5", "0x.8p3"};
    static const std::vector<std::string> kEdge = {"2147483647", "2147483648", "4294967295", "4294967296",
                                                   "9223372036854775807", "9223372036854775808",
                                                   "18446744073709551615", "18446744073709551616", "7fffffff",
                                                   "ffffffff", "1e308", "1e309", "3.5e38", "1e-320", "1e-400"};
    std::string text = random.Pick(kSpace);
    if (random.Chance(40)) {
        text += random.Chance(70) ? "-" : "+";
    }
    if (real && random.Chance(15)) {
        text += random.Pick(kNamed);
    } else if (random.Chance(25)) {
        text += random.Pick(kEdge);
    } else {
        text += random.Pick(kPrefix);
        const std::uint32_t digits = random.Below(random.Chance(80) ? 10 : 90);
        const char* const set = random.Chance(60) ? "0123456789" : "0123456789acdefg7z";
        for (std::uint32_t i = 0; i < digits; ++i) {
            text += set[random.Below(static_cast<std::uint32_t>(std::strlen(set)))];
        }
        if (real && random.Chance(50)) {
            text += "." + std::to_string(random.Below(100000));
        }
        if (real && random.Chance(40)) {
            text += random.Chance(80) ? "e" : "p";
            text += std::to_string(random.Range(-60, 60));
        }
    }
    if (random.Chance(40)) {
        static const std::vector<std::string> kAfter = {" ", ",12", "x", "e", "e+", ".", "-1"};
        text += random.Pick(kAfter);
    }
    return text;
}

struct Parsed {
    std::uint64_t bits = 0;
    std::size_t end = 0;
    int error = 0;
};

// What the guest's function gives, read off the host's wider one.
Parsed HostNumber(const std::string& type, const std::string& text, int base) {
    Parsed out;
    char* end = nullptr;
    errno = 0;
    if (type == "l" || type == "ll") {
        const long long value = std::strtoll(text.c_str(), &end, base);
        out.error = errno;
        out.bits = static_cast<std::uint64_t>(value);
        if (type == "l") {
            const long long held = std::clamp<long long>(value, INT32_MIN, INT32_MAX);
            out.error = held != value ? ERANGE : out.error;
            out.bits = static_cast<std::uint32_t>(held);
        }
    } else if (type == "ul" || type == "ull") {
        const unsigned long long value = std::strtoull(text.c_str(), &end, base);
        out.error = errno;
        out.bits = value;
        if (type == "ul") {
            const bool minus = text.find('-') < text.find_first_of("0123456789abcdefghijklmnopqrstuvwxyz");
            const unsigned long long size = minus && errno == 0 ? 0 - value : value;
            out.error = size > UINT32_MAX ? ERANGE : out.error;
            out.bits = size > UINT32_MAX ? UINT32_MAX : static_cast<std::uint32_t>(value);
        }
    } else if (type == "f") {
        out.bits = Bits(std::strtof(text.c_str(), &end));
        out.error = errno;
    } else {
        out.bits = Bits(std::strtod(text.c_str(), &end));
        out.error = errno;
    }
    out.end = static_cast<std::size_t>(end - text.c_str());
    return out;
}

std::string NumberRule(prop::Random& random, const std::string& name) {
    World& world = TheWorld();
    const bool wide = name.compare(0, 3, "wcs") == 0;
    const std::string type = name.substr(5);
    const bool real = type == "f" || type == "d" || type == "ld";
    std::string text = NumberText(random, real);
    static const std::vector<int> kBases = {10, 10, 0, 0, 16, 8, 2, 36, 3};
    const int base = random.Pick(kBases);
    const bool wants_end = random.Chance(80);

    const std::uint32_t at = wide ? world.PutWideAtEnd(std::wstring(text.begin(), text.end())) : world.PutAtEnd(text);
    const std::uint32_t cell = kData + 16;
    const std::uint32_t untouched = 0xDEADBEEFu;
    const std::uint32_t zero = 0;
    world.Put(cell, &untouched, 4);
    world.Put(kErrno, &zero, 4);
    std::vector<std::uint32_t> words = {at, wants_end ? cell : 0};
    if (!real) {
        words.push_back(static_cast<std::uint32_t>(base));
    }
    const Parsed want = HostNumber(type, text, base);
    const bool pair = type == "ll" || type == "ull" || type == "d" || type == "ld";
    const std::uint64_t got = pair ? world.CallPair(name.c_str(), words) : world.Call(name.c_str(), words);
    const std::uint32_t end = world.Get<std::uint32_t>(cell);
    const int error = world.Get<int>(kErrno);
    const std::uint32_t want_end =
        wants_end ? at + static_cast<std::uint32_t>(want.end) * (wide ? 4 : 1) : untouched;
    if (got == want.bits && end == want_end && error == want.error) {
        return "";
    }
    char numbers[200];
    std::snprintf(numbers, sizeof numbers, " base %d: gave 0x%llx, end %+d, errno %d; the host 0x%llx, end %+d, errno %d",
                  real ? 0 : base, static_cast<unsigned long long>(got), static_cast<int>(end - at), error,
                  static_cast<unsigned long long>(want.bits), static_cast<int>(want_end - at), want.error);
    return name + " of " + Quoted(text) + numbers;
}

std::string AtoiRule(prop::Random& random) {
    World& world = TheWorld();
    std::string text = std::string(random.Chance(20) ? random.Below(70) : 0, ' ') + NumberText(random, false);
    // A number too large is undefined; nine digits always fit.
    const std::size_t from = std::min(text.find_first_of("0123456789"), text.size());
    std::size_t to = from;
    while (to < text.size() && std::isdigit(static_cast<unsigned char>(text[to])) != 0) {
        ++to;
    }
    if (to - from > 9) {
        text.erase(from + 9, to - from - 9);
    }
    // What follows the number has any length: atoi is called on whole lines.
    if (random.Chance(30)) {
        text += " " + std::string(random.Below(200), 'x');
    }
    const auto got = static_cast<int>(world.Call("atoi", {world.PutAtEnd(text)}));
    const int want = std::atoi(text.c_str());
    return got == want ? "" : "atoi of " + Quoted(text) + " gave " + std::to_string(got) + ", the host " + std::to_string(want);
}

// --- sscanf ------------------------------------------------------------------------------------

std::string ScanRule(prop::Random& random) {
    World& world = TheWorld();
    constexpr std::uint32_t kCell = 64;
    std::string guest_format;
    std::string host_format;
    std::string input;
    std::uint32_t cells = 0;
    const std::uint32_t parts = 1 + random.Below(5);
    for (std::uint32_t part = 0; part < parts; ++part) {
        if (random.Chance(25)) {
            static const std::vector<std::string> kLiteral = {" ", ",", "x=", "%%", ":", "\n"};
            const std::string literal = random.Pick(kLiteral);
            guest_format += literal;
            host_format += literal;
            input += random.Chance(90) ? (literal == "%%" ? "%" : literal) : "?";
        }
        if (cells == 6) {
            break;
        }
        const bool dropped = random.Chance(15);
        std::string start = dropped ? "%*" : "%";
        if (random.Chance(35)) {
            start += std::to_string(1 + random.Below(12));
        }
        // Nine digits fit an int; what is larger is undefined for %d.
        std::string number = std::to_string(random.Below(random.Chance(50) ? 100 : 1000000000));
        if (random.Chance(30)) {
            number = "-" + number;
        }
        std::string word;
        const std::uint32_t size = random.Below(12);
        for (std::uint32_t i = 0; i < size; ++i) {
            word += static_cast<char>("acdefgXYZ_"[random.Below(10)]);
        }
        std::string guest;
        std::string host;
        switch (random.Below(8)) {
        case 0:
        case 1: {
            static const std::vector<std::string> kSizes = {"", "", "h", "hh", "l", "ll", "j", "z", "t"};
            const std::string length = random.Pick(kSizes);
            const char conversion = "diuoxX"[random.Below(6)];
            guest = length + conversion;
            // The guest's long, size_t and ptrdiff_t are 32 bits.
            host = (length == "l" || length == "z" || length == "t" ? "" : length) + conversion;
            if (conversion == 'x' || conversion == 'X' || conversion == 'i') {
                number = random.Chance(60) ? "0x" + std::to_string(random.Below(9999999)) : number;
            }
            if (conversion == 'i' && random.Chance(30)) {
                number = "0" + std::to_string(random.Below(777777));
            }
            input += number;
            break;
        }
        case 2: {
            static const std::vector<std::string> kSizes = {"", "l", "L"};
            const std::string length = random.Pick(kSizes);
            const char conversion = "feEgG"[random.Below(5)];
            guest = length + conversion;
            // The guest's long double is a double.
            host = (length == "L" ? "l" : length) + conversion;
            input += number + (random.Chance(60) ? "." + std::to_string(random.Below(1000)) : "") +
                     (random.Chance(20) ? "e" + std::to_string(random.Range(-9, 9)) : "");
            break;
        }
        case 3:
            guest = host = "s";
            input += word;
            break;
        case 4:
            guest = host = "c";
            input += word;
            break;
        case 5: {
            static const std::vector<std::string> kSets = {"[a-f]", "[^0-9 ]", "[]acX]", "[^]_]", "[XYZ_-]"};
            guest = host = random.Pick(kSets);
            input += word;
            break;
        }
        case 6:
            guest = host = dropped ? "d" : "n";
            start = dropped ? start : "%";
            break;
        default:
            guest = host = "d";
            input += (random.Chance(50) ? " " : "") + number;
            break;
        }
        guest_format += start + guest;
        host_format += start + host;
        cells += dropped ? 0 : 1;
        if (random.Chance(40)) {
            input += random.Chance(70) ? " " : "\t ";
        }
    }
    if (random.Chance(15)) {
        input.resize(random.Below(static_cast<std::uint32_t>(input.size()) + 1));
    }

    const std::uint32_t format_at = kData + 0x800;
    world.Put(format_at, guest_format.c_str(), guest_format.size() + 1);
    const std::uint32_t input_at = world.PutAtEnd(input);
    alignas(16) char host_cells[6 * kCell];
    std::memset(host_cells, 0xAA, sizeof host_cells);
    world.Put(kData, host_cells, sizeof host_cells);
    char* const h = host_cells;
    const int want = std::sscanf(input.c_str(), host_format.c_str(), h, h + kCell, h + 2 * kCell, h + 3 * kCell,
                                 h + 4 * kCell, h + 5 * kCell);
    std::vector<std::uint32_t> pointers;
    for (std::uint32_t i = 0; i < 6; ++i) {
        pointers.push_back(kData + i * kCell);
    }
    std::vector<std::uint32_t> words = {input_at, format_at};
    const bool list = random.Chance(50);
    if (list) {
        world.Put(kData + 0x700, pointers.data(), pointers.size() * 4);
        words.push_back(kData + 0x700);
    } else {
        words.insert(words.end(), pointers.begin(), pointers.end());
    }
    const auto got = static_cast<int>(world.Call(list ? "vsscanf" : "sscanf", words));
    const std::string what = std::string(list ? "vsscanf " : "sscanf ") + Quoted(input) + " with " + Quoted(guest_format);
    if (got != want) {
        return what + " gave " + std::to_string(got) + ", the host " + std::to_string(want);
    }
    for (std::uint32_t i = 0; i < 6; ++i) {
        const std::string wrote(reinterpret_cast<const char*>(world.arena.Ptr(kData + i * kCell)), 16);
        const std::string host_wrote(h + i * kCell, 16);
        if (wrote != host_wrote) {
            return what + " put " + Quoted(wrote) + " in place " + std::to_string(i + 1) + ", the host " +
                   Quoted(host_wrote);
        }
    }
    return "";
}

// --- time ---------------------------------------------------------------------------------------

// bionic's 32-bit struct tm.
struct GuestTm {
    std::int32_t field[9];
    std::int32_t offset;
    std::uint32_t zone;
};

GuestTm ToGuest(const struct tm& value) {
    return {{value.tm_sec, value.tm_min, value.tm_hour, value.tm_mday, value.tm_mon, value.tm_year, value.tm_wday,
             value.tm_yday, value.tm_isdst},
            static_cast<std::int32_t>(value.tm_gmtoff),
            0};
}

std::string Shown(const GuestTm& value) {
    std::string out;
    for (const std::int32_t field : value.field) {
        out += (out.empty() ? "" : "/") + std::to_string(field);
    }
    return out + " offset " + std::to_string(value.offset);
}

bool Same(const GuestTm& a, const GuestTm& b) {
    return std::memcmp(a.field, b.field, sizeof a.field) == 0 && a.offset == b.offset;
}

void AnyZone(prop::Random& random) {
    static const std::vector<const char*> kZones = {"UTC0", "ICT-7", "EST5EDT,M3.2.0,M11.1.0", "IST-5:30",
                                                    "CET-1CEST,M3.5.0,M10.5.0/3", "NZST-12NZDT,M9.5.0,M4.1.0/3"};
    ::setenv("TZ", random.Pick(kZones), 1);
    ::tzset();
}

std::string TimeToFields(prop::Random& random, const char* name) {
    World& world = TheWorld();
    AnyZone(random);
    const auto seconds = static_cast<std::int32_t>(random.Chance(50) ? random.Word()
                                                                     : 1500000000 + random.Below(400000000));
    const std::time_t wide = seconds;
    const std::uint32_t cell = kData + 64;
    world.Put(cell, &seconds, sizeof seconds);
    const std::string call(name);
    const std::string where = call + " of " + std::to_string(seconds) + " in " + ::getenv("TZ");
    if (call == "ctime") {
        const std::uint32_t text = world.Call(name, {cell});
        const std::string got = text == 0 ? "" : reinterpret_cast<const char*>(world.arena.Ptr(text));
        const std::string want = ::ctime(&wide);
        return got == want ? "" : where + " gave " + Quoted(got) + ", the host " + Quoted(want);
    }
    struct tm fields{};
    call.compare(0, 2, "gm") == 0 ? ::gmtime_r(&wide, &fields) : ::localtime_r(&wide, &fields);
    const bool own = call.back() == 'r';
    const std::uint32_t out = own ? kData + 128 : 0;
    const std::uint32_t got_at = world.Call(name, own ? std::vector<std::uint32_t>{cell, out} : std::vector<std::uint32_t>{cell});
    if (got_at == 0 || (own && got_at != out)) {
        return where + " returned " + std::to_string(got_at);
    }
    const auto got = world.Get<GuestTm>(got_at);
    const GuestTm want = ToGuest(fields);
    return Same(got, want) ? "" : where + " gave " + Shown(got) + ", the host " + Shown(want);
}

std::string FieldsToTime(prop::Random& random) {
    World& world = TheWorld();
    AnyZone(random);
    struct tm fields{};
    fields.tm_year = static_cast<int>(random.Range(75, 130));
    fields.tm_mon = static_cast<int>(random.Range(-14, 26));
    fields.tm_mday = static_cast<int>(random.Range(-40, 70));
    fields.tm_hour = static_cast<int>(random.Range(-30, 60));
    fields.tm_min = static_cast<int>(random.Range(-90, 200));
    fields.tm_sec = static_cast<int>(random.Range(-90, 4000));
    fields.tm_isdst = random.Chance(50) ? 0 : -1;
    const GuestTm input = ToGuest(fields);
    const std::uint32_t at = kDataEnd - sizeof(GuestTm);
    world.Put(at, &input, sizeof input);
    const std::time_t want = ::mktime(&fields);
    const auto got = static_cast<std::int32_t>(world.Call("mktime", {at}));
    // mktime also puts the fields in range and finds the weekday; calendars
    // step from day to day with it.
    const auto left = world.Get<GuestTm>(at);
    if (got == want && Same(left, ToGuest(fields))) {
        return "";
    }
    return "mktime of " + Shown(input) + " in " + ::getenv("TZ") + " gave " + std::to_string(got) + " and " +
           Shown(left) + ", the host " + std::to_string(want) + " and " + Shown(ToGuest(fields));
}

std::string TimeText(prop::Random& random) {
    World& world = TheWorld();
    ::setenv("TZ", "UTC0", 1);
    ::tzset();
    static const std::vector<std::string> kPieces = {"%Y", "%m", "%d", "%H", "%M", "%S", "%j", "%y", "%b", "%B",
                                                     "%a", "%A", "%e", "%I", "%p", "%F", "%T", "%D", "%R", "%%"};
    std::string format;
    const std::uint32_t pieces = 1 + random.Below(6);
    for (std::uint32_t i = 0; i < pieces; ++i) {
        format += random.Pick(kPieces) + (random.Chance(70) ? " " : "-");
    }
    const std::time_t when = 1000000000 + static_cast<std::time_t>(random.Below(1100000000));
    struct tm fields{};
    ::gmtime_r(&when, &fields);
    const GuestTm input = ToGuest(fields);
    world.Put(kData + 64, &input, sizeof input);
    world.Put(kData + 0x100, format.c_str(), format.size() + 1);
    char text[200];
    const std::size_t whole = std::strftime(text, sizeof text, format.c_str(), &fields);
    // Room at the end of the page: just enough, one byte short, or any.
    const auto room = static_cast<std::uint32_t>(random.Chance(60) ? whole + random.Below(3) : random.Below(100));
    const std::uint32_t at = kDataEnd - room;
    const std::uint8_t before = 0x5A;
    world.Put(at - 1, &before, 1);
    const std::uint32_t got = world.Call("strftime", {at, room, kData + 0x100, kData + 64});
    const std::size_t want = room > whole ? whole : 0;
    const std::string wrote = got == 0 ? "" : std::string(reinterpret_cast<const char*>(world.arena.Ptr(at)), got);
    if (got != want || wrote != std::string(text, want)) {
        return "strftime " + Quoted(format) + ", room " + std::to_string(room) + ", gave " + std::to_string(got) + " " +
               Quoted(wrote) + ", the host " + std::to_string(want) + " " + Quoted(std::string(text, want));
    }

    // And back: strptime fills only what the format names, and stops where the
    // text no longer fits.
    std::string line(text, whole);
    if (random.Chance(25)) {
        line[random.Below(static_cast<std::uint32_t>(line.size()))] = '#';
    }
    struct tm back{};
    back.tm_year = 71;
    back.tm_mday = 3;
    back.tm_hour = 5;
    const GuestTm start = ToGuest(back);
    const std::uint32_t out = kData + 256 + 0x100;
    world.Put(out, &start, sizeof start);
    const char* const end = ::strptime(line.c_str(), format.c_str(), &back);
    const std::uint32_t line_at = world.PutAtEnd(line);
    const std::uint32_t got_end = world.Call("strptime", {line_at, kData + 0x100, out});
    const std::uint32_t want_end = end == nullptr ? 0 : line_at + static_cast<std::uint32_t>(end - line.c_str());
    const auto left = world.Get<GuestTm>(out);
    // What a failed strptime leaves in the fields is nobody's promise.
    if (got_end != want_end || (end != nullptr && !Same(left, ToGuest(back)))) {
        return "strptime " + Quoted(line) + " with " + Quoted(format) + " ended at " +
               std::to_string(static_cast<int>(got_end - line_at)) + " with " + Shown(left) + ", the host at " +
               std::to_string(static_cast<int>(want_end - line_at)) + " with " + Shown(ToGuest(back));
    }
    return "";
}

// --- arithmetic -----------------------------------------------------------------------------------

double AnyDouble(prop::Random& random) {
    const std::uint64_t bits = random.Next();
    double value = 0;
    std::memcpy(&value, &bits, sizeof value);
    static const std::vector<double> kEdge = {0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, INFINITY, -INFINITY, NAN};
    switch (random.Below(4)) {
    case 0: return value;
    case 1: return random.Pick(kEdge);
    case 2: return static_cast<double>(random.Range(-1000000, 1000000)) / 256.0;
    default: return static_cast<double>(static_cast<std::int32_t>(random.Word()));
    }
}

std::vector<std::uint32_t> Words(std::initializer_list<std::uint64_t> pairs) {
    std::vector<std::uint32_t> words;
    for (const std::uint64_t pair : pairs) {
        words.push_back(static_cast<std::uint32_t>(pair));
        words.push_back(static_cast<std::uint32_t>(pair >> 32));
    }
    return words;
}

// Any NaN is as good as another.
bool SameNumber(double a, double b) { return Bits(a) == Bits(b) || (std::isnan(a) && std::isnan(b)); }

template <typename T>
T FromBits(std::uint64_t bits) {
    T value{};
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

struct OneNumber {
    const char* name;
    double (*wide)(double);
    float (*narrow)(float);
};
struct TwoNumbers {
    const char* name;
    double (*wide)(double, double);
    float (*narrow)(float, float);
};

#define ONE(name) {#name, ::name, ::name##f}
const OneNumber kOne[] = {ONE(acos),  ONE(asin),  ONE(atan),       ONE(ceil), ONE(cos),   ONE(exp),   ONE(exp2),
                          ONE(floor), ONE(log),   ONE(log10),      ONE(sin),  ONE(tan),   ONE(sqrt),  ONE(fabs),
                          {"nearbyint", nullptr, ::nearbyintf}, {"rint", nullptr, ::rintf},
                          {"round", nullptr, ::roundf},         {"trunc", nullptr, ::truncf}};
const TwoNumbers kTwo[] = {ONE(atan2), ONE(pow), ONE(fmod)};

std::string MathRule(prop::Random& random) {
    World& world = TheWorld();
    const double a = AnyDouble(random);
    const double b = AnyDouble(random);
    const auto fa = static_cast<float>(a);
    const auto fb = static_cast<float>(b);
    char text[160];
    for (const OneNumber& one : kOne) {
        if (one.wide != nullptr) {
            const auto got = FromBits<double>(world.CallPair(one.name, Words({Bits(a)})));
            if (!SameNumber(got, one.wide(a))) {
                std::snprintf(text, sizeof text, "%s(%a) gave %a, the host %a", one.name, a, got, one.wide(a));
                return text;
            }
        }
        const std::string name = std::string(one.name) + "f";
        const auto got = FromBits<float>(world.Call(name.c_str(), {static_cast<std::uint32_t>(Bits(fa))}));
        if (!SameNumber(got, one.narrow(fa))) {
            std::snprintf(text, sizeof text, "%s(%a) gave %a, the host %a", name.c_str(), fa, got, one.narrow(fa));
            return text;
        }
    }
    for (const TwoNumbers& two : kTwo) {
        const auto got = FromBits<double>(world.CallPair(two.name, Words({Bits(a), Bits(b)})));
        const std::string name = std::string(two.name) + "f";
        const auto narrow = FromBits<float>(world.Call(
            name.c_str(), {static_cast<std::uint32_t>(Bits(fa)), static_cast<std::uint32_t>(Bits(fb))}));
        if (!SameNumber(got, two.wide(a, b)) || !SameNumber(narrow, two.narrow(fa, fb))) {
            std::snprintf(text, sizeof text, "%s(%a, %a) gave %a and %a, the host %a and %a", two.name, a, b, got,
                          narrow, two.wide(a, b), two.narrow(fa, fb));
            return text;
        }
    }
    return "";
}

// The compiler's own helpers (the run-time ABI for the ARM architecture).
std::string HelperRule(prop::Random& random) {
    World& world = TheWorld();
    const double a = AnyDouble(random);
    const double b = random.Chance(25) ? a : AnyDouble(random);
    std::string broke;
    const auto number = [&](const char* name, double want, double got) {
        if (!SameNumber(want, got) && broke.empty()) {
            char text[160];
            std::snprintf(text, sizeof text, "%s with %a and %a gave %a, not %a", name, a, b, got, want);
            broke = text;
        }
    };
    const auto word = [&](const char* name, std::uint64_t want, std::uint64_t got) {
        if (want != got && broke.empty()) {
            char text[160];
            std::snprintf(text, sizeof text, "%s with %a and %a gave 0x%llx, not 0x%llx", name, a, b,
                          static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
            broke = text;
        }
    };
    const auto pair = [&](const char* name, std::initializer_list<std::uint64_t> values) {
        return world.CallPair(name, Words(values));
    };
    number("__aeabi_dadd", a + b, FromBits<double>(pair("__aeabi_dadd", {Bits(a), Bits(b)})));
    number("__aeabi_dsub", a - b, FromBits<double>(pair("__aeabi_dsub", {Bits(a), Bits(b)})));
    number("__aeabi_dmul", a * b, FromBits<double>(pair("__aeabi_dmul", {Bits(a), Bits(b)})));
    number("__aeabi_ddiv", a / b, FromBits<double>(pair("__aeabi_ddiv", {Bits(a), Bits(b)})));
    word("__aeabi_dcmpge", a >= b, world.Call("__aeabi_dcmpge", Words({Bits(a), Bits(b)})));
    word("__aeabi_dcmplt", a < b, world.Call("__aeabi_dcmplt", Words({Bits(a), Bits(b)})));

    const std::uint32_t low = random.Word();
    const std::uint32_t high = random.Chance(40) ? (low >> 31 != 0 ? ~0u : 0u) : random.Word();
    const std::uint64_t bits = static_cast<std::uint64_t>(high) << 32 | low;
    const auto whole = static_cast<std::int64_t>(bits);
    number("__aeabi_i2d", static_cast<double>(static_cast<std::int32_t>(low)),
           FromBits<double>(world.CallPair("__aeabi_i2d", {low})));
    number("__aeabi_l2d", static_cast<double>(whole), FromBits<double>(pair("__aeabi_l2d", {bits})));
    number("__aeabi_ul2d", static_cast<double>(bits), FromBits<double>(pair("__aeabi_ul2d", {bits})));
    number("__aeabi_l2f", static_cast<float>(whole), FromBits<float>(world.Call("__aeabi_l2f", Words({bits}))));
    number("__aeabi_ul2f", static_cast<float>(bits), FromBits<float>(world.Call("__aeabi_ul2f", Words({bits}))));
    // Toward zero; a value that does not fit is nobody's promise.
    const double back = static_cast<double>(whole / 1024) + static_cast<double>(random.Range(-255, 255)) / 256.0;
    word("__aeabi_d2lz", static_cast<std::uint64_t>(static_cast<std::int64_t>(back)), pair("__aeabi_d2lz", {Bits(back)}));
    word("__aeabi_d2ulz", static_cast<std::uint64_t>(std::fabs(back)), pair("__aeabi_d2ulz", {Bits(std::fabs(back))}));
    const auto narrow = static_cast<float>(back);
    word("__aeabi_f2lz", static_cast<std::uint64_t>(static_cast<std::int64_t>(narrow)),
         world.CallPair("__aeabi_f2lz", {static_cast<std::uint32_t>(Bits(narrow))}));
    const std::uint32_t shift = random.Below(64);
    word("__aeabi_llsl", bits << shift, world.CallPair("__aeabi_llsl", {low, high, shift}));
    word("__aeabi_llsr", bits >> shift, world.CallPair("__aeabi_llsr", {low, high, shift}));
    return broke;
}

// --- files -----------------------------------------------------------------------------------------

// The same calls on a guest stream and on a host one: each result, each buffer,
// and at the end the file.
std::string FileRule(prop::Random& random, const std::string& folder) {
    World& world = TheWorld();
    static const std::vector<const char*> kModes = {"w+", "r+", "a+", "w", "r"};
    const std::string mode = random.Pick(kModes);
    const std::string guest_path = folder + "/guest.txt";
    const std::string host_path = folder + "/host.txt";
    std::string start;
    const std::uint32_t bytes = random.Below(120);
    for (std::uint32_t i = 0; i < bytes; ++i) {
        start += random.Chance(12) ? '\n' : static_cast<char>('a' + random.Below(26));
    }
    for (const std::string& path : {guest_path, host_path}) {
        std::FILE* const file = std::fopen(path.c_str(), "w");
        std::fwrite(start.data(), 1, start.size(), file);
        std::fclose(file);
    }
    const std::uint32_t text_at = kData + 0x800;
    const std::uint32_t mode_at = kData + 0x700;
    world.Put(text_at, guest_path.c_str(), guest_path.size() + 1);
    world.Put(mode_at, mode.c_str(), mode.size() + 1);
    const std::uint32_t guest = world.Call("fopen", {text_at, mode_at});
    std::FILE* const host = std::fopen(host_path.c_str(), mode.c_str());
    if (guest == 0 || host == nullptr) {
        return "fopen " + mode + " gave " + std::to_string(guest);
    }
    std::string done = mode + ":";
    std::string broke;
    const std::uint32_t steps = 1 + random.Below(14);
    int last = 0;  // 1 after a read, 2 after a write: a seek goes between the two
    for (std::uint32_t step = 0; step < steps && broke.empty(); ++step) {
        const std::uint32_t kind = random.Below(12);
        const bool reads = kind <= 3;
        const bool writes = kind >= 4 && kind <= 7;
        if ((reads && last == 2) || (writes && last == 1)) {
            std::fseek(host, 0, SEEK_CUR);
            world.Call("fseek", {guest, 0, SEEK_CUR});
        }
        last = reads ? 1 : writes ? 2 : last;
        long long want = 0;
        long long got = 0;
        std::string want_bytes;
        std::string got_bytes;
        const std::uint32_t element = 1 + random.Below(5);
        const std::uint32_t count = random.Below(12);
        const std::uint32_t buffer = kDataEnd - 64;
        char small[64];
        std::memset(small, 0x5A, sizeof small);
        std::string words;
        for (std::uint32_t i = 0; i < element * count; ++i) {
            words += random.Chance(10) ? '\n' : static_cast<char>('A' + random.Below(26));
        }
        world.Put(buffer, small, sizeof small);
        switch (kind) {
        case 0:
            done += " fread " + std::to_string(element) + "x" + std::to_string(count);
            want = static_cast<long long>(std::fread(small, element, count, host));
            got = world.Call("fread", {buffer, element, count, guest});
            want_bytes.assign(small, sizeof small);
            got_bytes.assign(reinterpret_cast<const char*>(world.arena.Ptr(buffer)), sizeof small);
            break;
        case 1: {
            // Room for the terminator alone: two libraries, two answers.
            const std::uint32_t size = 2 + random.Below(40);
            done += " fgets " + std::to_string(size);
            want = std::fgets(small, static_cast<int>(size), host) != nullptr;
            const std::uint32_t line = world.Call("fgets", {buffer, size, guest});
            got = line == buffer ? 1 : line;
            want_bytes.assign(small, sizeof small);
            got_bytes.assign(reinterpret_cast<const char*>(world.arena.Ptr(buffer)), sizeof small);
            break;
        }
        case 2:
            done += " fgetc";
            want = std::fgetc(host);
            got = static_cast<std::int32_t>(world.Call("fgetc", {guest}));
            break;
        case 3: {
            done += " fgetc ungetc";
            const int one = std::fgetc(host);
            want = std::ungetc(one, host);
            const std::uint32_t other = world.Call("fgetc", {guest});
            got = static_cast<std::int32_t>(world.Call("ungetc", {other, guest}));
            break;
        }
        case 4:
        case 5:
            done += " fwrite " + std::to_string(element) + "x" + std::to_string(count);
            world.Put(text_at, words.data(), words.size());
            want = static_cast<long long>(std::fwrite(words.data(), element, count, host));
            got = world.Call("fwrite", {text_at, element, count, guest});
            break;
        case 6:
            done += " fputs " + std::to_string(words.size());
            world.Put(text_at, words.c_str(), words.size() + 1);
            want = std::fputs(words.c_str(), host) >= 0;
            got = static_cast<std::int32_t>(world.Call("fputs", {text_at, guest})) >= 0;
            break;
        case 7:
            done += " fputc";
            want = std::fputc('a' + static_cast<int>(count), host);
            got = static_cast<std::int32_t>(world.Call("fputc", {'a' + count, guest}));
            break;
        case 8: {
            const int from = static_cast<int>(random.Below(3));
            const auto by = static_cast<std::int32_t>(random.Range(from == SEEK_SET ? -2 : -20, 20));
            done += " fseek " + std::to_string(by) + "/" + std::to_string(from);
            want = std::fseek(host, by, from) == 0;
            got = world.Call("fseek", {guest, static_cast<std::uint32_t>(by), static_cast<std::uint32_t>(from)}) == 0;
            last = want != 0 ? 0 : last;
            break;
        }
        case 9:
            done += " rewind";
            std::rewind(host);
            world.Call("rewind", {guest});
            last = 0;
            break;
        case 10:
            done += " feof ferror";
            want = (std::feof(host) != 0 ? 1 : 0) + (std::ferror(host) != 0 ? 2 : 0);
            got = (world.Call("feof", {guest}) != 0 ? 1 : 0) + (world.Call("ferror", {guest}) != 0 ? 2 : 0);
            break;
        default:
            done += " ftell";
            want = std::ftell(host);
            got = static_cast<std::int32_t>(world.Call("ftell", {guest}));
            break;
        }
        if (got != want || got_bytes != want_bytes) {
            broke = done + ": gave " + std::to_string(got) + ", the host " + std::to_string(want) +
                    (got_bytes != want_bytes ? ", bytes " + Quoted(got_bytes) + " for " + Quoted(want_bytes) : "");
        }
    }
    world.Call("fclose", {guest});
    std::fclose(host);
    if (!broke.empty()) {
        return broke;
    }
    std::string left[2];
    for (int i = 0; i < 2; ++i) {
        std::FILE* const file = std::fopen((i == 0 ? guest_path : host_path).c_str(), "r");
        char part[1024];
        const std::size_t size = std::fread(part, 1, sizeof part, file);
        left[i].assign(part, size);
        std::fclose(file);
    }
    return left[0] == left[1] ? "" : done + ": the file holds " + Quoted(left[0]) + ", the host's " + Quoted(left[1]);
}

// Bionic's `stdout` is &__sF[1] and its FILE is 84 bytes, which code compiled
// against it has worked out itself: such an address writes to that stream, and
// one inside a FILE is no stream.
std::string StandardStream(prop::Random& random) {
    World& world = TheWorld();
    constexpr std::uint32_t kFileSize = 84;
    const std::uint32_t which = 1 + random.Below(2);
    const std::uint32_t inside = random.Chance(20) ? 1 + random.Below(kFileSize - 1) : 0;
    const std::uint32_t stream = world.Find("__sF") + which * kFileSize + inside;
    std::string text;
    for (std::uint32_t i = 1 + random.Below(40); i != 0; --i) {
        text += static_cast<char>(' ' + random.Below(95));
    }
    const bool block = random.Chance(50);
    const std::uint32_t at = world.PutAtEnd(text);
    std::string seen;
    const armbat::StdioWriteSink before = armbat::SetStdioSink([&seen](int fd, std::string_view part) {
        seen += std::to_string(fd) + ":" + std::string(part);
    });
    // The text also goes to the real stdout or stderr: not into this test's.
    std::fflush(stdout);
    const int real = ::dup(static_cast<int>(which));
    const int nowhere = ::open("/dev/null", O_WRONLY);
    ::dup2(nowhere, static_cast<int>(which));
    const std::uint32_t got = block ? world.Call("fwrite", {at, 1, static_cast<std::uint32_t>(text.size()), stream})
                                    : world.Call("fputs", {at, stream});
    ::dup2(real, static_cast<int>(which));
    ::close(real);
    ::close(nowhere);
    armbat::SetStdioSink(before);
    const std::string want = inside != 0 ? "" : std::to_string(which) + ":" + text;
    const bool answer = inside != 0 ? got == (block ? 0u : 0xFFFFFFFFu) : block ? got == text.size() : got < 0x80000000u;
    return seen == want && answer ? ""
                                  : "&__sF[" + std::to_string(which) + "]+" + std::to_string(inside) + ": wrote " +
                                        Quoted(seen) + ", not " + Quoted(want) + ", answer " + std::to_string(got);
}

// The host's name ends inside the caller's buffer, or is refused; nothing is
// written past the buffer. It used to be written whole into any buffer.
std::string HostName(prop::Random& random) {
    World& world = TheWorld();
    const std::uint32_t size = random.Below(24);
    const std::uint32_t at = kData + 64;
    std::memset(world.arena.Ptr(at), 'Z', 64);
    const std::uint32_t got = world.Call("gethostname", {at, size});
    const std::string left(reinterpret_cast<const char*>(world.arena.Ptr(at)), 64);
    const std::string told = "size " + std::to_string(size) + ": answer " + std::to_string(static_cast<std::int32_t>(got)) +
                             ", " + Quoted(left.substr(0, 32));
    if (left.find_first_not_of('Z', size) != std::string::npos) {
        return told + ", past the buffer";
    }
    if (got == 0) {
        return size != 0 && left.find('\0') < size ? "" : told + ", without an end";
    }
    return got == 0xFFFFFFFFu && size < 24 && world.Get<std::int32_t>(kErrno) == ENAMETOOLONG ? "" : told;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string folder = argc > 1 ? argv[1] : ".";
    for (const TextCall& call : kTextCalls) {
        prop::Check(call.name, 1500, [&](prop::Random& random) { return TextRule(random, call); });
    }
    for (const char* const name : {"strtol", "strtoul", "strtoll", "strtoull", "strtof", "strtod", "strtold", "wcstol",
                                   "wcstoul", "wcstoll", "wcstoull", "wcstof", "wcstod", "wcstold"}) {
        prop::Check(name, 1500, [&](prop::Random& random) { return NumberRule(random, name); });
    }
    prop::Check("atoi", 3000, AtoiRule);
    prop::Check("sscanf and vsscanf", 20000, ScanRule);
    for (const char* const name : {"gmtime", "localtime", "gmtime_r", "localtime_r", "ctime"}) {
        prop::Check(name, 1000, [&](prop::Random& random) { return TimeToFields(random, name); });
    }
    prop::Check("mktime", 5000, FieldsToTime);
    prop::Check("strftime and strptime", 5000, TimeText);
    prop::Check("math", 3000, MathRule);
    prop::Check("the compiler's helpers", 5000, HelperRule);
    prop::Check("a file, call by call", 2000, [&](prop::Random& random) { return FileRule(random, folder); });
    prop::Check("stdout and stderr by their address", 1000, StandardStream);
    prop::Check("gethostname", 300, HostName);
    std::remove((folder + "/guest.txt").c_str());
    std::remove((folder + "/host.txt").c_str());
    return prop::Finish();
}

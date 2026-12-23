// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The guest's printf (runtime/src/hle/hle_format.h) and the log calls every
// application makes (__android_log_print, runtime/src/hle/guest_extra.cpp)
// write what the host's printf does for the same format and arguments.
//
// The arguments are laid out here as an ARM caller lays them out: words in
// order, a 64-bit value in an even-numbered pair, the first four words in
// registers. A va_list is the same block in memory.
#include "property.h"

#include <algorithm>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/hle.h"
#include "hle_format.h"

namespace {

constexpr std::uint32_t kTrap = 0x00F00000;
constexpr std::uint32_t kStubs = 0x00E00000;
constexpr std::uint32_t kStack = 0x00800000;
constexpr std::uint32_t kStackSize = 0x00040000;
constexpr std::uint32_t kThread = 0x00700000;
// Strings, wide strings, %n cells and va_list blocks; no page follows it.
constexpr std::uint32_t kData = 0x00500000;
constexpr std::uint32_t kDataSize = 0x00020000;
constexpr std::uint32_t kDataEnd = kData + kDataSize;

struct LogLine {
    std::int32_t buffer = 0;
    std::int32_t priority = 0;
    std::string tag;
    std::string text;
};

// The host functions behind their guest stubs, called as guest code calls them.
struct World {
    armbat::GuestArena arena{0x04000000};
    armbat::A32Machine machine{arena};
    armbat::HleRegistry registry{machine, arena, kStubs};
    std::vector<LogLine> lines;

    World() {
        const std::uint32_t halt = 0xEFFFFFFFu;
        arena.Map(kTrap, 0x1000);
        arena.Map(kStack, kStackSize);
        arena.Map(kThread, 0x1000);
        arena.Map(kData, kDataSize);
        std::memcpy(arena.Ptr(kTrap), &halt, sizeof halt);
        machine.SetReturnTrap(kTrap);
        machine.SetTlsBase(kThread);
        armbat::RegisterStandardFunctions(registry);
        // The logger a guest sets with __android_log_set_logger: it gets each
        // finished line as struct __android_log_message.
        registry.Add("tb32_property_logger", [this](armbat::HleCall& call) {
            std::uint32_t fields[7] = {};
            LogLine line;
            if (call.CopyIn(call.Arg(0), fields, sizeof fields) && call.ReadCString(fields[3], line.tag, 1u << 20) &&
                call.ReadCString(fields[6], line.text, 1u << 20)) {
                line.buffer = static_cast<std::int32_t>(fields[1]);
                line.priority = static_cast<std::int32_t>(fields[2]);
                lines.push_back(line);
            }
        });
        std::string error;
        if (!registry.Prepare(&error)) {
            std::printf("FAIL prepare: %s\n", error.c_str());
            std::exit(1);
        }
        Call("__android_log_set_logger", {registry.Resolve("tb32_property_logger")});
    }

    std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& words) {
        machine.SetSp(kStack + kStackSize - 64);
        return machine.CallFunction(registry.Resolve(name), words);
    }
    char* Host(std::uint32_t address) { return reinterpret_cast<char*>(arena.Ptr(address)); }
};

World& TheWorld() {
    static World world;
    return world;
}

// What an ARM caller passes to a variadic function after its named arguments.
struct Arguments {
    std::vector<std::uint32_t> words;
    void Word(std::uint32_t value) { words.push_back(value); }
    void Pair(std::uint64_t value) {
        if (words.size() % 2 != 0) {
            words.push_back(0xDEADBEEFu);
        }
        words.push_back(static_cast<std::uint32_t>(value));
        words.push_back(static_cast<std::uint32_t>(value >> 32));
    }
};

// A format, the way to push its arguments, and what the host's printf writes.
struct Line {
    std::string format;
    std::vector<std::function<void(Arguments&)>> push;
    std::string want;
    std::string shown;                                       // the arguments, for a failure
    std::vector<std::pair<std::uint32_t, std::uint32_t>> counts;  // %n: cell, value
    std::uint32_t next = kData;                              // free guest memory
    bool end_taken = false;                                  // text lies against the memory's end

    void Word(std::uint32_t value) {
        push.push_back([value](Arguments& arguments) { arguments.Word(value); });
    }
    void Pair(std::uint64_t value) {
        push.push_back([value](Arguments& arguments) { arguments.Pair(value); });
    }
    std::vector<std::uint32_t> With(std::vector<std::uint32_t> named) const {
        Arguments arguments{std::move(named)};
        for (const auto& one : push) {
            one(arguments);
        }
        return arguments.words;
    }
    std::uint32_t Place(const void* bytes, std::size_t size, std::uint32_t align) {
        next = (next + align - 1) & ~(align - 1);
        const std::uint32_t at = next;
        std::memcpy(TheWorld().arena.Ptr(at), bytes, size);
        next += static_cast<std::uint32_t>(size);
        return at;
    }
};

template <typename... Values>
void Print(std::string& out, const std::string& spec, const std::vector<int>& stars, Values... values) {
    char small[256];
    std::string big;
    const auto print = [&](char* to, std::size_t size) {
        return stars.empty()       ? std::snprintf(to, size, spec.c_str(), values...)
               : stars.size() == 1 ? std::snprintf(to, size, spec.c_str(), stars[0], values...)
                                   : std::snprintf(to, size, spec.c_str(), stars[0], stars[1], values...);
    };
    const int size = print(small, sizeof small);
    big.resize(static_cast<std::size_t>(size) + 1);
    print(big.data(), big.size());
    big.pop_back();
    out += big;
}

double AnyDouble(prop::Random& random) {
    double value = 0;
    std::uint64_t bits = random.Next();
    switch (random.Below(4)) {
    case 0: std::memcpy(&value, &bits, sizeof value); break;
    case 1: value = static_cast<double>(random.Range(-100000, 100000)) / 64.0; break;
    case 2: value = static_cast<double>(random.Range(-9, 9)); break;
    default: value = random.Chance(50) ? 1.0 / 0.0 : -0.0; break;
    }
    // glibc writes "-nan" where the guest's libc writes "nan": one NaN only.
    return value != value ? __builtin_nan("") : value;
}

// One conversion: into the format, onto the arguments, and onto what the host
// writes. A size letter means the guest's type: its long is 32 bits.
void AddConversion(prop::Random& random, Line& line) {
    std::string flags = "%";
    for (const char flag : {'-', '+', ' ', '#', '0'}) {
        if (random.Chance(15)) {
            flags += flag;
        }
    }
    std::vector<int> stars;
    if (random.Chance(15)) {
        // A width or precision written as `*` is an argument, and may be negative.
        flags += "*";
        stars.push_back(static_cast<int>(random.Range(-24, 24)));
    } else if (random.Chance(40)) {
        flags += std::to_string(1 + random.Below(24));
    }
    const std::string without_precision = flags;
    const std::size_t width_stars = stars.size();
    int precision = -1;
    if (random.Chance(15)) {
        flags += ".*";
        precision = static_cast<int>(random.Range(-16, 16));
        stars.push_back(precision);
    } else if (random.Chance(35)) {
        precision = static_cast<int>(random.Below(16));
        flags += "." + std::to_string(precision);
    }
    const auto show = [&](const std::string& value) {
        for (const int star : stars) {
            line.shown += " " + std::to_string(star);
        }
        line.shown += " " + value;
    };
    const auto push_stars = [&] {
        for (const int star : stars) {
            line.Word(static_cast<std::uint32_t>(star));
        }
    };

    const std::uint32_t kind = random.Below(100);
    if (kind < 40) {
        const char letter = "diuxXo"[random.Below(6)];
        const std::uint32_t size = random.Below(8);
        const char* const guest_size[] = {"", "", "l", "z", "t", "h", "hh", "ll"};
        const char* const host_size[] = {"", "", "", "", "", "h", "hh", "ll"};
        const std::uint32_t low = random.Word();
        const std::uint64_t value = (static_cast<std::uint64_t>(random.Word()) << 32) | low;
        const bool wide = size == 7;
        line.format += flags + (wide && random.Chance(20) ? "j" : guest_size[size]) + letter;
        push_stars();
        if (wide) {
            line.Pair(value);
            Print(line.want, flags + "ll" + letter, stars, static_cast<unsigned long long>(value));
        } else {
            line.Word(low);
            Print(line.want, flags + host_size[size] + letter, stars, low);
        }
        show(std::to_string(wide ? value : low));
    } else if (kind < 60) {
        const char letter = "fFeEgGaA"[random.Below(8)];
        const double value = AnyDouble(random);
        std::uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        line.format += flags + (random.Chance(10) ? "L" : random.Chance(10) ? "l" : "") + letter;
        push_stars();
        line.Pair(bits);
        Print(line.want, flags + letter, stars, value);
        show(std::to_string(value));
    } else if (kind < 80) {
        if (random.Chance(5)) {
            stars.resize(width_stars);
            line.format += without_precision + "s";
            push_stars();
            line.Word(0);
            const char* const null = nullptr;
            Print(line.want, without_precision + "s", stars, null);
            show("null");
            return;
        }
        const std::uint32_t length = random.Chance(4) ? 1000 + random.Below(9000) : random.Below(30);
        std::string text;
        for (std::uint32_t i = 0; i < length; ++i) {
            text += static_cast<char>(' ' + random.Below(95));
        }
        line.format += flags + "s";
        push_stars();
        const bool open = precision >= 0 && static_cast<std::uint32_t>(precision) <= length && random.Chance(40);
        if (open && !line.end_taken) {
            // Text a precision bounds needs no terminator: it may end where the
            // memory ends.
            line.end_taken = true;
            const std::uint32_t at = kDataEnd - length;
            std::memcpy(TheWorld().arena.Ptr(at), text.data(), length);
            line.Word(at);
            show("unterminated \"" + text.substr(0, 40) + "\"");
        } else {
            line.Word(line.Place(text.c_str(), text.size() + 1, 1));
            show("\"" + text.substr(0, 40) + "\"(" + std::to_string(length) + ")");
        }
        Print(line.want, flags + "s", stars, text.c_str());
    } else if (kind < 87) {
        std::wstring text;
        const std::uint32_t length = random.Below(12);
        for (std::uint32_t i = 0; i < length; ++i) {
            const std::uint32_t code = random.Chance(50) ? ' ' + random.Below(95) : 1 + random.Below(0x10FFFF);
            text += static_cast<wchar_t>(code >= 0xD800 && code < 0xE000 ? L'?' : static_cast<wchar_t>(code));
        }
        line.format += flags + "ls";
        push_stars();
        line.Word(line.Place(text.c_str(), (text.size() + 1) * 4, 4));
        Print(line.want, flags + "ls", stars, text.c_str());
        show("a wide string of " + std::to_string(length));
    } else if (kind < 93) {
        const bool wide = random.Chance(30);
        const std::uint32_t code = wide ? 1 + random.Below(0xD7FF) : 1 + random.Below(255);
        line.format += flags + (wide ? "lc" : "c");
        push_stars();
        line.Word(code);
        if (wide) {
            Print(line.want, flags + "lc", stars, static_cast<wint_t>(code));
        } else {
            Print(line.want, flags + "c", stars, static_cast<int>(code));
        }
        show("character " + std::to_string(code));
    } else if (kind < 97) {
        // Not null: the host's libc writes "(nil)" and the phone's "0x0".
        const std::uint32_t value = random.Word() | 1;
        const std::string spec = random.Chance(30) ? "%-14p" : random.Chance(30) ? "%14p" : "%p";
        line.format += spec;
        line.Word(value);
        Print(line.want, spec, {}, reinterpret_cast<void*>(static_cast<std::uintptr_t>(value)));
        line.shown += " pointer " + std::to_string(value);
    } else {
        const std::uint32_t before = 0xA5A5A5A5u;
        const std::uint32_t cell = line.Place(&before, sizeof before, 4);
        line.format += "%n";
        line.Word(cell);
        line.counts.emplace_back(cell, static_cast<std::uint32_t>(line.want.size()));
        line.shown += " a count";
    }
}

Line AnyLine(prop::Random& random) {
    Line line;
    const std::uint32_t conversions = 1 + random.Below(5);
    for (std::uint32_t i = 0; i < conversions; ++i) {
        const std::uint32_t text = random.Below(4);
        for (std::uint32_t at = 0; at < text; ++at) {
            const char letter = static_cast<char>(' ' + random.Below(95));
            line.format += letter == '%' ? "%%" : std::string(1, letter);
            line.want += letter;
        }
        AddConversion(random, line);
    }
    return line;
}

std::string Shown(const std::string& text) {
    std::string out = "\"";
    for (const char letter : text.substr(0, 90)) {
        if (letter >= ' ' && letter < 127) {
            out += letter;
        } else {
            char code[8];
            std::snprintf(code, sizeof code, "\\x%02x", static_cast<unsigned>(static_cast<unsigned char>(letter)));
            out += code;
        }
    }
    return out + "\"(" + std::to_string(text.size()) + ")";
}

std::string BrokenCount(const Line& line) {
    for (const auto& [cell, want] : line.counts) {
        std::uint32_t got = 0;
        std::memcpy(&got, TheWorld().arena.Ptr(cell), sizeof got);
        if (got != want) {
            return Shown(line.format) + line.shown + ": %n stored " + std::to_string(got) + ", not " +
                   std::to_string(want);
        }
    }
    return "";
}

// A va_list: the block a variadic function spilled its registers into, and the
// address of the first argument after its `named` ones.
std::uint32_t PlaceList(Line& line, std::uint32_t named) {
    const std::vector<std::uint32_t> words = line.With(std::vector<std::uint32_t>(named, 0x11111111u));
    return line.Place(words.data(), words.size() * 4, 8) + named * 4;
}

// snprintf and vsnprintf: the text, cut at the buffer's size and ended there,
// the full length as the answer, and no byte past the buffer.
std::string Snprintf(prop::Random& random) {
    World& world = TheWorld();
    Line line = AnyLine(random);
    const auto full = static_cast<std::uint32_t>(line.want.size());
    const std::uint32_t capacity = random.Chance(70) ? full + 1 : random.Below(full + 2);
    line.format += '\0';
    const std::uint32_t format = line.Place(line.format.data(), line.format.size(), 1);
    line.format.pop_back();
    const bool list = random.Chance(50);
    const std::uint32_t arguments = list ? PlaceList(line, 1 + random.Below(4)) : 0;
    const std::vector<std::uint32_t> room(full / 4 + 3, 0x5A5A5A5Au);
    const std::uint32_t out = line.Place(room.data(), room.size() * 4, 4);

    const std::uint32_t answer = list ? world.Call("vsnprintf", {out, capacity, format, arguments})
                                      : world.Call("snprintf", line.With({out, capacity, format}));
    std::string want = line.want.substr(0, capacity == 0 ? 0 : capacity - 1);
    want.resize(capacity == 0 ? 0 : want.size() + 1);
    want.append(room.size() * 4 - want.size(), 'Z');
    const std::string got(world.Host(out), room.size() * 4);
    if (got != want || answer != full) {
        return std::string(list ? "vsnprintf " : "snprintf ") + Shown(line.format) + line.shown + ", room " +
               std::to_string(capacity) + ": gave " + Shown(got) + " and " + std::to_string(static_cast<int>(answer)) +
               ", the host " + Shown(want) + " and " + std::to_string(full);
    }
    return BrokenCount(line);
}

// The same for a line an application logs, whichever call it uses: the text,
// its tag, priority and buffer reach the log. liblog cuts a line at 1023 bytes.
std::string LoggedLine(prop::Random& random) {
    World& world = TheWorld();
    Line line = AnyLine(random);
    line.format += '\0';
    const std::uint32_t format = line.Place(line.format.data(), line.format.size(), 1);
    line.format.pop_back();
    const std::string tag = "tag" + std::to_string(random.Below(1000));
    const std::uint32_t tag_at = line.Place(tag.c_str(), tag.size() + 1, 1);
    const auto priority = static_cast<std::uint32_t>(random.Range(4, 6));
    const std::uint32_t buffer = random.Below(5);
    const std::uint32_t call = random.Below(4);
    world.lines.clear();
    const char* const names[] = {"__android_log_print", "__android_log_vprint", "__android_log_buf_print",
                                 "__android_log_buf_vprint"};
    switch (call) {
    case 0: world.Call(names[0], line.With({priority, tag_at, format})); break;
    case 1: world.Call(names[1], {priority, tag_at, format, PlaceList(line, 1 + random.Below(4))}); break;
    case 2: world.Call(names[2], line.With({buffer, priority, tag_at, format})); break;
    default: world.Call(names[3], {buffer, priority, tag_at, format, PlaceList(line, 1 + random.Below(4))}); break;
    }
    const std::string what = std::string(names[call]) + " " + Shown(line.format) + line.shown;
    if (world.lines.size() != 1) {
        return what + ": " + std::to_string(world.lines.size()) + " lines reached the log";
    }
    const LogLine& got = world.lines[0];
    if (got.text.substr(0, 1023) != line.want.substr(0, 1023)) {
        return what + ": logged " + Shown(got.text) + ", the host prints " + Shown(line.want);
    }
    if (got.tag != tag || got.priority != static_cast<std::int32_t>(priority) ||
        (call >= 2 && got.buffer != static_cast<std::int32_t>(buffer))) {
        return what + ": tag " + got.tag + ", priority " + std::to_string(got.priority) + ", buffer " +
               std::to_string(got.buffer);
    }
    return BrokenCount(line);
}

std::string OneInteger(prop::Random& random) {
    std::string flags = "%";
    for (const char flag : {'-', '+', ' ', '#', '0'}) {
        if (random.Chance(25)) {
            flags += flag;
        }
    }
    // A width or precision written as `*` is an argument, and may be negative.
    std::vector<std::uint32_t> words;
    if (random.Chance(25)) {
        flags += "*";
        words.push_back(static_cast<std::uint32_t>(random.Range(-24, 24)));
    } else if (random.Chance(50)) {
        flags += std::to_string(random.Below(24));
    }
    const std::size_t width_words = words.size();
    if (random.Chance(20)) {
        flags += ".*";
        words.push_back(static_cast<std::uint32_t>(random.Range(-16, 16)));
    } else if (random.Chance(40)) {
        flags += "." + std::to_string(random.Below(16));
    }
    const char kind = "diuxXo"[random.Below(6)];
    const bool wide = random.Chance(40);
    const bool with_l = random.Chance(50);
    const std::uint32_t low = random.Word();
    const std::uint32_t high = random.Word();
    const std::uint64_t value = (static_cast<std::uint64_t>(high) << 32) | low;

    // The guest's long is 32 bits: its %ld takes one word, the host's two.
    const std::string guest = flags + (wide ? "ll" : with_l ? "l" : "") + kind;
    char want[128];
    const std::string host = flags + (wide ? "ll" : "") + kind;
    const auto print = [&](auto... stars) {
        if (wide) {
            std::snprintf(want, sizeof want, host.c_str(), stars..., static_cast<unsigned long long>(value));
        } else {
            std::snprintf(want, sizeof want, host.c_str(), stars..., low);
        }
    };
    if (words.empty()) {
        print();
    } else if (words.size() == 1) {
        print(static_cast<int>(words[0]));
    } else {
        print(static_cast<int>(words[0]), static_cast<int>(words[1]));
    }
    std::string stars;
    for (std::size_t i = 0; i < words.size(); ++i) {
        stars += (i < width_words ? ", width " : ", precision ") + std::to_string(static_cast<int>(words[i]));
    }
    words.push_back(low);
    std::size_t read = 0;
    armbat::detail::ArgumentReader arguments;
    arguments.next32 = [&] { return words[read++]; };
    arguments.next64 = [&] { return value; };
    const std::string got = armbat::detail::RenderFormat(arguments, "[" + guest + "]");
    const std::string expected = "[" + std::string(want) + "]";
    return got == expected ? "" : guest + stars + " gave " + got + ", the host " + expected;
}

}  // namespace

int main() {
    // %ls and %lc write UTF-8, as bionic does.
    std::setlocale(LC_CTYPE, "C.UTF-8");
    prop::Check("printf of one integer", 20000, OneInteger);
    prop::Check("snprintf and vsnprintf", 20000, Snprintf);
    prop::Check("a logged line", 20000, LoggedLine);
    return prop::Finish();
}

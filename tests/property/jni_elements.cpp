// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Strings and primitive arrays across the Java bridge
// (runtime/src/jni/jni_bridge.cpp). The guest works on copies in its own
// memory, so every character and element has to arrive whole, and a change
// reaches Java exactly when the release says so.
#include "jni_java.h"
#include "property.h"

using namespace fakejava;

namespace {

Guest* g_guest;

constexpr std::uint32_t kLong = 8192;

// Some strings are of `large` characters and more.
std::vector<jchar> MakeUnits(prop::Random& random, std::uint32_t large) {
    static const std::vector<jchar> edges = {0, 1, 0x7f, 0x80, 0x7ff, 0x800, 0xd83d, 0xde00, 0xfffd, 0xffff};
    const std::uint32_t size = random.Chance(8) ? large + random.Below(large) : random.Below(60);
    std::vector<jchar> units(size);
    const std::uint32_t odd = random.Chance(50) ? 0 : random.Below(100);
    for (jchar& unit : units) {
        if (random.Chance(odd)) {
            unit = random.Chance(50) ? random.Pick(edges) : static_cast<jchar>(random.Word());
        } else {
            unit = static_cast<jchar>('a' + random.Below(26));
        }
    }
    return units;
}

std::string Difference(const std::string& got, const std::string& want) {
    if (got == want) {
        return "";
    }
    std::size_t at = 0;
    while (at < got.size() && at < want.size() && got[at] == want[at]) {
        ++at;
    }
    return std::to_string(got.size()) + " bytes, not " + std::to_string(want.size()) + ", first other byte at " +
           std::to_string(at);
}

std::string GuestMakesStrings(prop::Random& random, std::uint32_t large) {
    Guest& guest = *g_guest;
    const std::vector<jchar> units = MakeUnits(random, large);
    const std::string text = FromUnits(units.data(), units.size());
    const bool wide = random.Chance(30);
    std::uint32_t id = 0;
    if (wide) {
        guest.WriteBytes(Guest::kMemory, units.data(), units.size() * 2);
        id = guest.Env(JNI_ENTRY(NewString), {Guest::kMemory, static_cast<std::uint32_t>(units.size())}).low;
    } else {
        guest.WriteBytes(Guest::kMemory, text.c_str(), text.size() + 1);
        id = guest.Env(JNI_ENTRY(NewStringUTF), {Guest::kMemory}).low;
    }
    const std::string about = wide ? "NewString: " : "NewStringUTF: ";
    const Object* const made = guest.Behind(id);
    if (made == nullptr) {
        return about + "no string";
    }
    const std::string wrong = Difference(made->text, text);
    return wrong.empty() ? J().misuse : about + wrong;
}

std::string ThrownMessage(prop::Random& random, std::uint32_t large) {
    Guest& guest = *g_guest;
    std::vector<jchar> units = MakeUnits(random, large);
    const std::string text = FromUnits(units.data(), units.size());
    const std::uint32_t type = guest.Handle(J().ClassOf("a/Exception")->object);
    guest.WriteBytes(Guest::kMemory, text.c_str(), text.size() + 1);
    if (random.Chance(20)) {
        J().fatal.clear();
        guest.Env(JNI_ENTRY(FatalError), {Guest::kMemory});
        const std::string wrong = Difference(J().fatal, text);
        return wrong.empty() ? J().misuse : "FatalError: " + wrong;
    }
    guest.Env(JNI_ENTRY(ThrowNew), {type, Guest::kMemory});
    const Object* const thrown = J().pending;
    J().pending = nullptr;
    if (thrown == nullptr || thrown->type != "a/Exception") {
        return "nothing was thrown";
    }
    const std::string wrong = Difference(thrown->text, text);
    return wrong.empty() ? J().misuse : "ThrowNew: " + wrong;
}

std::string GuestReadsStrings(prop::Random& random) {
    Guest& guest = *g_guest;
    const std::vector<jchar> units = MakeUnits(random, kLong);
    const std::string text = FromUnits(units.data(), units.size());
    const std::uint32_t id = guest.Handle(J().NewString(text));
    const auto count = static_cast<std::uint32_t>(units.size());
    if (guest.Env(JNI_ENTRY(GetStringLength), {id}).low != count ||
        guest.Env(JNI_ENTRY(GetStringUTFLength), {id}).low != text.size()) {
        return "a string of " + std::to_string(count) + " characters has another length";
    }
    const std::uint32_t utf = guest.Env(JNI_ENTRY(GetStringUTFChars), {id, 0}).low;
    static const std::vector<std::pair<std::size_t, std::size_t>> wides = {
        {JNI_ENTRY(GetStringChars), JNI_ENTRY(ReleaseStringChars)},
        {JNI_ENTRY(GetStringCritical), JNI_ENTRY(ReleaseStringCritical)}};
    const auto [get, release] = random.Pick(wides);
    const std::uint32_t wide = guest.Env(get, {id, 0}).low;
    if (utf == 0 || wide == 0) {
        return "no characters for " + std::to_string(count);
    }
    std::string wrong = Difference(reinterpret_cast<const char*>(guest.arena().Ptr(utf)), text);
    if (!wrong.empty()) {
        return "GetStringUTFChars: " + wrong;
    }
    const auto* const got = reinterpret_cast<const jchar*>(guest.arena().Ptr(wide));
    if (!std::equal(units.begin(), units.end(), got) || got[count] != 0) {
        return "GetStringChars of " + std::to_string(count) + " differs";
    }
    guest.Env(JNI_ENTRY(ReleaseStringUTFChars), {id, utf});
    guest.Env(release, {id, wide});

    // A part, with what is around it left alone.
    const std::uint32_t start = random.Below(count + 1);
    const std::uint32_t length = random.Below(count - start + 1);
    const std::vector<std::uint8_t> filler(0x10000 - 16, 0xa5);
    guest.WriteBytes(Guest::kMemory, filler.data(), filler.size());
    guest.Env(JNI_ENTRY(GetStringRegion), {id, start, length, Guest::kMemory + 2});
    const auto* const part = reinterpret_cast<const jchar*>(guest.arena().Ptr(Guest::kMemory));
    if (!std::equal(units.begin() + start, units.begin() + start + length, part + 1) || part[0] != 0xa5a5 ||
        part[length + 1] != 0xa5a5) {
        return "GetStringRegion " + std::to_string(start) + "+" + std::to_string(length) + " differs";
    }
    guest.Env(JNI_ENTRY(GetStringUTFRegion), {id, start, length, Guest::kMemory});
    wrong = Difference(reinterpret_cast<const char*>(guest.arena().Ptr(Guest::kMemory)),
                       FromUnits(units.data() + start, length));
    if (!wrong.empty()) {
        return "GetStringUTFRegion: " + wrong;
    }
    // One past the end throws, as the specification says.
    guest.Env(random.Chance(50) ? JNI_ENTRY(GetStringRegion) : JNI_ENTRY(GetStringUTFRegion),
              {id, start, count - start + 1, Guest::kMemory});
    if (J().pending == nullptr) {
        return "a region past the end threw nothing";
    }
    J().pending = nullptr;
    return J().misuse;
}

// The characters and elements are copies, so *isCopy is JNI_TRUE. A guest that
// reads JNI_FALSE, or finds its own uninitialised byte, may skip the release.
std::string CopiesSaySo(prop::Random& random) {
    Guest& guest = *g_guest;
    const std::uint32_t text = guest.Handle(J().NewString("text"));
    const std::uint32_t array = guest.Env(JNI_ENTRY(NewIntArray), {4}).low;
    struct Way {
        const char* name;
        std::size_t get;
        std::size_t release;
        bool array;
    };
    static const std::vector<Way> ways = {
        {"GetStringUTFChars", JNI_ENTRY(GetStringUTFChars), JNI_ENTRY(ReleaseStringUTFChars), false},
        {"GetStringChars", JNI_ENTRY(GetStringChars), JNI_ENTRY(ReleaseStringChars), false},
        {"GetStringCritical", JNI_ENTRY(GetStringCritical), JNI_ENTRY(ReleaseStringCritical), false},
        {"GetIntArrayElements", JNI_ENTRY(GetIntArrayElements), JNI_ENTRY(ReleaseIntArrayElements), true},
        {"GetPrimitiveArrayCritical", JNI_ENTRY(GetPrimitiveArrayCritical), JNI_ENTRY(ReleasePrimitiveArrayCritical),
         true}};
    const Way& way = random.Pick(ways);
    const std::uint32_t before = random.Chance(50) ? 0 : 0xa5a5a5a5;
    guest.Write(Guest::kMemory, before);
    const std::uint32_t id = way.array ? array : text;
    const std::uint32_t block = guest.Env(way.get, {id, Guest::kMemory}).low;
    const std::uint32_t after = guest.Read(Guest::kMemory);
    guest.Env(way.release, {id, block, 0});
    if (after != ((before & ~0xffu) | 1)) {
        char out[96];
        std::snprintf(out, sizeof out, "%s left *isCopy at 0x%08x, was 0x%08x", way.name, after, before);
        return out;
    }
    return J().misuse;
}

// ART answers null for a null string.
std::string NullString(prop::Random&) {
    const std::uint32_t id = g_guest->Env(JNI_ENTRY(NewStringUTF), {0}).low;
    return id == 0 ? J().misuse : "NewStringUTF(NULL) made a string";
}

// ---- arrays ------------------------------------------------------------------

struct Element {
    char kind;
    std::size_t make, get, release, read, write;
};
#define ELEMENT(Kind, Name)                                                                                     \
    {Kind, JNI_ENTRY(New##Name##Array), JNI_ENTRY(Get##Name##ArrayElements), JNI_ENTRY(Release##Name##ArrayElements), \
     JNI_ENTRY(Get##Name##ArrayRegion), JNI_ENTRY(Set##Name##ArrayRegion)}
const std::vector<Element> kElements = {ELEMENT('Z', Boolean), ELEMENT('B', Byte), ELEMENT('C', Char),
                                        ELEMENT('S', Short),   ELEMENT('I', Int),  ELEMENT('J', Long),
                                        ELEMENT('F', Float),   ELEMENT('D', Double)};

struct Array {
    const Element* element = nullptr;
    std::uint32_t id = 0;
    Object* object = nullptr;
    std::vector<std::uint8_t> want;  // Java's bytes
    // What the guest holds, if it does.
    std::uint32_t block = 0;
    bool critical = false;
    std::vector<std::uint8_t> held;
};

// Several arrays, several of them held at once. The guest writes into its
// blocks; release mode 0 and JNI_COMMIT carry that to Java, JNI_ABORT does not,
// and a block stays the guest's after JNI_COMMIT.
std::string ArraysCarryTheirElements(prop::Random& random) {
    Guest& guest = *g_guest;
    std::vector<Array> arrays(1 + random.Below(4));
    for (Array& array : arrays) {
        array.element = &random.Pick(kElements);
        const std::uint32_t length = random.Below(random.Chance(10) ? 3000 : 20);
        array.id = guest.Env(array.element->make, {length}).low;
        array.object = guest.Behind(array.id);
        array.want.assign(length * Width(array.element->kind), 0);
        if (array.object == nullptr || array.object->type[1] != array.element->kind ||
            array.object->bytes != array.want) {
            return std::string("no new array of ") + array.element->kind;
        }
        for (std::uint8_t& byte : array.want) {
            byte = static_cast<std::uint8_t>(random.Below(256));
        }
        array.object->bytes = array.want;
    }
    std::string about;
    for (std::uint32_t step = 0; step < 25; ++step) {
        Array& array = arrays[random.Below(static_cast<std::uint32_t>(arrays.size()))];
        const std::uint32_t width = static_cast<std::uint32_t>(Width(array.element->kind));
        const auto length = static_cast<std::uint32_t>(array.want.size()) / width;
        about = std::string(1, array.element->kind) + "[" + std::to_string(length) + "], step " + std::to_string(step) + ": ";
        const std::uint32_t what = random.Below(100);
        if (what < 40 && array.block == 0) {
            array.critical = random.Chance(40);
            array.block = guest.Env(array.critical ? JNI_ENTRY(GetPrimitiveArrayCritical) : array.element->get,
                                    {array.id, 0}).low;
            array.held = array.want;
            if (array.block == 0) {
                return about + "no elements";
            }
        } else if (what < 60 && array.block != 0) {
            for (std::uint32_t i = random.Below(8); i < array.held.size(); i += 1 + random.Below(32)) {
                array.held[i] = static_cast<std::uint8_t>(random.Below(256));
            }
            guest.WriteBytes(array.block, array.held.data(), array.held.size());
        } else if (what < 85 && array.block != 0) {
            static const std::vector<std::uint32_t> modes = {0, 0, JNI_COMMIT, JNI_ABORT};
            const std::uint32_t mode = random.Pick(modes);
            // Code that walks its pointer gives back the end or the middle.
            const std::uint32_t walked = random.Chance(20) ? random.Below(length + 1) * width : 0;
            guest.Env(array.critical ? JNI_ENTRY(ReleasePrimitiveArrayCritical) : array.element->release,
                      {array.id, array.block + (walked < array.held.size() ? walked : 0), mode});
            if (mode != JNI_ABORT) {
                array.want = array.held;
            }
            if (mode != JNI_COMMIT) {
                array.block = 0;
            }
        } else if (what >= 85) {
            const bool writes = random.Chance(50);
            const std::uint32_t start = random.Below(length + 1);
            const bool outside = random.Chance(20);
            const std::uint32_t count = outside ? length - start + 1 + random.Below(3) : random.Below(length - start + 1);
            std::vector<std::uint8_t> bytes((count + 1) * width, 0xa5);
            if (writes) {
                for (std::uint8_t& byte : bytes) {
                    byte = static_cast<std::uint8_t>(random.Below(256));
                }
            }
            guest.WriteBytes(Guest::kMemory, bytes.data(), bytes.size());
            guest.Env(writes ? array.element->write : array.element->read, {array.id, start, count, Guest::kMemory});
            if ((J().pending != nullptr) != outside) {
                return about + (outside ? "a region outside threw nothing" : "a region inside threw");
            }
            J().pending = nullptr;
            if (writes && !outside) {
                std::copy_n(bytes.begin(), count * width, array.want.begin() + start * width);
            } else if (!writes) {
                if (!outside) {
                    std::copy_n(array.want.begin() + start * width, count * width, bytes.begin());
                }
                if (!bytes.empty() &&
                    std::memcmp(guest.arena().Ptr(Guest::kMemory), bytes.data(), bytes.size()) != 0) {
                    return about + "a region read " + std::to_string(start) + "+" + std::to_string(count) + " differs";
                }
            }
        }
        for (const Array& each : arrays) {
            if (each.object->bytes != each.want) {
                return about + "Java's " + each.element->kind + " array differs";
            }
            if (each.block != 0 && !each.held.empty() &&
                std::memcmp(guest.arena().Ptr(each.block), each.held.data(), each.held.size()) != 0) {
                return about + "the guest's elements of " + each.element->kind + " changed under it";
            }
        }
    }
    for (const Array& array : arrays) {
        if (array.block != 0) {
            guest.Env(array.critical ? JNI_ENTRY(ReleasePrimitiveArrayCritical) : array.element->release,
                      {array.id, array.block, JNI_ABORT});
        }
    }
    return J().misuse.empty() ? "" : about + J().misuse;
}

}  // namespace

int main() {
    g_guest = new Guest;
    g_guest->Run([] {
        Check("a string the guest makes is whole", 400,
              [](prop::Random& random) { return GuestMakesStrings(random, 1000); });
        Check("the message the guest throws is whole", 200,
              [](prop::Random& random) { return ThrownMessage(random, 1000); });
        Check("a string over 8,191 bytes is whole", 200, [](prop::Random& random) {
            return random.Chance(50) ? GuestMakesStrings(random, kLong) : ThrownMessage(random, kLong);
        });
        Check("a string the guest reads is whole", 400, GuestReadsStrings);
        Check("a copy says it is one", 100, CopiesSaySo);
        Check("no string from a null pointer", 1, NullString);
        Check("an array's elements go where the release says", 1200, ArraysCarryTheirElements);
    });
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

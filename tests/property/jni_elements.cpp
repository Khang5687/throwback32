// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Strings and primitive arrays across the Java bridge
// (runtime/src/jni/jni_bridge.cpp). The guest works on copies in its own
// memory, so every character and element has to arrive whole, and a change
// reaches Java exactly when the release says so.
#include <set>

#include "armbat/guest_memory.h"
#include "armbat/hle.h"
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

// ---- copies over hours of play ------------------------------------------------

// Java's side of the copies: one text or one byte array of a single letter.
struct Source {
    std::uint32_t id = 0;
    std::uint32_t length = 0;
    char letter = 0;
    bool array = false;
};

struct Copy {
    std::size_t release = 0;
    std::uint32_t id = 0;
    std::uint32_t at = 0;
    std::uint32_t bytes = 0;
    std::uint32_t stamp = 0;
};

constexpr std::uint32_t kLargest = 16u << 20;  // more than the whole data area

const std::vector<Source>& Sources() {
    static const std::vector<Source> sources = [] {
        std::vector<Source> made;
        for (const std::uint32_t length : {10u, 60u, 1000u, 8000u, 60000u, 300000u, 1500000u, kLargest}) {
            for (const bool array : {false, true}) {
                if (length == kLargest && !array) {
                    continue;
                }
                const char letter = static_cast<char>('a' + made.size());
                Object* const object = array ? J().New("[B") : J().NewString(std::string(length, letter));
                if (array) {
                    object->bytes.assign(length, static_cast<std::uint8_t>(letter));
                }
                // A global reference: the bridge drops a local one of its own accord.
                const std::uint32_t local = g_guest->Handle(object);
                made.push_back({g_guest->Env(JNI_ENTRY(NewGlobalRef), {local}).low, length, letter, array});
            }
        }
        return made;
    }();
    return sources;
}

// The guest gets one copy, whole, and writes its own stamp on both ends.
std::string TakeCopy(prop::Random& random, const Source& source, std::uint32_t stamp, Copy* copy) {
    struct Way {
        std::size_t get, release;
        std::uint32_t width;
    };
    static const std::vector<Way> texts = {
        {JNI_ENTRY(GetStringUTFChars), JNI_ENTRY(ReleaseStringUTFChars), 1},
        {JNI_ENTRY(GetStringChars), JNI_ENTRY(ReleaseStringChars), 2},
        {JNI_ENTRY(GetStringCritical), JNI_ENTRY(ReleaseStringCritical), 2}};
    static const std::vector<Way> arrays = {
        {JNI_ENTRY(GetByteArrayElements), JNI_ENTRY(ReleaseByteArrayElements), 1},
        {JNI_ENTRY(GetPrimitiveArrayCritical), JNI_ENTRY(ReleasePrimitiveArrayCritical), 1}};
    Guest& guest = *g_guest;
    const Way& way = random.Pick(source.array ? arrays : texts);
    const std::uint32_t at = guest.Env(way.get, {source.id, 0}).low;
    if (at == 0) {
        return "no copy of " + std::to_string(source.length) + " characters";
    }
    const std::uint32_t bytes = source.length * way.width;
    const auto* const got = reinterpret_cast<const std::uint8_t*>(guest.arena().Ptr(at));
    for (std::uint32_t i = 0; i < bytes; i += way.width) {
        if (got[i] != static_cast<std::uint8_t>(source.letter) || (way.width == 2 && got[i + 1] != 0)) {
            return "a copy of " + std::to_string(source.length) + " differs at " + std::to_string(i);
        }
    }
    guest.Write(at, stamp);
    guest.Write(at + bytes - 4, stamp);
    *copy = {way.release, source.id, at, bytes, stamp};
    return "";
}

std::string GiveBack(const Copy& copy) {
    Guest& guest = *g_guest;
    if (guest.Read(copy.at) != copy.stamp || guest.Read(copy.at + copy.bytes - 4) != copy.stamp) {
        return "a copy of " + std::to_string(copy.bytes) + " bytes changed while the guest held it";
    }
    guest.Env(copy.release, {copy.id, copy.at, JNI_ABORT});
    return "";
}

// Thousands of copies of any size, a few held at a time. One larger than the
// data area gives its memory back to the guest.
std::string CopiesComeAndGo(prop::Random& random) {
    std::vector<Copy> held;
    std::string broke;
    for (std::uint32_t step = 1; step <= 1500 && broke.empty(); ++step) {
        if (held.size() == 12 || (!held.empty() && random.Chance(50))) {
            const std::uint32_t at = random.Below(static_cast<std::uint32_t>(held.size()));
            const Copy copy = held[at];
            held.erase(held.begin() + at);
            broke = GiveBack(copy);
            if (broke.empty() && copy.bytes == kLargest && g_guest->arena().IsMapped(copy.at, 4096)) {
                broke = "a released copy of 16 MiB is still mapped";
            }
            continue;
        }
        const bool any = random.Chance(2);
        const auto count = static_cast<std::uint32_t>(Sources().size());
        const Source& source = Sources()[random.Below(any ? count : count - 3)];
        Copy copy;
        broke = TakeCopy(random, source, step, &copy);
        if (broke.empty()) {
            held.push_back(copy);
        }
    }
    for (const Copy& copy : held) {
        const std::string wrong = GiveBack(copy);
        broke = broke.empty() ? wrong : broke;
    }
    return broke.empty() ? J().misuse : broke;
}

// A game that never gives a copy back: each one stays whole, past the data area.
std::string CopiesNeverGivenBack(prop::Random& random) {
    std::vector<Copy> held;
    std::string broke;
    for (std::uint32_t total = 0; total < (40u << 20) && broke.empty();) {
        const Source& source = Sources()[random.Below(random.Chance(5) ? 12 : 4)];
        Copy copy;
        broke = TakeCopy(random, source, static_cast<std::uint32_t>(held.size()) + 1, &copy);
        if (broke.empty()) {
            held.push_back(copy);
            total += copy.bytes;
        } else {
            broke += ", after " + std::to_string(held.size()) + " copies, " + std::to_string(total) + " bytes";
        }
    }
    for (const Copy& copy : held) {
        const std::string wrong = GiveBack(copy);
        broke = broke.empty() ? wrong : broke;
    }
    return broke.empty() ? J().misuse : broke;
}

// The guest may drop its reference before it releases the elements.
std::string ReleasedAfterTheReference(prop::Random&) {
    Guest& guest = *g_guest;
    Object* const array = J().New("[B");
    array->bytes.assign(100000, 1);
    std::set<std::uint32_t> places;
    for (int i = 0; i < 50; ++i) {
        const std::uint32_t id = guest.Handle(array);
        const std::uint32_t at = guest.Env(JNI_ENTRY(GetPrimitiveArrayCritical), {id, 0}).low;
        places.insert(at);
        guest.Env(JNI_ENTRY(DeleteLocalRef), {id});
        guest.Env(JNI_ENTRY(ReleasePrimitiveArrayCritical), {id, at, 0});
    }
    if (places.size() != 1 || places.count(0) != 0) {
        return "50 copies, one at a time, took " + std::to_string(places.size()) + " places";
    }
    return J().misuse;
}

}  // namespace

int main() {
    g_guest = new Guest;
    // The guest's mmap window, which a container with bionic sets up. Never
    // deleted: the container's threads outlive main.
    armbat::SetGuestMemory(
        new armbat::GuestMemory(g_guest->arena(), 0x70000000, 0xa0000000, 0xa0000000, 0xa1000000));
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
        Check("copies of any size come and go for hours", 6, CopiesComeAndGo);
        Check("a game may keep every copy it got", 2, CopiesNeverGivenBack);
        Check("elements released after their reference are freed", 1, ReleasedAfterTheReference);
    });
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

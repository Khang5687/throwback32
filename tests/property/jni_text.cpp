// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Texts a game hands to Java (runtime/src/jni/jni_bridge.cpp, ModifiedUtf8).
// A game's bytes are not always modified UTF-8. ART reads any bytes, but in a
// debuggable app it checks them first and ends the process for bad ones: Angry
// Birds Go closed at NewStringUTF("... StatusCode \374"). So Java gets a text
// that passes the check, with the characters ART reads in the game's bytes.
#include "jni_java.h"
#include "property.h"

using namespace fakejava;

namespace {

Guest* g_guest;

// The game's bytes and the characters ART reads in them.
struct Text {
    std::string bytes;
    std::vector<jchar> units;
};

// The low `count` bits of a byte as binary digits, and the number some make.
std::uint32_t Number(const std::string& digits) { return static_cast<std::uint32_t>(std::stoul(digits, nullptr, 2)); }
std::string Digits(unsigned char byte, int count) {
    std::string digits;
    for (int bit = count - 1; bit >= 0; --bit) {
        digits += (byte >> bit) % 2 == 1 ? '1' : '0';
    }
    return digits;
}

// A lead byte with the top bits 10 or 110 has one byte after it, 1110 has two,
// 1111 has three, whatever those bytes are.
int After(unsigned char lead) { return lead < 0x80 ? 0 : Digits(lead, 6)[0] == '0' ? 1 : lead % 32 < 16 ? 2 : 3; }

void AddSequence(Text* text, unsigned char lead, const std::vector<unsigned char>& rest) {
    std::string digits = Digits(lead, rest.size() == 1 ? 5 : 4);
    text->bytes += static_cast<char>(lead);
    for (const unsigned char byte : rest) {
        digits += Digits(byte, 6);
        text->bytes += static_cast<char>(byte);
    }
    const std::uint32_t code = Number(digits);
    if (rest.size() < 3) {
        text->units.push_back(static_cast<jchar>(code));
        return;
    }
    text->units.push_back(static_cast<jchar>(0xd800 + code / 0x400 - 0x10000 / 0x400));
    text->units.push_back(static_cast<jchar>(0xdc00 + code % 0x400));
}

unsigned char AnyByte(prop::Random& random) { return static_cast<unsigned char>(1 + random.Below(255)); }

Text MakeText(prop::Random& random, bool ascii) {
    Text text;
    const std::uint32_t parts = random.Below(12);
    for (std::uint32_t part = 0; part < parts; ++part) {
        const std::uint32_t kind = ascii ? 0 : random.Below(4);
        if (kind == 0) {
            for (std::uint32_t left = random.Below(random.Chance(10) ? 400 : 12); left > 0; --left) {
                text.bytes += static_cast<char>(1 + random.Below(127));
                text.units.push_back(static_cast<jchar>(text.bytes.back()));
            }
        } else if (kind == 1) {  // a good one of two or three bytes
            const jchar unit = static_cast<jchar>(random.Chance(20) ? 0 : 0x80 + random.Below(0xff80));
            text.bytes += FromUnits(&unit, 1);
            text.units.push_back(unit);
        } else if (kind == 2) {  // plain UTF-8 of four: an emoji
            const std::uint32_t code = 0x10000 + random.Below(0x100000);
            AddSequence(&text, static_cast<unsigned char>(0xf0 | (code >> 18)),
                        {static_cast<unsigned char>(0x80 | ((code >> 12) & 0x3f)),
                         static_cast<unsigned char>(0x80 | ((code >> 6) & 0x3f)),
                         static_cast<unsigned char>(0x80 | (code & 0x3f))});
        } else {  // any lead byte with anything behind it
            const auto lead = static_cast<unsigned char>(0x80 + random.Below(0x80));
            std::vector<unsigned char> rest(static_cast<std::size_t>(After(lead)));
            for (unsigned char& byte : rest) {
                byte = AnyByte(random);
            }
            AddSequence(&text, lead, rest);
        }
    }
    if (!ascii && random.Chance(40)) {  // the text ends inside a sequence
        const auto lead = static_cast<unsigned char>(0x80 + random.Below(0x80));
        text.bytes += static_cast<char>(lead);
        for (std::uint32_t left = random.Below(static_cast<std::uint32_t>(After(lead))); left > 0; --left) {
            text.bytes += static_cast<char>(AnyByte(random));
        }
        text.units.push_back('?');
    }
    return text;
}

std::string Hex(const std::string& bytes) {
    std::string out;
    char part[4];
    for (const char c : bytes) {
        std::snprintf(part, sizeof part, "%02x ", static_cast<unsigned char>(c));
        out += part;
    }
    return out;
}

// NewStringUTF, ThrowNew and FatalError of `text`; "" when Java has it right.
std::string Arrives(const Text& text) {
    Guest& guest = *g_guest;
    const std::string want = FromUnits(text.units.data(), text.units.size());
    guest.WriteBytes(Guest::kMemory, text.bytes.c_str(), text.bytes.size() + 1);

    const Object* const made = guest.Behind(guest.Env(JNI_ENTRY(NewStringUTF), {Guest::kMemory}).low);
    if (made == nullptr || made->text != want) {
        return "NewStringUTF of " + Hex(text.bytes) + "made " + (made == nullptr ? "nothing" : Hex(made->text)) +
               ", not " + Hex(want);
    }
    const std::uint32_t type = guest.Handle(J().ClassOf("a/Exception")->object);
    guest.Env(JNI_ENTRY(ThrowNew), {type, Guest::kMemory});
    const Object* const thrown = J().pending;
    J().pending = nullptr;
    if (thrown == nullptr || thrown->text != want) {
        return "ThrowNew of " + Hex(text.bytes) + "threw " + (thrown == nullptr ? "nothing" : Hex(thrown->text));
    }
    J().fatal.clear();
    guest.Env(JNI_ENTRY(FatalError), {Guest::kMemory});
    if (J().fatal != want) {
        return "FatalError of " + Hex(text.bytes) + "said " + Hex(J().fatal);
    }
    return J().misuse.empty() ? "" : J().misuse + ": " + Hex(text.bytes);
}

// No lookup hands ART a name it would end the process for.
std::string Lookups(prop::Random& random) {
    Guest& guest = *g_guest;
    const Text text = MakeText(random, false);
    guest.WriteBytes(Guest::kMemory, text.bytes.c_str(), text.bytes.size() + 1);
    guest.Env(JNI_ENTRY(FindClass), {Guest::kMemory});
    J().pending = nullptr;
    const std::uint32_t type = guest.Handle(J().ClassOf("a/Exception")->object);
    for (const std::size_t entry : {JNI_ENTRY(GetMethodID), JNI_ENTRY(GetStaticMethodID), JNI_ENTRY(GetFieldID),
                                    JNI_ENTRY(GetStaticFieldID)}) {
        guest.Env(entry, {type, Guest::kMemory, Guest::kMemory});
        J().pending = nullptr;
    }
    return J().misuse.empty() ? "" : J().misuse + ": " + Hex(text.bytes);
}

std::string Exactly(const std::string& bytes, const std::vector<jchar>& units) { return Arrives(Text{bytes, units}); }

}  // namespace

int main() {
    g_guest = new Guest;
    g_guest->Run([] {
        Check("a byte that starts nothing, at the end", 1,
              [](prop::Random&) { return Exactly("Code \374", {'C', 'o', 'd', 'e', ' ', '?'}); });
        Check("a byte that starts nothing, in the middle", 1,
              [](prop::Random&) { return Exactly("\374abcd", {0xe446, 0xdca3, 'd'}); });
        Check("a letter cut off by the end", 1,
              [](prop::Random&) { return Exactly("a\xe2\x82", {'a', '?'}); });
        Check("an emoji in four bytes", 1,
              [](prop::Random&) { return Exactly("\xf0\x9f\x98\x80!", {0xd83d, 0xde00, '!'}); });
        Check("Java reads a game's text as ART does", 2000,
              [](prop::Random& random) { return Arrives(MakeText(random, random.Chance(10))); });
        Check("a name to look up is always a text", 1000, Lookups);
    });
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

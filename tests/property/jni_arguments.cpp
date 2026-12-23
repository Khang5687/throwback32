// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Arguments and answers across the Java bridge (runtime/src/jni/jni_bridge.cpp).
// The guest passes them as the ARM procedure call standard says: words in
// r0-r3 and then on the stack, a 64-bit value on an even word. Java's side
// passes them in arm64 registers. For any signature each value arrives whole,
// in both directions.
#include "jni_java.h"
#include "property.h"

using namespace fakejava;

namespace {

Guest* g_guest;

const char kLetters[] = "ZBCSIJFDL";

struct Value {
    char kind = 'I';
    std::uint64_t bits = 0;     // the value's own bytes, the rest zero
    Object* object = nullptr;   // of an 'L'
};

std::size_t SizeOf(char kind) { return kind == 'L' ? 8 : Width(kind); }

std::uint64_t RandomBits(prop::Random& random) {
    static const std::vector<std::uint64_t> edges = {0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0x7fffffff, 0x80000000,
                                                     0xffffffff, 0x100000000, 0x7fffffffffffffff, 0x8000000000000000,
                                                     0xffffffffffffffff, 0x3fc000003f800000};
    return random.Chance(30) ? random.Pick(edges) : random.Next();
}

std::uint64_t Cut(char kind, std::uint64_t bits) {
    const std::size_t size = SizeOf(kind);
    return size == 8 ? bits : bits & ((std::uint64_t{1} << (size * 8)) - 1);
}

std::string DescriptorFor(prop::Random& random, char kind) {
    static const std::vector<std::string> objects = {"Ljava/lang/String;", "Ljava/lang/Object;", "[I", "[[D",
                                                     "[Ljava/lang/String;", "La/J;"};
    return kind == 'L' ? random.Pick(objects) : std::string(1, kind);
}

Value MakeValue(prop::Random& random, char kind) {
    Value value;
    value.kind = kind;
    if (kind == 'L') {
        value.object = random.Chance(20) ? nullptr : J().New("a/Thing");
        return value;
    }
    value.bits = Cut(kind, RandomBits(random));
    if (kind == 'Z') {
        value.bits &= 1;
    }
    if (kind == 'F') {
        // A float goes through a double on its way as a variable argument, so
        // a signalling NaN would come back quiet, on a device too.
        float number = 0;
        std::memcpy(&number, &value.bits, 4);
        if (number != number) {
            value.bits = 0x7fc00000;
        }
    }
    return value;
}

// An integer as a caller leaves it in a register.
std::uint32_t Extended(const Value& value) {
    switch (value.kind) {
        case 'B': return static_cast<std::uint32_t>(static_cast<std::int8_t>(value.bits));
        case 'S': return static_cast<std::uint32_t>(static_cast<std::int16_t>(value.bits));
        default: return static_cast<std::uint32_t>(value.bits);
    }
}

// The words of an ARM call, the argument number counting from r0.
struct ArmWords {
    std::vector<std::uint32_t> words;
    void Add(std::uint32_t word) { words.push_back(word); }
    void AddWide(std::uint64_t value) {
        if (words.size() % 2 != 0) {
            words.push_back(0xc0ffee00);  // left out, whatever was there
        }
        words.push_back(static_cast<std::uint32_t>(value));
        words.push_back(static_cast<std::uint32_t>(value >> 32));
    }
};

std::string Describe(const Value& value) {
    char text[64];
    std::snprintf(text, sizeof text, "%c:0x%llx%s", value.kind, static_cast<unsigned long long>(value.bits),
                  value.kind != 'L' ? "" : value.object == nullptr ? " null" : " object");
    return text;
}

std::string SignatureOf(prop::Random& random, const std::vector<Value>& values, char result) {
    std::string signature = "(";
    for (const Value& value : values) {
        signature += DescriptorFor(random, value.kind);
    }
    return signature + ")" + (result == 'V' ? "V" : DescriptorFor(random, result));
}

std::vector<Value> MakeValues(prop::Random& random) {
    std::vector<Value> values(random.Below(random.Chance(10) ? 30 : 8));
    for (Value& value : values) {
        value = MakeValue(random, kLetters[random.Below(9)]);
    }
    return values;
}

std::string Mismatch(const Value& want, const jvalue& got, Object* object) {
    if (want.kind == 'L') {
        return object == want.object ? "" : "the wrong object";
    }
    std::uint64_t bits = 0;
    std::memcpy(&bits, &got, sizeof bits);
    bits = Cut(want.kind, bits);
    if (bits == want.bits) {
        return "";
    }
    char text[80];
    std::snprintf(text, sizeof text, "0x%llx, not %s", static_cast<unsigned long long>(bits), Describe(want).c_str());
    return text;
}

// The guest's view of an answer: small integers fill r0, a long or a double is
// in r0 and r1, an object is a handle.
std::string AnswerMismatch(const Value& want, Pair got) {
    if (want.kind == 'V') {
        return "";
    }
    if (want.kind == 'L') {
        return g_guest->Behind(got.low) == want.object ? "" : "answered the wrong object";
    }
    const std::uint64_t bits = SizeOf(want.kind) == 8 ? got.Wide() : got.low;
    const std::uint64_t whole = SizeOf(want.kind) == 8 ? want.bits : Extended(want);
    if (bits == whole) {
        return "";
    }
    char text[80];
    std::snprintf(text, sizeof text, "answered 0x%llx, not %s", static_cast<unsigned long long>(bits),
                  Describe(want).c_str());
    return text;
}

// ---- the guest calls Java ----------------------------------------------------

std::string GuestCallsJava(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    const std::vector<Value> values = MakeValues(random);
    static const char kResults[] = {'L', 'Z', 'B', 'C', 'S', 'I', 'J', 'F', 'D', 'V'};
    const std::uint32_t result = random.Below(10);
    const int family = static_cast<int>(random.Below(4));  // instance, nonvirtual, static, NewObject
    const std::uint32_t form = random.Below(3);            // plain, va_list, jvalue array
    static int made = 0;
    Class* const type = java.ClassOf("a/Called" + std::to_string(++made));
    Method* const method = java.AddMethod(
        type, family == 3 ? "<init>" : "called",
        SignatureOf(random, values, family == 3 ? 'V' : kResults[result]), family == 2);
    const Value answer = MakeValue(random, family == 3 ? 'V' : kResults[result]);
    java.answer = jvalue{};
    std::memcpy(&java.answer, &answer.bits, 8);
    java.object_answer = answer.object;

    const std::uint32_t class_handle = guest.Handle(type->object);
    Object* const self = java.New(type->name);
    const std::uint32_t self_handle = guest.Handle(self);
    std::vector<std::uint32_t> handles;
    for (const Value& value : values) {
        handles.push_back(value.object != nullptr ? guest.Handle(value.object) : 0);
    }
    const std::string name = method->name;
    guest.WriteBytes(Guest::kMemory, name.c_str(), name.size() + 1);
    guest.WriteBytes(Guest::kMemory + 64, method->signature.c_str(), method->signature.size() + 1);
    const std::uint32_t id = guest.Env(family == 2 ? JNI_ENTRY(GetStaticMethodID) : JNI_ENTRY(GetMethodID),
                                       {class_handle, Guest::kMemory, Guest::kMemory + 64}).low;
    if (id == 0) {
        return "no id for " + method->signature;
    }

    ArmWords words;
    words.Add(guest.jni.GuestEnv());
    if (family < 2) {
        words.Add(self_handle);
    }
    if (family != 0) {
        words.Add(class_handle);
    }
    words.Add(id);
    if (form == 0) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            const Value& value = values[i];
            if (value.kind == 'F') {
                float number = 0;
                std::memcpy(&number, &value.bits, 4);
                const double promoted = number;
                std::uint64_t bits = 0;
                std::memcpy(&bits, &promoted, 8);
                words.AddWide(bits);
            } else if (SizeOf(value.kind) == 8 && value.kind != 'L') {
                words.AddWide(value.bits);
            } else {
                words.Add(value.kind == 'L' ? handles[i] : Extended(value));
            }
        }
    } else {
        std::uint32_t at = Guest::kMemory + 0x1000;
        if (form == 1) {
            at += random.Below(4) * 4;  // a va_list starts on any word
        }
        words.Add(at);
        for (std::size_t i = 0; i < values.size(); ++i) {
            const Value& value = values[i];
            if (form == 2) {
                // A jvalue is a union of eight bytes; only the member is set.
                std::uint64_t slot = random.Next();
                const std::uint64_t bits = value.kind == 'L' ? handles[i] : value.bits;
                std::memcpy(&slot, &bits, value.kind == 'L' ? 4 : SizeOf(value.kind));
                guest.WriteBytes(at, &slot, 8);
                at += 8;
                continue;
            }
            std::uint64_t bits = value.bits;
            if (value.kind == 'F') {
                float number = 0;
                std::memcpy(&number, &value.bits, 4);
                const double promoted = number;
                std::memcpy(&bits, &promoted, 8);
            }
            if (value.kind == 'J' || value.kind == 'D' || value.kind == 'F') {
                at = (at + 7) / 8 * 8;
                guest.WriteBytes(at, &bits, 8);
                at += 8;
            } else {
                guest.Write(at, value.kind == 'L' ? handles[i] : Extended(value));
                at += 4;
            }
        }
    }
    static const std::size_t kFirst[] = {JNI_ENTRY(CallObjectMethod), JNI_ENTRY(CallNonvirtualObjectMethod),
                                         JNI_ENTRY(CallStaticObjectMethod)};
    const std::size_t entry =
        family == 3 ? JNI_ENTRY(NewObject) + form : kFirst[family] + result * 3 + form;
    const int before = java.last.count;
    const int locals = java.live['L'];
    const Pair got = guest.Env(entry, {words.words.begin() + 1, words.words.end()});

    static const char* const kForms[] = {" plain", " va_list", " jvalue"};
    static const char* const kFamilies[] = {"", " nonvirtual", " static", " constructor"};
    const std::string about = method->signature + kFamilies[family] + kForms[form] + ": ";
    const Call& call = java.last;
    if (call.count != before + 1 || call.method != method) {
        return about + "the method was not called once";
    }
    if (call.self != (family == 2 || family == 3 ? type->object : self) ||
        call.family != (family == 3 ? 0 : family) || call.result != (family == 3 ? 'N' : kResults[result])) {
        return about + "called on the wrong object or as the wrong kind";
    }
    for (std::size_t i = 0; i < values.size(); ++i) {
        const std::string wrong =
            Mismatch(values[i], call.arguments[i], values[i].kind == 'L' ? java.Get(call.arguments[i].l, "the test") : nullptr);
        if (!wrong.empty()) {
            return about + "argument " + std::to_string(i) + " is " + wrong;
        }
    }
    if (family == 3 && (guest.Behind(got.low) == nullptr || guest.Behind(got.low)->type != type->name)) {
        return about + "no new object";
    }
    const std::string wrong = AnswerMismatch(answer, got);
    if (!wrong.empty()) {
        return about + wrong;
    }
    // A thread that never returns to Java never gets its local references
    // freed, so the bridge gives back each one a call answered.
    if (java.live['L'] != locals) {
        return about + "left " + std::to_string(java.live['L'] - locals) + " local references in Java";
    }
    return java.misuse;
}

// ---- fields ------------------------------------------------------------------

std::string FieldsKeepTheirValue(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    Class* const type = java.ClassOf("a/Fields");
    const char kind = kLetters[random.Below(9)];
    Field field;
    field.name = "field" + std::to_string(type->fields.size());
    field.signature = DescriptorFor(random, kind);
    field.is_static = random.Chance(50);
    type->fields.push_back(field);
    Field& made = type->fields.back();
    const Value value = MakeValue(random, kind);

    const std::uint32_t class_handle = guest.Handle(type->object);
    const std::uint32_t receiver = made.is_static ? class_handle : guest.Handle(java.New("a/Fields"));
    guest.WriteBytes(Guest::kMemory, made.name.c_str(), made.name.size() + 1);
    guest.WriteBytes(Guest::kMemory + 64, made.signature.c_str(), made.signature.size() + 1);
    const std::uint32_t id = guest.Env(made.is_static ? JNI_ENTRY(GetStaticFieldID) : JNI_ENTRY(GetFieldID),
                                       {class_handle, Guest::kMemory, Guest::kMemory + 64}).low;
    // Object, Boolean, Byte, Char, Short, Int, Long, Float, Double.
    const std::size_t index = static_cast<std::size_t>(std::string("LZBCSIJFD").find(kind));
    ArmWords words;
    words.Add(guest.jni.GuestEnv());
    words.Add(receiver);
    words.Add(id);
    if (kind == 'J' || kind == 'D') {
        words.AddWide(value.bits);
    } else {
        words.Add(kind == 'L' ? (value.object != nullptr ? guest.Handle(value.object) : 0) : Extended(value));
    }
    guest.Env((made.is_static ? JNI_ENTRY(SetStaticObjectField) : JNI_ENTRY(SetObjectField)) + index,
              {words.words.begin() + 1, words.words.end()});
    const std::string about = std::string(made.is_static ? "static " : "") + made.signature + " field: ";
    const std::string wrong = Mismatch(value, made.value, made.object);
    if (!wrong.empty()) {
        return about + "set to " + wrong;
    }
    const Value next = MakeValue(random, kind);
    made.value = jvalue{};
    std::memcpy(&made.value, &next.bits, 8);
    made.object = next.object;
    const Pair got = guest.Env((made.is_static ? JNI_ENTRY(GetStaticObjectField) : JNI_ENTRY(GetObjectField)) + index,
                               {receiver, id});
    const std::string read = AnswerMismatch(next, got);
    return !read.empty() ? about + read : java.misuse;
}

// Android answers one id for one method or field however often it is asked.
// Engines key their own tables by it, and a game that asks every frame must not
// make the bridge's tables grow.
std::string SameMemberSameId(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    const bool is_static = random.Chance(50);
    const bool field = random.Chance(50);
    Class* const type = java.ClassOf("a/Ids");
    const std::string name = "id" + std::to_string(random.Below(5));
    const std::string signature = field ? "J" : "(J)V";
    if (field) {
        bool known = false;
        for (const Field& other : type->fields) {
            known = known || (other.name == name && other.is_static == is_static);
        }
        if (!known) {
            Field made;
            made.name = name;
            made.signature = signature;
            made.is_static = is_static;
            type->fields.push_back(made);
        }
    } else {
        bool known = false;
        for (const Method& other : type->methods) {
            known = known || (other.name == name && other.is_static == is_static);
        }
        if (!known) {
            java.AddMethod(type, name, signature, is_static);
        }
    }
    static const std::size_t kEntries[2][2] = {{JNI_ENTRY(GetMethodID), JNI_ENTRY(GetStaticMethodID)},
                                               {JNI_ENTRY(GetFieldID), JNI_ENTRY(GetStaticFieldID)}};
    const auto ask = [&] {
        guest.WriteBytes(Guest::kMemory, name.c_str(), name.size() + 1);
        guest.WriteBytes(Guest::kMemory + 64, signature.c_str(), signature.size() + 1);
        return guest.Env(kEntries[field ? 1 : 0][is_static ? 1 : 0],
                         {guest.Handle(type->object), Guest::kMemory, Guest::kMemory + 64}).low;
    };
    static std::map<std::string, std::uint32_t> ids;
    const std::string key = name + (field ? " field" : " method") + (is_static ? " static" : "");
    const std::uint32_t first = ids.count(key) != 0 ? ids[key] : ask();
    ids[key] = first;
    const std::uint32_t again = ask();
    if (again != first || first == 0) {
        return key + " had id " + std::to_string(first) + " and now has " + std::to_string(again);
    }
    return java.misuse;
}

// ---- a direct buffer's capacity ----------------------------------------------

std::string BufferCapacity(prop::Random& random) {
    Guest& guest = *g_guest;
    const std::uint32_t end = Guest::kMemory + Guest::kMemorySize;
    std::uint32_t address = Guest::kMemory + random.Below(Guest::kMemorySize);
    if (random.Chance(10)) {
        address = end + 0x100000 + random.Below(1000);  // nothing is mapped there
    }
    std::uint64_t capacity = random.Below(Guest::kMemorySize * 2);
    if (random.Chance(30)) {
        capacity |= static_cast<std::uint64_t>(random.Word()) << 32;
    }
    ArmWords words;
    words.Add(guest.jni.GuestEnv());
    words.Add(address);
    words.AddWide(capacity);
    const std::uint32_t handle =
        guest.Env(JNI_ENTRY(NewDirectByteBuffer), {words.words.begin() + 1, words.words.end()}).low;
    const Object* const buffer = guest.Behind(handle);
    char about[96];
    std::snprintf(about, sizeof about, "a buffer of %llu bytes at 0x%08x ", static_cast<unsigned long long>(capacity),
                  address);
    if (address >= end) {
        return buffer == nullptr || capacity == 0 ? J().misuse : std::string(about) + "over nothing";
    }
    // A size past the mapping is cut there: Java would read into unmapped
    // memory, and no buffer at all is a NullPointerException.
    const std::uint64_t want = std::min<std::uint64_t>(capacity, end - address);
    if (buffer == nullptr || buffer->address != reinterpret_cast<std::uint8_t*>(guest.arena().Ptr(address)) ||
        static_cast<std::uint64_t>(buffer->capacity) != want) {
        return std::string(about) + "has " + (buffer == nullptr ? "no object" : std::to_string(buffer->capacity));
    }
    const std::uint32_t back = guest.Env(JNI_ENTRY(GetDirectBufferAddress), {handle}).low;
    const Pair size = guest.Env(JNI_ENTRY(GetDirectBufferCapacity), {handle});
    if (back != address || size.Wide() != want) {
        return std::string(about) + "answers another address or size";
    }
    return J().misuse;
}

// ---- Java calls the guest ----------------------------------------------------

std::uint32_t RegisterOne(Guest& guest, Class* type, const std::string& name, const std::string& signature,
                          std::uint32_t entry) {
    const std::uint32_t at = Guest::kMemory + 0x8000;
    guest.WriteBytes(at + 16, name.c_str(), name.size() + 1);
    guest.WriteBytes(at + 64, signature.c_str(), signature.size() + 1);
    guest.Write(at, at + 16);
    guest.Write(at + 4, at + 64);
    guest.Write(at + 8, entry);
    return guest.Env(JNI_ENTRY(RegisterNatives), {guest.Handle(type->object), at, 1}).low;
}

// The guest function gets the words the ARM standard says for the Java values
// the arm64 standard put into x and d registers and 8-byte stack slots.
std::string JavaCallsGuest(prop::Random& random, bool any_boolean) {
    Guest& guest = *g_guest;
    Java& java = J();
    const std::vector<Value> values = MakeValues(random);
    static const char kResults[] = "LZBCSIJFDV";
    const char result = any_boolean ? 'Z' : kResults[random.Below(10)];
    Class* const type = java.ClassOf("a/Natives");
    Method* const method = java.AddMethod(type, "native", SignatureOf(random, values, result), false, true);
    if (RegisterOne(guest, type, method->name, method->signature, Guest::kCode) != 0) {
        return method->signature + " was not registered";
    }
    const void* const code = java.natives["a/Natives.native" + method->signature];

    // arm64: x0 and x1 hold the environment and the object, integers and
    // references go on in x2-x7, floats in d0-d7, the rest in stack slots.
    NativeCall call;
    call.x[0] = reinterpret_cast<std::uint64_t>(&g_env);
    Object* const self = java.New("a/Natives");
    call.x[1] = reinterpret_cast<std::uint64_t>(java.Refer(self, 'F'));
    std::size_t next_x = 2;
    std::size_t next_d = 0;
    ArmWords want;
    want.Add(guest.jni.GuestEnv());
    want.Add(0);  // the object, checked as a handle
    std::map<std::size_t, Object*> objects = {{1, self}};
    std::vector<jobject> frame = {reinterpret_cast<jobject>(call.x[1])};
    for (const Value& value : values) {
        std::uint64_t bits = value.bits;
        if (value.kind == 'L') {
            const jobject reference = java.Refer(value.object, 'F');
            if (reference != nullptr) {
                frame.push_back(reference);
            }
            bits = reinterpret_cast<std::uint64_t>(reference);
        } else if (SizeOf(value.kind) < 8) {
            // The bits above a small value are nobody's.
            bits |= random.Next() << (SizeOf(value.kind) * 8);
        }
        if (value.kind == 'F' || value.kind == 'D') {
            if (next_d < 8) {
                call.d[next_d++] = bits;
            } else {
                call.stack.push_back(bits);
            }
        } else if (next_x < 8) {
            call.x[next_x++] = bits;
        } else {
            call.stack.push_back(bits);
        }
        if (value.kind == 'L') {
            objects[want.words.size()] = value.object;
            want.Add(0);
        } else if (SizeOf(value.kind) == 8) {
            want.AddWide(value.bits);
        } else {
            want.Add(Extended(value));
        }
    }
    const std::size_t stack_words = want.words.size() > 4 ? want.words.size() - 4 : 0;
    guest.Write(Guest::kCount, static_cast<std::uint32_t>(stack_words));

    Value answer = MakeValue(random, result);
    if (any_boolean) {
        answer.bits = random.Below(256);
    }
    const std::uint32_t more = random.Chance(20) ? 1 + random.Below(40) : 0;
    std::string broke;
    guest.body = [&] {
        for (std::size_t i = 0; i < want.words.size() && broke.empty(); ++i) {
            const std::uint32_t got = guest.Read(Guest::kReceived + static_cast<std::uint32_t>(i) * 4);
            const auto object = objects.find(i);
            char text[96];
            if (object != objects.end()) {
                if (guest.Behind(got) != object->second) {
                    std::snprintf(text, sizeof text, "word %zu is not the object's handle", i);
                    broke = text;
                }
            } else if (got != want.words[i] && want.words[i] != 0xc0ffee00) {
                std::snprintf(text, sizeof text, "word %zu is 0x%x, not 0x%x", i, got, want.words[i]);
                broke = text;
            }
        }
        // A library may register more natives while one of its natives runs.
        for (std::uint32_t i = 0; i < more; ++i) {
            RegisterOne(guest, type, method->name, method->signature, Guest::kCode);
        }
        if (result == 'L') {
            guest.SetAnswer(answer.object != nullptr ? guest.Handle(answer.object) : 0);
        } else {
            guest.SetAnswer(SizeOf(result) == 8 ? answer.bits : Extended(answer));
        }
    };
    const int globals = java.live['G'];
    RunTrampoline(code, call);
    guest.body = nullptr;
    const std::string about = method->signature + ": ";
    if (broke.empty()) {
        broke = call.broke;
    }
    if (broke.empty() && result == 'L') {
        const auto reference = reinterpret_cast<jobject>(call.result);
        if (java.Get(reference, "Java, given a native's answer,") != answer.object) {
            broke = "Java got the wrong object";
        }
    } else if (broke.empty() && result == 'Z') {
        // jboolean is a byte and every value but 0 is true: C code returns
        // `flags & 4` as one.
        if ((static_cast<std::uint8_t>(call.result) != 0) != (answer.bits != 0)) {
            broke = "answered " + std::to_string(answer.bits) + ", Java got " +
                    std::to_string(static_cast<std::uint8_t>(call.result));
        }
    } else if (broke.empty() && result != 'V') {
        const std::uint64_t got = Cut(result, result == 'F' || result == 'D' ? call.result_d : call.result);
        if (got != answer.bits) {
            broke = "Java got 0x" + std::to_string(got) + ", not " + Describe(answer);
        }
    }
    for (const jobject reference : frame) {
        if (!Java::Ref(reference)->live) {
            broke = "a reference of Java's own frame was deleted";
        } else {
            java.Forget(Java::Ref(reference));
        }
    }
    // What the call handed the guest ends with it; the answer lives on until
    // the thread's next native call.
    if (broke.empty() && java.live['G'] > globals + 1) {
        broke = "left " + std::to_string(java.live['G'] - globals) + " references alive";
    }
    return broke.empty() ? java.misuse : about + broke;
}

// UC Browser binds over 4400 natives. When the slots do run out, the guest gets
// JNI_ERR and may go on, and ART never sees a null function.
std::string ManyNatives(prop::Random& random) {
    static bool full = false;
    if (full) {
        return "";  // the slots are the process's: there is one try
    }
    full = true;
    Guest& guest = *g_guest;
    Java& java = J();
    Class* const type = java.ClassOf("a/Many");
    java.AddMethod(type, "native", "()V", false, true);
    const std::uint32_t at = Guest::kMemory + 0x1000;
    guest.WriteBytes(Guest::kMemory, "native", 7);
    guest.WriteBytes(Guest::kMemory + 16, "()V", 4);
    std::uint32_t bound = 0;
    for (;;) {
        const std::uint32_t count = 1 + random.Below(2000);
        for (std::uint32_t i = 0; i < count; ++i) {
            guest.Write(at + i * 12, Guest::kMemory);
            guest.Write(at + i * 12 + 4, Guest::kMemory + 16);
            guest.Write(at + i * 12 + 8, Guest::kCode);
        }
        const auto answer = static_cast<jint>(
            guest.Env(JNI_ENTRY(RegisterNatives), {guest.Handle(type->object), at, count}).low);
        if (java.pending != nullptr) {
            return "Java threw " + java.pending->type + " after " + std::to_string(bound) + " natives";
        }
        if (answer == JNI_ERR) {
            break;
        }
        bound += count;
        if (answer != JNI_OK || bound > 100000) {
            return "RegisterNatives answered " + std::to_string(answer);
        }
    }
    return bound >= 4400 ? java.misuse : "only " + std::to_string(bound) + " natives fit";
}

// A thread of Java's that can get no guest context: the call is refused with 0.
// Running it on the engine's own machine puts two threads on one stack.
const void* g_refused = nullptr;

std::string RefusesWithoutContext(prop::Random&) {
    Guest& guest = *g_guest;
    bool ran = false;
    guest.body = [&] {
        ran = true;
        guest.SetAnswer(77);
    };
    NativeCall call;
    const jobject reference = J().Refer(J().New("a/Refused"), 'F');
    call.x[1] = reinterpret_cast<std::uint64_t>(reference);
    RunTrampoline(g_refused, call);
    guest.body = nullptr;
    J().Forget(Java::Ref(reference));
    if (ran || call.result != 0) {
        return std::string(ran ? "the native ran" : "the native did not run") + " and answered " +
               std::to_string(call.result);
    }
    return call.broke.empty() ? J().misuse : call.broke;
}

}  // namespace

int main() {
    g_guest = new Guest;
    g_guest->Run([] {
    Class* const refused = J().ClassOf("a/Refused");
    J().AddMethod(refused, "native", "()I", false, true);
    RegisterOne(*g_guest, refused, "native", "()I", Guest::kCode);
    g_refused = J().natives["a/Refused.native()I"];
    Check("a guest's arguments reach the Java method", 1200, GuestCallsJava);
    Check("a field holds what the guest sets", 500, FieldsKeepTheirValue);
    Check("a member keeps its id", 100, SameMemberSameId);
    Check("a direct buffer has the guest's address and size", 300, BufferCapacity);
    Check("Java's arguments reach the guest's native", 800,
                [](prop::Random& random) { return JavaCallsGuest(random, false); });
    Check("a native's boolean is true for every byte but 0", 100,
                [](prop::Random& random) { return JavaCallsGuest(random, true); });
    Check("natives bind until JNI_ERR", 1, ManyNatives);
    });
    Check("a thread without a guest context is refused", 1, RefusesWithoutContext);
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// For the jni_* property tests: a Java runtime small enough to read, and a
// guest that calls it through the bridge.
//
// The runtime has classes, objects and references and keeps the rules CheckJNI
// ends a process for: a deleted reference is not used, and nothing but the
// calls JNI allows is made with an exception pending. The first broken rule is
// in `misuse`.
#pragma once

#include <jni.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "property.h"
#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_container.h"
#include "armbat/jni_bridge.h"

namespace fakejava {

struct Object;
struct Class;

struct Method {
    Class* owner = nullptr;
    std::string name;
    std::string signature;
    bool is_static = false;
    bool native = false;
    bool hidden = false;  // the platform keeps it from applications
    // What it does; without one the call is recorded and answers `Java::answer`.
    std::function<jvalue(Object* self, const jvalue* args)> run;
};

struct Field {
    std::string name;
    std::string signature;
    bool is_static = false;
    bool hidden = false;
    jvalue value{};          // of the one object the tests use
    Object* object = nullptr;
};

struct Class {
    std::string name;  // "a/b/C", "[I", or "int"
    bool boot = false;
    bool listing_fails = false;    // getDeclaredMethods throws
    bool only_art_finds = false;   // not on the application's class loader
    Object* only_on = nullptr;     // on this class loader and no other
    Class* parent = nullptr;       // null for java.lang.Object
    std::deque<Method> methods;
    std::deque<Field> fields;
    Object* object = nullptr;  // its java.lang.Class
};

struct Object {
    std::string type;
    std::string text;                 // of a String, in the encoding JNI uses
    Class* names = nullptr;           // of a java.lang.Class
    Method* method = nullptr;         // of a java.lang.reflect.Method
    std::vector<std::uint8_t> bytes;  // of a primitive array
    std::vector<Object*> items;       // of an object array
    int entered = 0;                  // MonitorEnter calls not undone
    std::uint8_t* address = nullptr;  // of a direct buffer
    jlong capacity = 0;
    bool has_array = true;
    bool byte_buffer = false;
    bool collected = false;
    int strong = 0;               // references that keep it alive
    bool frees_bytes = false;     // gives its memory back with the last of them
};

struct Reference {
    Object* object = nullptr;
    // 'L' a local one a JNI call made, 'F' one the Java caller's frame owns,
    // 'G' global, 'W' weak.
    char kind = 'L';
    bool live = false;
};

// The JNI entry that was called last and what it was given.
struct Call {
    Method* method = nullptr;
    Object* self = nullptr;
    char result = 0;
    int family = 0;  // 0 instance, 1 nonvirtual, 2 static
    std::vector<jvalue> arguments;
    int count = 0;
};

inline thread_local bool t_attached = false;

struct Java {
    std::map<std::string, std::unique_ptr<Class>> classes;
    std::deque<Object> objects;
    std::deque<Reference> references;
    std::map<char, int> live;  // references by kind
    Object* pending = nullptr;
    std::string misuse;
    Call last;
    jvalue answer{};
    Object* object_answer = nullptr;
    std::map<std::string, void*> natives;  // "a/b/C.name(sig)" to its code
    std::string fatal;
    std::thread::id main_thread = std::this_thread::get_id();
    int critical_misses = 0;

    static Java*& Instance() {
        static Java* instance = nullptr;
        return instance;
    }

    void Misuse(const std::string& what) {
        if (misuse.empty()) {
            misuse = what;
        }
    }

    // CheckJNI's rule for a text argument (art/runtime/jni/check_jni.cc,
    // CheckUtfBytes): anything else ends a debuggable app's process.
    void CheckText(const char* text, const char* where) {
        for (const char* at = text; *at != '\0';) {
            const auto lead = static_cast<unsigned char>(*at++);
            int more = lead < 0x80 ? 0 : lead < 0xc0 || lead > 0xf7 ? -1 : lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
            while (more > 0 && (static_cast<unsigned char>(*at) & 0xc0) == 0x80) {
                ++at;
                --more;
            }
            if (more != 0) {
                Misuse(std::string(where) + " got a text that is not modified UTF-8");
                return;
            }
        }
    }

    Object* New(const std::string& type) {
        objects.push_back(Object{});
        objects.back().type = type;
        return &objects.back();
    }
    Object* NewString(const std::string& text) {
        Object* const made = New("java/lang/String");
        made->text = text;
        return made;
    }

    Class* AddClass(const std::string& name, bool boot = false) {
        auto& slot = classes[name];
        if (slot == nullptr) {
            slot = std::make_unique<Class>();
            slot->name = name;
            slot->boot = boot;
            slot->object = New("java/lang/Class");
            slot->object->names = slot.get();
        }
        return slot.get();
    }
    // The class of a name an object's type or a signature gives; arrays and
    // framework names exist without being added.
    Class* ClassOf(const std::string& name) { return AddClass(name, true); }

    Method* AddMethod(Class* owner, const std::string& name, const std::string& signature, bool is_static,
                      bool native = false) {
        Method method;
        method.owner = owner;
        method.name = name;
        method.signature = signature;
        method.is_static = is_static;
        method.native = native;
        owner->methods.push_back(std::move(method));
        return &owner->methods.back();
    }

    jobject Refer(Object* object, char kind = 'L') {
        if (object == nullptr) {
            return nullptr;
        }
        references.push_back(Reference{object, kind, true});
        ++live[kind];
        object->strong += kind == 'W' ? 0 : 1;
        return reinterpret_cast<jobject>(&references.back());
    }
    static Reference* Ref(jobject reference) { return reinterpret_cast<Reference*>(reference); }

    // The object behind a reference the bridge used.
    Object* Get(jobject reference, const char* where) {
        if (reference == nullptr) {
            return nullptr;
        }
        Reference* const entry = Ref(reference);
        if (!entry->live) {
            Misuse(std::string(where) + " got a deleted reference");
            return entry->object;
        }
        if (entry->object->collected) {
            if (entry->kind != 'W') {
                Misuse("an object with a strong reference was collected");
            }
            return nullptr;
        }
        return entry->object;
    }
    void Drop(jobject reference, const char* kinds, const char* where) {
        if (reference == nullptr) {
            return;
        }
        Reference* const entry = Ref(reference);
        if (!entry->live) {
            Misuse(std::string(where) + " deleted a reference twice");
        } else if (std::strchr(kinds, entry->kind) == nullptr) {
            Misuse(std::string(where) + " got a reference of kind " + entry->kind);
        } else {
            Forget(entry);
        }
    }
    void Forget(Reference* entry) {
        entry->live = false;
        --live[entry->kind];
        entry->object->strong -= entry->kind == 'W' ? 0 : 1;
        if (entry->object->strong == 0 && entry->object->frees_bytes) {
            std::vector<std::uint8_t>().swap(entry->object->bytes);
        }
    }

    // Called first by every entry that may not run with an exception pending.
    void Entering(const char* name) {
        if (pending != nullptr) {
            Misuse(std::string(name) + " called with an exception pending");
        }
    }
    void Throw(const std::string& type, const std::string& message = "") {
        pending = New(type);
        pending->text = message;
    }
};

inline Java& J() { return *Java::Instance(); }

inline std::string Dotted(std::string name) {
    for (char& c : name) {
        c = c == '/' ? '.' : c;
    }
    return name;
}

// "[I" and "a/b/C" from the descriptors in a signature.
inline std::string TypeName(const std::string& descriptor) {
    static const std::map<char, const char*> primitives = {{'Z', "boolean"}, {'B', "byte"},  {'C', "char"},
                                                           {'S', "short"},   {'I', "int"},   {'J', "long"},
                                                           {'F', "float"},   {'D', "double"}, {'V', "void"}};
    if (descriptor[0] == 'L') {
        return descriptor.substr(1, descriptor.size() - 2);
    }
    if (descriptor[0] == '[') {
        return descriptor;
    }
    return primitives.at(descriptor[0]);
}

inline std::vector<std::string> Parameters(const std::string& signature) {
    std::vector<std::string> all;
    std::size_t at = 1;
    while (signature[at] != ')') {
        const std::size_t start = at;
        while (signature[at] == '[') {
            ++at;
        }
        if (signature[at] == 'L') {
            at = signature.find(';', at);
        }
        ++at;
        all.push_back(signature.substr(start, at - start));
    }
    return all;
}
inline std::string Result(const std::string& signature) { return signature.substr(signature.find(')') + 1); }
// The JNI letter of a descriptor: 'L' for everything with a reference.
inline char Letter(const std::string& descriptor) { return descriptor[0] == '[' ? 'L' : descriptor[0]; }

// ---- the runtime's own methods -----------------------------------------------

inline jvalue Answer(Object* object) {
    jvalue value{};
    value.l = J().Refer(object);
    return value;
}

inline void AddFramework() {
    Java& java = J();
    Class* const type = java.AddClass("java/lang/Class", true);
    Class* const method = java.AddClass("java/lang/reflect/Method", true);
    Class* const loader = java.AddClass("java/lang/ClassLoader", true);
    Class* const buffer = java.AddClass("java/nio/ByteBuffer", true);
    java.AddClass("java/lang/Object", true);
    java.AddClass("java/lang/String", true);
    java.AddClass("java/lang/Throwable", true);
    java.AddClass("java/lang/reflect/Field", true);
    java.AddClass("java/lang/reflect/Constructor", true);

    java.AddMethod(type, "getName", "()Ljava/lang/String;", false)->run = [](Object* self, const jvalue*) {
        return Answer(J().NewString(Dotted(self->names->name)));
    };
    java.AddMethod(type, "getDeclaredMethods", "()[Ljava/lang/reflect/Method;", false)->run =
        [](Object* self, const jvalue*) {
            if (self->names->listing_fails) {
                J().Throw("java/lang/NoClassDefFoundError", "java/awt/Component");
                return jvalue{};
            }
            Object* const list = J().New("[Ljava/lang/reflect/Method;");
            for (Method& entry : self->names->methods) {
                Object* const reflected = J().New("java/lang/reflect/Method");
                reflected->method = &entry;
                list->items.push_back(reflected);
            }
            return Answer(list);
        };
    static Object* const boot_loader = java.New("java/lang/ClassLoader");
    static Object* const app_loader = java.New("java/lang/ClassLoader");
    java.AddMethod(type, "getClassLoader", "()Ljava/lang/ClassLoader;", false)->run = [](Object* self, const jvalue*) {
        return Answer(self->names->boot ? boot_loader : app_loader);
    };
    java.AddMethod(type, "forName", "(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;", true)->run =
        [](Object*, const jvalue* args) {
            const std::string name = J().Get(args[0].l, "forName")->text;
            for (const auto& [slashed, known] : J().classes) {
                if (known->only_on != nullptr && known->only_on != J().Get(args[2].l, "forName")) {
                    continue;
                }
                if (Dotted(slashed) == name && !known->only_art_finds && slashed.find('.') == std::string::npos) {
                    return Answer(known->object);
                }
            }
            J().Throw("java/lang/ClassNotFoundException", name);
            return jvalue{};
        };
    (void)loader;
    java.AddMethod(method, "getName", "()Ljava/lang/String;", false)->run = [](Object* self, const jvalue*) {
        return Answer(J().NewString(self->method->name));
    };
    java.AddMethod(method, "getModifiers", "()I", false)->run = [](Object* self, const jvalue*) {
        jvalue value{};
        value.i = 1 | (self->method->native ? 0x100 : 0) | (self->method->is_static ? 8 : 0);
        return value;
    };
    java.AddMethod(method, "getReturnType", "()Ljava/lang/Class;", false)->run = [](Object* self, const jvalue*) {
        return Answer(J().ClassOf(TypeName(Result(self->method->signature)))->object);
    };
    java.AddMethod(method, "getParameterTypes", "()[Ljava/lang/Class;", false)->run = [](Object* self, const jvalue*) {
        Object* const list = J().New("[Ljava/lang/Class;");
        for (const std::string& parameter : Parameters(self->method->signature)) {
            list->items.push_back(J().ClassOf(TypeName(parameter))->object);
        }
        return Answer(list);
    };
    java.AddMethod(buffer, "hasArray", "()Z", false)->run = [](Object* self, const jvalue*) {
        jvalue value{};
        value.z = self->has_array ? JNI_TRUE : JNI_FALSE;
        return value;
    };
}

// ---- the function table ------------------------------------------------------

inline Method* FindMethod(jclass type, const char* name, const char* signature, bool is_static, const char* where) {
    Java& java = J();
    java.Entering(where);
    java.CheckText(name, where);
    java.CheckText(signature, where);
    const Object* const object = java.Get(type, where);
    if (object == nullptr || object->names == nullptr) {
        java.Misuse(std::string(where) + " got no class");
        return nullptr;
    }
    std::vector<std::string> owners;
    for (const Class* at = object->names; at != nullptr; at = at->parent) {
        owners.push_back(at->name);
    }
    owners.push_back("java/lang/Object");
    if (object->names->name.find("Error") != std::string::npos ||
        object->names->name.find("Exception") != std::string::npos) {
        owners.insert(owners.begin() + 1, "java/lang/Throwable");
    }
    for (const std::string& owner : owners) {
        for (Method& method : java.ClassOf(owner)->methods) {
            const bool trusted = std::this_thread::get_id() != java.main_thread;
            if (method.name == name && method.signature == signature && method.is_static == is_static &&
                (!method.hidden || trusted)) {
                return &method;
            }
        }
    }
    java.Throw("java/lang/NoSuchMethodError", std::string(name) + signature);
    return nullptr;
}

inline jvalue Run(char result, int family, jobject self, jmethodID id, const jvalue* args) {
    Java& java = J();
    java.Entering("a method call");
    auto* const method = reinterpret_cast<Method*>(id);
    Object* const receiver = java.Get(self, "a method call");
    const std::vector<std::string> parameters = Parameters(method->signature);
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        if (Letter(parameters[i]) == 'L') {
            java.Get(args[i].l, "a method argument");
        }
    }
    if (method->run) {
        return method->run(receiver, args);
    }
    java.last.method = method;
    java.last.self = receiver;
    java.last.result = result;
    java.last.family = family;
    java.last.arguments.assign(args, args + parameters.size());
    ++java.last.count;
    if (Letter(Result(method->signature)) == 'L') {
        return Answer(java.object_answer);
    }
    return java.answer;
}

inline std::vector<jvalue> ReadList(jmethodID id, va_list list) {
    std::vector<jvalue> values;
    for (const std::string& parameter : Parameters(reinterpret_cast<Method*>(id)->signature)) {
        jvalue value{};
        switch (Letter(parameter)) {
            case 'L': value.l = va_arg(list, jobject); break;
            case 'Z': value.z = static_cast<jboolean>(va_arg(list, int)); break;
            case 'B': value.b = static_cast<jbyte>(va_arg(list, int)); break;
            case 'C': value.c = static_cast<jchar>(va_arg(list, int)); break;
            case 'S': value.s = static_cast<jshort>(va_arg(list, int)); break;
            case 'I': value.i = va_arg(list, jint); break;
            case 'J': value.j = va_arg(list, jlong); break;
            case 'F': value.f = static_cast<jfloat>(va_arg(list, double)); break;
            default: value.d = va_arg(list, double); break;
        }
        values.push_back(value);
    }
    values.push_back(jvalue{});
    return values;
}

inline std::size_t Width(char element) {
    switch (element) {
        case 'Z': case 'B': return 1;
        case 'C': case 'S': return 2;
        case 'I': case 'F': return 4;
        default: return 8;
    }
}

template <char Element, typename Array>
Array MakeArray(JNIEnv*, jsize length) {
    J().Entering("New*Array");
    Object* const made = J().New(std::string("[") + Element);
    made->bytes.resize(static_cast<std::size_t>(length) * Width(Element));
    made->frees_bytes = true;
    return static_cast<Array>(J().Refer(made));
}

template <typename Array, typename T, bool kSet>
void Region(JNIEnv*, Array array, jsize start, jsize length, std::conditional_t<kSet, const T*, T*> buffer) {
    Java& java = J();
    java.Entering("an array region");
    Object* const object = java.Get(array, "an array region");
    if (object == nullptr || object->type.size() != 2 || object->type[0] != '[') {
        java.Misuse("an array region of something else");
        return;
    }
    const auto count = static_cast<jsize>(object->bytes.size() / sizeof(T));
    if (Width(object->type[1]) != sizeof(T)) {
        java.Misuse("an array region of the wrong element");
        return;
    }
    if (start < 0 || length < 0 || start > count || length > count - start) {
        java.Throw("java/lang/ArrayIndexOutOfBoundsException");
        return;
    }
    if (length == 0) {
        return;
    }
    std::uint8_t* const at = object->bytes.data() + static_cast<std::size_t>(start) * sizeof(T);
    if constexpr (kSet) {
        std::memcpy(at, buffer, static_cast<std::size_t>(length) * sizeof(T));
    } else {
        std::memcpy(buffer, at, static_cast<std::size_t>(length) * sizeof(T));
    }
}

inline JNINativeInterface g_functions;
inline JNIInvokeInterface g_invoke;
inline JNIEnv g_env;
inline JavaVM g_vm;

inline std::uintptr_t Missing() {
    J().Misuse("a JNI entry the test's Java does not have");
    return 0;
}

inline std::uint32_t CodePoint(const std::string& text, std::size_t* at) {
    const auto byte = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])); };
    const std::uint32_t first = byte(*at);
    if (first < 0x80) {
        *at += 1;
        return first;
    }
    if (first < 0xe0) {
        *at += 2;
        return ((first & 0x1f) << 6) | (byte(*at - 1) & 0x3f);
    }
    *at += 3;
    return ((first & 0x0f) << 12) | ((byte(*at - 2) & 0x3f) << 6) | (byte(*at - 1) & 0x3f);
}
inline std::vector<jchar> Units(const std::string& text) {
    // The plain letters in front without a call each: with ASan on arm64 a call
    // took so long that prop-jni_elements was stopped after its half hour.
    const char* const bytes = text.data();
    const std::size_t size = text.size();
    std::size_t plain = 0;
    while (plain < size && static_cast<unsigned char>(bytes[plain]) < 0x80) {
        ++plain;
    }
    std::vector<jchar> units(plain);
    jchar* const out = units.data();
    for (std::size_t i = 0; i < plain; ++i) {
        out[i] = static_cast<jchar>(bytes[i]);
    }
    for (std::size_t at = plain; at < size;) {
        units.push_back(static_cast<jchar>(CodePoint(text, &at)));
    }
    return units;
}
inline std::string FromUnits(const jchar* units, std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
        const jchar unit = units[i];
        if (unit != 0 && unit < 0x80) {
            text += static_cast<char>(unit);
        } else if (unit < 0x800) {
            text += static_cast<char>(0xc0 | (unit >> 6));
            text += static_cast<char>(0x80 | (unit & 0x3f));
        } else {
            text += static_cast<char>(0xe0 | (unit >> 12));
            text += static_cast<char>(0x80 | ((unit >> 6) & 0x3f));
            text += static_cast<char>(0x80 | (unit & 0x3f));
        }
    }
    return text;
}

template <typename T>
T As(jvalue value) {
    T out{};
    std::memcpy(&out, &value, sizeof out);
    return out;
}

inline void BuildTable() {
    auto** const entries = reinterpret_cast<void**>(&g_functions);
    for (std::size_t i = 4; i < sizeof(g_functions) / sizeof(void*); ++i) {
        entries[i] = reinterpret_cast<void*>(&Missing);
    }
    JNINativeInterface& f = g_functions;
    f.FindClass = [](JNIEnv*, const char* name) -> jclass {
        J().Entering("FindClass");
        J().CheckText(name, "FindClass");
        const auto found = J().classes.find(name);
        if (found == J().classes.end() || found->second->only_on != nullptr) {
            J().Throw("java/lang/NoClassDefFoundError", name);
            return nullptr;
        }
        return static_cast<jclass>(J().Refer(found->second->object));
    };
    f.GetObjectClass = [](JNIEnv*, jobject object) -> jclass {
        J().Entering("GetObjectClass");
        Object* const found = J().Get(object, "GetObjectClass");
        return found == nullptr ? nullptr : static_cast<jclass>(J().Refer(J().ClassOf(found->type)->object));
    };
    f.IsInstanceOf = [](JNIEnv*, jobject object, jclass type) -> jboolean {
        J().Entering("IsInstanceOf");
        const Object* const found = J().Get(object, "IsInstanceOf");
        const Object* const wanted = J().Get(type, "IsInstanceOf");
        return found == nullptr || found->type == wanted->names->name || wanted->names->name == "java/lang/Object" ||
               (wanted->names->name == "java/nio/ByteBuffer" && found->byte_buffer);
    };
    f.GetMethodID = [](JNIEnv*, jclass type, const char* name, const char* signature) {
        return reinterpret_cast<jmethodID>(FindMethod(type, name, signature, false, "GetMethodID"));
    };
    f.GetStaticMethodID = [](JNIEnv*, jclass type, const char* name, const char* signature) {
        return reinterpret_cast<jmethodID>(FindMethod(type, name, signature, true, "GetStaticMethodID"));
    };
    const auto find_field = [](jclass type, const char* name, const char* signature, bool is_static) -> jfieldID {
        J().Entering("a field lookup");
        J().CheckText(name, "a field lookup");
        J().CheckText(signature, "a field lookup");
        const Object* const object = J().Get(type, "a field lookup");
        if (object == nullptr) {
            J().Misuse("a field lookup got no class");
            return nullptr;
        }
        const bool trusted = std::this_thread::get_id() != J().main_thread;
        for (Field& field : object->names->fields) {
            if (field.name == name && field.signature == signature && field.is_static == is_static &&
                (!field.hidden || trusted)) {
                return reinterpret_cast<jfieldID>(&field);
            }
        }
        J().Throw("java/lang/NoSuchFieldError", name);
        return nullptr;
    };
    static const auto find = find_field;
    f.GetFieldID = [](JNIEnv*, jclass type, const char* name, const char* signature) {
        return find(type, name, signature, false);
    };
    f.GetStaticFieldID = [](JNIEnv*, jclass type, const char* name, const char* signature) {
        return find(type, name, signature, true);
    };

    // References.
    f.NewGlobalRef = [](JNIEnv*, jobject object) {
        J().Entering("NewGlobalRef");
        return J().Refer(J().Get(object, "NewGlobalRef"), 'G');
    };
    f.NewLocalRef = [](JNIEnv*, jobject object) {
        J().Entering("NewLocalRef");
        return J().Refer(J().Get(object, "NewLocalRef"));
    };
    f.NewWeakGlobalRef = [](JNIEnv*, jobject object) {
        J().Entering("NewWeakGlobalRef");
        return static_cast<jweak>(J().Refer(J().Get(object, "NewWeakGlobalRef"), 'W'));
    };
    f.DeleteGlobalRef = [](JNIEnv*, jobject object) { J().Drop(object, "G", "DeleteGlobalRef"); };
    f.DeleteLocalRef = [](JNIEnv*, jobject object) { J().Drop(object, "L", "DeleteLocalRef"); };
    f.DeleteWeakGlobalRef = [](JNIEnv*, jweak object) { J().Drop(object, "W", "DeleteWeakGlobalRef"); };
    f.IsSameObject = [](JNIEnv*, jobject a, jobject b) -> jboolean {
        J().Entering("IsSameObject");
        return J().Get(a, "IsSameObject") == J().Get(b, "IsSameObject");
    };
    f.GetObjectRefType = [](JNIEnv*, jobject object) -> jobjectRefType {
        J().Entering("GetObjectRefType");
        const Reference* const entry = Java::Ref(object);
        return object == nullptr || !entry->live ? JNIInvalidRefType
               : entry->kind == 'G'              ? JNIGlobalRefType
               : entry->kind == 'W'              ? JNIWeakGlobalRefType
                                                 : JNILocalRefType;
    };

    // Exceptions.
    f.ExceptionCheck = [](JNIEnv*) -> jboolean { return J().pending != nullptr; };
    f.MonitorEnter = [](JNIEnv*, jobject object) -> jint {
        J().Entering("MonitorEnter");
        ++J().Get(object, "MonitorEnter")->entered;
        return JNI_OK;
    };
    f.MonitorExit = [](JNIEnv*, jobject object) -> jint {
        --J().Get(object, "MonitorExit")->entered;
        return JNI_OK;
    };
    f.ExceptionOccurred = [](JNIEnv*) { return static_cast<jthrowable>(J().Refer(J().pending)); };
    f.ExceptionClear = [](JNIEnv*) { J().pending = nullptr; };
    f.ExceptionDescribe = [](JNIEnv*) {};
    f.Throw = [](JNIEnv*, jthrowable thrown) -> jint {
        J().Entering("Throw");
        J().pending = J().Get(thrown, "Throw");
        return 0;
    };
    f.ThrowNew = [](JNIEnv*, jclass type, const char* message) -> jint {
        J().Entering("ThrowNew");
        J().CheckText(message, "ThrowNew");
        J().Throw(J().Get(type, "ThrowNew")->names->name, message);
        return 0;
    };
    f.FatalError = [](JNIEnv*, const char* message) {
        J().CheckText(message, "FatalError");
        J().fatal = message;
    };

    // Calls.
#define FAKE_CALLS(Name, Type, Kind)                                                                           \
    f.Call##Name##MethodA = [](JNIEnv*, jobject self, jmethodID id, const jvalue* args) {                      \
        return As<Type>(Run(Kind, 0, self, id, args));                                                         \
    };                                                                                                         \
    f.CallNonvirtual##Name##MethodA = [](JNIEnv*, jobject self, jclass, jmethodID id, const jvalue* args) {    \
        return As<Type>(Run(Kind, 1, self, id, args));                                                         \
    };                                                                                                         \
    f.CallStatic##Name##MethodA = [](JNIEnv*, jclass type, jmethodID id, const jvalue* args) {                 \
        return As<Type>(Run(Kind, 2, type, id, args));                                                         \
    };                                                                                                         \
    f.Call##Name##MethodV = [](JNIEnv*, jobject self, jmethodID id, va_list list) {                            \
        return As<Type>(Run(Kind, 0, self, id, ReadList(id, list).data()));                                    \
    };                                                                                                         \
    f.CallStatic##Name##MethodV = [](JNIEnv*, jclass type, jmethodID id, va_list list) {                       \
        return As<Type>(Run(Kind, 2, type, id, ReadList(id, list).data()));                                    \
    }
    FAKE_CALLS(Object, jobject, 'L');
    FAKE_CALLS(Boolean, jboolean, 'Z');
    FAKE_CALLS(Byte, jbyte, 'B');
    FAKE_CALLS(Char, jchar, 'C');
    FAKE_CALLS(Short, jshort, 'S');
    FAKE_CALLS(Int, jint, 'I');
    FAKE_CALLS(Long, jlong, 'J');
    FAKE_CALLS(Float, jfloat, 'F');
    FAKE_CALLS(Double, jdouble, 'D');
#undef FAKE_CALLS
    f.CallVoidMethodA = [](JNIEnv*, jobject self, jmethodID id, const jvalue* args) { Run('V', 0, self, id, args); };
    f.CallNonvirtualVoidMethodA = [](JNIEnv*, jobject self, jclass, jmethodID id, const jvalue* args) {
        Run('V', 1, self, id, args);
    };
    f.CallStaticVoidMethodA = [](JNIEnv*, jclass type, jmethodID id, const jvalue* args) {
        Run('V', 2, type, id, args);
    };
    f.NewObjectA = [](JNIEnv*, jclass type, jmethodID id, const jvalue* args) {
        Object* const object = J().Get(type, "NewObject");
        Run('N', 0, type, id, args);
        return J().Refer(J().New(object->names->name));
    };

    // Fields: each has one value, whoever's it is.
#define FAKE_FIELDS(Name, Type)                                                                                \
    f.Get##Name##Field = [](JNIEnv*, jobject, jfieldID id) {                                                   \
        J().Entering("a field");                                                                               \
        return As<Type>(reinterpret_cast<Field*>(id)->value);                                                  \
    };                                                                                                         \
    f.GetStatic##Name##Field = [](JNIEnv*, jclass, jfieldID id) {                                              \
        J().Entering("a field");                                                                               \
        return As<Type>(reinterpret_cast<Field*>(id)->value);                                                  \
    };                                                                                                         \
    f.Set##Name##Field = [](JNIEnv*, jobject, jfieldID id, Type value) {                                       \
        J().Entering("a field");                                                                               \
        reinterpret_cast<Field*>(id)->value = jvalue{};                                                        \
        std::memcpy(&reinterpret_cast<Field*>(id)->value, &value, sizeof value);                               \
    };                                                                                                         \
    f.SetStatic##Name##Field = [](JNIEnv*, jclass, jfieldID id, Type value) {                                  \
        J().Entering("a field");                                                                               \
        reinterpret_cast<Field*>(id)->value = jvalue{};                                                        \
        std::memcpy(&reinterpret_cast<Field*>(id)->value, &value, sizeof value);                               \
    }
    FAKE_FIELDS(Boolean, jboolean);
    FAKE_FIELDS(Byte, jbyte);
    FAKE_FIELDS(Char, jchar);
    FAKE_FIELDS(Short, jshort);
    FAKE_FIELDS(Int, jint);
    FAKE_FIELDS(Long, jlong);
    FAKE_FIELDS(Float, jfloat);
    FAKE_FIELDS(Double, jdouble);
#undef FAKE_FIELDS
    f.GetObjectField = [](JNIEnv*, jobject, jfieldID id) { return J().Refer(reinterpret_cast<Field*>(id)->object); };
    f.GetStaticObjectField = [](JNIEnv*, jclass, jfieldID id) {
        return J().Refer(reinterpret_cast<Field*>(id)->object);
    };
    f.SetObjectField = [](JNIEnv*, jobject, jfieldID id, jobject value) {
        reinterpret_cast<Field*>(id)->object = J().Get(value, "SetObjectField");
    };
    f.SetStaticObjectField = [](JNIEnv*, jclass, jfieldID id, jobject value) {
        reinterpret_cast<Field*>(id)->object = J().Get(value, "SetStaticObjectField");
    };

    // Strings.
    f.NewStringUTF = [](JNIEnv*, const char* text) -> jstring {
        J().Entering("NewStringUTF");
        if (text != nullptr) {
            J().CheckText(text, "NewStringUTF");
        }
        return text == nullptr ? nullptr : static_cast<jstring>(J().Refer(J().NewString(text)));
    };
    f.NewString = [](JNIEnv*, const jchar* units, jsize count) {
        J().Entering("NewString");
        return static_cast<jstring>(J().Refer(J().NewString(FromUnits(units, static_cast<std::size_t>(count)))));
    };
    f.GetStringUTFChars = [](JNIEnv*, jstring text, jboolean* copy) -> const char* {
        J().Entering("GetStringUTFChars");
        if (copy != nullptr) {
            *copy = JNI_TRUE;
        }
        return strdup(J().Get(text, "GetStringUTFChars")->text.c_str());
    };
    f.ReleaseStringUTFChars = [](JNIEnv*, jstring, const char* chars) { std::free(const_cast<char*>(chars)); };
    f.GetStringUTFLength = [](JNIEnv*, jstring text) {
        return static_cast<jsize>(J().Get(text, "GetStringUTFLength")->text.size());
    };
    f.GetStringLength = [](JNIEnv*, jstring text) {
        return static_cast<jsize>(Units(J().Get(text, "GetStringLength")->text).size());
    };
    f.GetStringUTFRegion = [](JNIEnv*, jstring text, jsize start, jsize length, char* out) {
        const std::vector<jchar> units = Units(J().Get(text, "GetStringUTFRegion")->text);
        if (start < 0 || length < 0 || static_cast<std::size_t>(start) + static_cast<std::size_t>(length) > units.size()) {
            J().Throw("java/lang/StringIndexOutOfBoundsException");
            return;
        }
        const std::string part = FromUnits(units.data() + start, static_cast<std::size_t>(length));
        std::memcpy(out, part.c_str(), part.size() + 1);
    };
    f.GetStringRegion = [](JNIEnv*, jstring text, jsize start, jsize length, jchar* out) {
        const std::vector<jchar> units = Units(J().Get(text, "GetStringRegion")->text);
        if (start < 0 || length < 0 || static_cast<std::size_t>(start) + static_cast<std::size_t>(length) > units.size()) {
            J().Throw("java/lang/StringIndexOutOfBoundsException");
            return;
        }
        std::copy_n(units.begin() + start, length, out);
    };

    // Arrays.
#define FAKE_ARRAYS(Name, Type, Kind)                                     \
    f.New##Name##Array = MakeArray<Kind, Type##Array>;                    \
    f.Get##Name##ArrayRegion = Region<Type##Array, Type, false>;          \
    f.Set##Name##ArrayRegion = Region<Type##Array, Type, true>
    FAKE_ARRAYS(Boolean, jboolean, 'Z');
    FAKE_ARRAYS(Byte, jbyte, 'B');
    FAKE_ARRAYS(Char, jchar, 'C');
    FAKE_ARRAYS(Short, jshort, 'S');
    FAKE_ARRAYS(Int, jint, 'I');
    FAKE_ARRAYS(Long, jlong, 'J');
    FAKE_ARRAYS(Float, jfloat, 'F');
    FAKE_ARRAYS(Double, jdouble, 'D');
#undef FAKE_ARRAYS
    f.GetArrayLength = [](JNIEnv*, jarray array) {
        J().Entering("GetArrayLength");
        const Object* const object = J().Get(array, "GetArrayLength");
        return static_cast<jsize>(object->type.size() == 2 ? object->bytes.size() / Width(object->type[1])
                                                           : object->items.size());
    };
    f.GetObjectArrayElement = [](JNIEnv*, jobjectArray array, jsize index) {
        J().Entering("GetObjectArrayElement");
        return J().Refer(J().Get(array, "GetObjectArrayElement")->items.at(static_cast<std::size_t>(index)));
    };
    f.SetObjectArrayElement = [](JNIEnv*, jobjectArray array, jsize index, jobject value) {
        J().Entering("SetObjectArrayElement");
        J().Get(array, "SetObjectArrayElement")->items.at(static_cast<std::size_t>(index)) =
            J().Get(value, "SetObjectArrayElement");
    };
    f.NewObjectArray = [](JNIEnv*, jsize length, jclass type, jobject initial) {
        J().Entering("NewObjectArray");
        Object* const made = J().New("[L" + J().Get(type, "NewObjectArray")->names->name + ";");
        made->items.assign(static_cast<std::size_t>(length), J().Get(initial, "NewObjectArray"));
        return static_cast<jobjectArray>(J().Refer(made));
    };

    // Direct buffers.
    f.NewDirectByteBuffer = [](JNIEnv*, void* address, jlong capacity) {
        J().Entering("NewDirectByteBuffer");
        Object* const made = J().New("java/nio/DirectByteBuffer");
        made->address = static_cast<std::uint8_t*>(address);
        made->capacity = capacity;
        made->has_array = false;
        made->byte_buffer = true;
        return J().Refer(made);
    };
    f.GetDirectBufferAddress = [](JNIEnv*, jobject buffer) -> void* {
        return J().Get(buffer, "GetDirectBufferAddress")->address;
    };
    f.GetDirectBufferCapacity = [](JNIEnv*, jobject buffer) {
        return J().Get(buffer, "GetDirectBufferCapacity")->capacity;
    };

    f.RegisterNatives = [](JNIEnv*, jclass type, const JNINativeMethod* methods, jint count) -> jint {
        J().Entering("RegisterNatives");
        Class* const owner = J().Get(type, "RegisterNatives")->names;
        for (jint i = 0; i < count; ++i) {
            bool known = false;
            for (const Method& method : owner->methods) {
                known = known || (method.native && method.name == methods[i].name &&
                                  method.signature == methods[i].signature);
            }
            if (!known || methods[i].fnPtr == nullptr) {
                J().Throw("java/lang/NoSuchMethodError", methods[i].name);
                return JNI_ERR;
            }
            J().natives[owner->name + "." + methods[i].name + methods[i].signature] = methods[i].fnPtr;
        }
        return JNI_OK;
    };
    f.UnregisterNatives = [](JNIEnv*, jclass type) -> jint {
        J().Entering("UnregisterNatives");
        const std::string owner = J().Get(type, "UnregisterNatives")->names->name + ".";
        std::erase_if(J().natives, [&](const auto& native) { return native.first.rfind(owner, 0) == 0; });
        return JNI_OK;
    };
    f.GetJavaVM = [](JNIEnv*, JavaVM** vm) -> jint {
        *vm = &g_vm;
        return JNI_OK;
    };

    g_invoke.GetEnv = [](JavaVM*, void** env, jint) -> jint {
        if (!t_attached && std::this_thread::get_id() != J().main_thread) {
            return JNI_EDETACHED;
        }
        *env = &g_env;
        return JNI_OK;
    };
    g_invoke.AttachCurrentThread = [](JavaVM*, JNIEnv** env, void*) -> jint {
        t_attached = true;
        *env = &g_env;
        return JNI_OK;
    };
    g_invoke.DetachCurrentThread = [](JavaVM*) -> jint {
        t_attached = false;
        return JNI_OK;
    };
    g_env.functions = &g_functions;
    g_vm.functions = &g_invoke;
}

// ---- the guest ---------------------------------------------------------------

struct Pair {
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    std::uint64_t Wide() const { return (static_cast<std::uint64_t>(high) << 32) | low; }
};

#define JNI_ENTRY(name) (offsetof(struct JNINativeInterface, name) / sizeof(void*))

// Guest code on the calling thread, on the container a game runs in. `Env`
// makes one JNI call as a guest does. `Entry` is a native method: it keeps the
// four argument registers and `stack_words` words of its stack in
// `Received()`, runs `body`, and answers `answer`.
class Guest {
public:
    static constexpr std::uint32_t kCode = 0x60000000;
    static constexpr std::uint32_t kCount = kCode + 0x1000;
    static constexpr std::uint32_t kReceived = kCount + 4;
    static constexpr std::uint32_t kAnswer = kCode + 0x1f00;
    static constexpr std::uint32_t kMemory = kCode + 0x2000;  // for the tests
    static constexpr std::uint32_t kMemorySize = 0x10000;

    std::function<void()> body;

    Guest() {
        Java::Instance() = new Java;
        BuildTable();
        AddFramework();
        arena().Map(kCode, 0x2000 + kMemorySize);
        const auto move = [](std::uint32_t reg, std::uint32_t value, bool high) {
            const std::uint32_t half = high ? value >> 16 : value & 0xffff;
            return (high ? 0xe3400000u : 0xe3000000u) | ((half >> 12) << 16) | (reg << 12) | (half & 0xfff);
        };
        const std::uint32_t code[] = {
            move(12, kReceived, false), move(12, kReceived, true),
            0xe8ac000f,  // stmia r12!, {r0-r3}
            0xe51c2014,  // ldr r2, [r12, #-20]
            0xe1a0100d,  // mov r1, sp
            0xe3520000,  // cmp r2, #0
            0x0a000003,  // beq to the svc
            0xe4913004,  // ldr r3, [r1], #4
            0xe48c3004,  // str r3, [r12], #4
            0xe2422001,  // sub r2, r2, #1
            0xeafffff9,  // b to the cmp
            0xef00a000,  // svc #0xa000
            move(12, kAnswer, false), move(12, kAnswer, true),
            0xe89c0003,  // ldmia r12, {r0, r1}
            0xe12fff1e,  // bx lr
        };
        container.Machine().LoadCode(kCode, code, sizeof code);
        const std::uint32_t inside[] = {0xef00a001, 0xe12fff1e};  // svc #0xa001; bx lr
        container.Machine().LoadCode(kCode + 0x100, inside, sizeof inside);
        container.Machine().AddSvcHandler([this](std::uint32_t svc, armbat::A32Machine&) {
            if (svc == 0xa000 && body) {
                // A copy: a native method that runs inside this one sets its own.
                const std::function<void()> running = body;
                running();
            } else if (svc == 0xa001) {
                (*all_)();
            }
            return svc == 0xa000 || svc == 0xa001;
        });
        jni.RegisterExports(&g_env, J().Refer(J().New("java/lang/ClassLoader"), 'F'));
    }

    // Does `all` from inside a guest call, where a JNI call and a native
    // method nest on the thread's own machine. A Java thread's machine needs
    // bionic, which these tests go without.
    void Run(const std::function<void()>& all) {
        all_ = &all;
        container.Machine().CallFunction(kCode + 0x100, {});
    }

    armbat::GuestArena& arena() { return container.Arena(); }
    std::uint32_t Read(std::uint32_t address) {
        std::uint32_t value = 0;
        std::memcpy(&value, arena().Ptr(address), 4);
        return value;
    }
    void Write(std::uint32_t address, std::uint32_t value) { std::memcpy(arena().Ptr(address), &value, 4); }
    void WriteBytes(std::uint32_t address, const void* bytes, std::size_t count) {
        if (count != 0) {
            std::memcpy(arena().Ptr(address), bytes, count);
        }
    }
    void SetAnswer(std::uint64_t value) { std::memcpy(arena().Ptr(kAnswer), &value, 8); }

    // The words of a call as the ARM ABI lays them out: the first four in
    // r0-r3, the rest on the stack.
    Pair Env(std::size_t entry, std::vector<std::uint32_t> words) {
        words.insert(words.begin(), jni.GuestEnv());
        armbat::A32Machine& machine = container.Machine();
        machine.CallNested(Read(Read(jni.GuestEnv()) + static_cast<std::uint32_t>(entry) * 4), words);
        return {machine.Reg(0), machine.Reg(1)};
    }

    // Java calls a native method, which does `inside`.
    void InNative(const std::function<void()>& inside);
    // The guest calls a Java method, which does `inside`.
    void InJava(const std::function<void()>& inside);

    // A handle for an object, as a JNI call that answers it gives.
    std::uint32_t Handle(Object* object) { return jni.GuestObject(&g_env, J().Refer(object)); }
    Object* Behind(std::uint32_t handle) { return J().Get(jni.ResolveGuestObject(handle), "the bridge"); }

    armbat::GuestContainer container;
    armbat::JniBridge& jni = Started();

private:
    const std::function<void()>* all_ = nullptr;

    // The bridge exists once the container has started.
    armbat::JniBridge& Started() {
        std::string error;
        if (!container.Start(&error)) {
            std::printf("FAIL container: %s\n", error.c_str());
            std::exit(1);
        }
        return container.Jni();
    }
};

// What Java's side gives a native method: the arm64 registers and stack.
struct NativeCall {
    std::uint64_t x[8] = {};
    std::uint64_t d[8] = {};
    std::vector<std::uint64_t> stack;
    std::uint64_t result = 0;     // x0
    std::uint64_t result_d = 0;   // d0
    std::string broke;
};

// Runs a trampoline's arm64 code. The host is not arm64, so its few kinds of
// instruction are done here one by one.
inline void RunTrampoline(const void* code, NativeCall& call) {
    if (code == nullptr) {
        call.broke = "no native is bound";
        return;
    }
    std::uint64_t x[32] = {};
    std::uint64_t d[8] = {};
    std::copy(call.x, call.x + 8, x);
    std::copy(call.d, call.d + 8, d);
    std::vector<std::uint64_t> memory(64);
    memory.insert(memory.end(), call.stack.begin(), call.stack.end());
    memory.resize(memory.size() + 16, 0xdeadbeefdeadbeef);
    x[31] = reinterpret_cast<std::uint64_t>(memory.data() + 64);
    const std::uint64_t entry_sp = x[31];
    constexpr std::uint64_t kReturn = 0x7e57ab1e;
    x[30] = kReturn;
    std::vector<std::uint32_t> words(24);
    std::memcpy(words.data(), code, 24 * 4);
    for (std::size_t pc = 0; pc < words.size(); ++pc) {
        const std::uint32_t op = words[pc];
        const std::uint32_t rd = op & 31;
        const std::uint32_t rn = (op >> 5) & 31;
        const std::uint32_t rm = (op >> 10) & 31;
        if ((op & 0xff800000) == 0xd1000000) {  // sub, sp or register
            x[rd] = x[rn] - ((op >> 10) & 0xfff);
        } else if ((op & 0xff800000) == 0x91000000) {  // add
            x[rd] = x[rn] + ((op >> 10) & 0xfff);
        } else if ((op & 0xffc00000) == 0xa9000000 || (op & 0xffc00000) == 0x6d000000) {  // stp x or d
            auto* const at = reinterpret_cast<std::uint64_t*>(x[rn] + ((op >> 15) & 0x7f) * 8);
            const bool vector = (op & 0xffc00000) == 0x6d000000;
            at[0] = vector ? d[rd] : x[rd];
            at[1] = vector ? d[rm] : x[rm];
        } else if ((op & 0xffc00000) == 0xf9000000) {  // str
            *reinterpret_cast<std::uint64_t*>(x[rn] + ((op >> 10) & 0xfff) * 8) = x[rd];
        } else if ((op & 0xffc00000) == 0xf9400000) {  // ldr
            x[rd] = *reinterpret_cast<std::uint64_t*>(x[rn] + ((op >> 10) & 0xfff) * 8);
        } else if ((op & 0xff800000) == 0x52800000) {  // movz w
            x[rd] = (op >> 5) & 0xffff;
        } else if ((op & 0xff800000) == 0xd2800000) {  // movz x
            x[rd] = static_cast<std::uint64_t>((op >> 5) & 0xffff) << (((op >> 21) & 3) * 16);
        } else if ((op & 0xff800000) == 0xf2800000) {  // movk
            const unsigned shift = ((op >> 21) & 3) * 16;
            x[rd] = (x[rd] & ~(std::uint64_t{0xffff} << shift)) | (static_cast<std::uint64_t>((op >> 5) & 0xffff) << shift);
        } else if ((op & 0xfffffc1f) == 0xd63f0000) {  // blr
            using Dispatch = std::uint64_t (*)(std::uint64_t*, std::uint64_t*, std::uint32_t);
            x[30] = reinterpret_cast<std::uint64_t>(code) + (pc + 1) * 4;
            const std::uint64_t answer = reinterpret_cast<Dispatch>(x[rn])(
                reinterpret_cast<std::uint64_t*>(x[0]), reinterpret_cast<std::uint64_t*>(x[1]),
                static_cast<std::uint32_t>(x[2]));
            // The callee may leave anything in the registers it does not keep.
            for (std::size_t i = 0; i < 18; ++i) {
                x[i] = 0xbad0bad0bad0bad0;
            }
            std::fill(d, d + 8, 0xbad0bad0bad0bad0);
            x[0] = answer;
        } else if ((op & 0xfffffc00) == 0x9e670000) {  // fmov d, x
            d[rd] = x[rn];
        } else if (op == 0xd65f03c0) {  // ret
            if (x[30] != kReturn) {
                call.broke = "the trampoline returns into itself";
            } else if (x[31] != entry_sp) {
                call.broke = "the trampoline moves the stack";
            }
            call.result = x[0];
            call.result_d = d[0];
            return;
        } else {
            char text[64];
            std::snprintf(text, sizeof text, "instruction 0x%08x is new to the test", op);
            call.broke = text;
            return;
        }
    }
    call.broke = "the trampoline has no end";
}

inline void Guest::InNative(const std::function<void()>& inside) {
    static const void* code = nullptr;
    Class* const type = J().ClassOf("t/Runner");
    if (code == nullptr) {
        J().AddMethod(type, "native", "()V", true, true);
        const std::uint32_t at = kMemory + kMemorySize - 64;
        WriteBytes(at + 16, "native", 7);
        WriteBytes(at + 32, "()V", 4);
        Write(at, at + 16);
        Write(at + 4, at + 32);
        Write(at + 8, kCode);
        Env(JNI_ENTRY(RegisterNatives), {Handle(type->object), at, 1});
        code = J().natives["t/Runner.native()V"];
    }
    Write(kCount, 0);
    const jobject reference = J().Refer(type->object, 'F');
    NativeCall call;
    call.x[1] = reinterpret_cast<std::uint64_t>(reference);
    const std::function<void()> saved = body;
    body = inside;
    RunTrampoline(code, call);
    body = saved;
    J().Forget(Java::Ref(reference));
    if (!call.broke.empty()) {
        J().Misuse(call.broke);
    }
}

inline void Guest::InJava(const std::function<void()>& inside) {
    static std::uint32_t target = 0;
    static std::uint32_t method = 0;
    static const std::function<void()>* running = nullptr;
    if (target == 0) {
        Class* const type = J().ClassOf("t/Runner");
        J().AddMethod(type, "java", "()V", true)->run = [](Object*, const jvalue*) {
            (*running)();
            return jvalue{};
        };
        const std::uint32_t at = kMemory + kMemorySize - 64;
        WriteBytes(at, "java", 5);
        WriteBytes(at + 16, "()V", 4);
        target = Env(JNI_ENTRY(NewGlobalRef), {Handle(type->object)}).low;
        method = Env(JNI_ENTRY(GetStaticMethodID), {target, at, at + 16}).low;
    }
    const std::function<void()>* const outer = running;
    running = &inside;
    Env(JNI_ENTRY(CallStaticVoidMethod), {target, method});
    running = outer;
}

// prop::Check, each case with nothing left over from the one before it.
template <typename Property>
void Check(const char* name, int cases, Property property) {
    prop::Check(name, cases, [&](prop::Random& random) {
        J().misuse.clear();
        J().pending = nullptr;
        return std::string(property(random));
    });
}

}  // namespace fakejava

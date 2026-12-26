// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Finding native code and Java members by name
// (runtime/src/jni/jni_bridge.cpp). A Java_* symbol is written here by the JNI
// specification's rules for any class and method name, and the bridge has to
// bind it to that method and no other, also when reflection cannot list the
// class and its dex has to say what it declares.
#include "jni_dex.h"
#include "jni_java.h"
#include "property.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <set>

using namespace fakejava;

namespace {

Guest* g_guest;

// ---- names -------------------------------------------------------------------

// JNI's mangling: ASCII letters and digits stay, `/` is `_`, `_` is `_1`, `;`
// is `_2`, `[` is `_3`, every other UTF-16 unit is `_0` and four hex digits.
std::string Mangle(const std::string& name) {
    std::string out;
    for (const jchar unit : Units(name)) {
        if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') || (unit >= '0' && unit <= '9')) {
            out += static_cast<char>(unit);
        } else if (unit == '/' || unit == '_' || unit == ';' || unit == '[') {
            out += unit == '/' ? "_" : unit == '_' ? "_1" : unit == ';' ? "_2" : "_3";
        } else {
            char text[8];
            std::snprintf(text, sizeof text, "_0%04x", unit);
            out += text;
        }
    }
    return out;
}

std::string Identifier(prop::Random& random) {
    static const std::vector<std::string> first = {"a", "b", "Foo", "native", "_", "$", "h\xc3\xa9", "\xe4\xb8\xad"};
    static const std::vector<std::string> later = {"a", "B", "0", "1", "2", "3", "_", "__", "$", "$1", "-x",
                                                   "\xc3\xa9", "0024", "_1", "\xed\xa0\xb5\xed\xb2\x9c"};
    std::string name = random.Pick(first);
    for (std::uint32_t i = random.Below(4); i != 0; --i) {
        name += random.Pick(later);
    }
    return name;
}

std::string RandomSignature(prop::Random& random) {
    static const std::vector<std::string> types = {
        "I", "J", "Z", "D", "[I", "[[B", "Ljava/lang/String;", "[Ljava/lang/String;", "La/_b;", "La/B$C;", "Lh\xc3\xa9/X;"};
    std::string text = "(";
    for (std::uint32_t i = random.Below(4); i != 0; --i) {
        text += random.Pick(types);
    }
    text += ")";
    return text + (random.Chance(50) ? "V" : random.Pick(types));
}

// ---- the classes, and an archive whose dex declares them ---------------------

std::vector<Class*> g_classes;

void Append(std::string& file, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        file += static_cast<char>(value >> (i * 8));
    }
}

// A zip of stored entries; the reader does not compare checksums.
void WriteArchive(const std::string& path, const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string file;
    std::string directory;
    for (const auto& [name, bytes] : entries) {
        const auto offset = static_cast<std::uint32_t>(file.size());
        const auto size = static_cast<std::uint32_t>(bytes.size());
        Append(file, 0x04034b50, 4);
        std::string common;
        for (const auto& [value, width] : std::vector<std::pair<std::uint32_t, int>>{
                 {20, 2}, {0, 2}, {0, 2}, {0, 4}, {0, 4}, {size, 4}, {size, 4},
                 {static_cast<std::uint32_t>(name.size()), 2}, {0, 2}}) {
            Append(common, value, width);
        }
        file += common + name + bytes;
        Append(directory, 0x02014b50, 4);
        Append(directory, 20, 2);
        directory += common;
        for (const auto& [value, width] :
             std::vector<std::pair<std::uint32_t, int>>{{0, 2}, {0, 2}, {0, 2}, {0, 4}, {offset, 4}}) {
            Append(directory, value, width);
        }
        directory += name;
    }
    const auto start = static_cast<std::uint32_t>(file.size());
    file += directory;
    Append(file, 0x06054b50, 4);
    Append(file, 0, 4);
    Append(file, static_cast<std::uint32_t>(entries.size()), 2);
    Append(file, static_cast<std::uint32_t>(entries.size()), 2);
    Append(file, static_cast<std::uint32_t>(directory.size()), 4);
    Append(file, start, 4);
    Append(file, 0, 2);
    std::FILE* const out = std::fopen(path.c_str(), "wb");
    std::fwrite(file.data(), 1, file.size(), out);
    std::fclose(out);
}

void MakeWorld(const std::string& folder) {
    Java& java = J();
    prop::Random random(1);
    std::vector<dex::Class> declared;
    while (g_classes.size() < 60) {
        std::string name = Identifier(random);
        for (std::uint32_t i = random.Below(3); i != 0; --i) {
            name += "/" + Identifier(random);
        }
        if (java.classes.count(name) != 0) {
            continue;
        }
        Class* const type = java.AddClass(name);
        g_classes.push_back(type);
        dex::Class made;
        made.descriptor = "L" + name + ";";
        std::set<std::string> known;
        for (std::uint32_t i = 1 + random.Below(4); i != 0; --i) {
            const std::string method = Identifier(random);
            // Overloads, some of them plain Java.
            for (std::uint32_t j = random.Chance(40) ? 1 + random.Below(3) : 1; j != 0; --j) {
                const std::string signature = random.Chance(20) ? "()V" : RandomSignature(random);
                const std::string arguments = method + signature.substr(0, signature.find(')'));
                if (!known.insert(arguments).second) {
                    continue;
                }
                const bool native = random.Chance(75);
                java.AddMethod(type, method, signature, random.Chance(50), native);
                dex::Method entry;
                entry.name = method;
                entry.parameters = Parameters(signature);
                entry.result = Result(signature);
                entry.native = native;
                (random.Chance(50) ? made.direct : made.virtuals).push_back(entry);
            }
        }
        declared.push_back(made);
    }
    const auto text = [](const dex::Bytes& bytes) { return std::string(bytes.begin(), bytes.end()); };
    const std::vector<dex::Class> one(declared.begin(), declared.begin() + 30);
    const std::vector<dex::Class> two(declared.begin() + 30, declared.end());
    const std::string archive = folder + "/world.apk";
    WriteArchive(archive, {{"classes.dex", text(dex::Assemble(random, one))},
                           {"classes2.dex", text(dex::Assemble(random, two))},
                           {"lib/armeabi-v7a/libx.so", "x"}});
    std::string error;
    // The folder it would start bionic in cannot be made, so the archive is
    // open and nothing else has happened.
    g_guest->container.LoadApk(archive, archive + "/cache", 0, &error);
    if (g_guest->container.Apk() == nullptr) {
        std::printf("FAIL the archive did not open: %s\n", error.c_str());
        std::exit(1);
    }
    std::remove(archive.c_str());
}

// ---- binding -----------------------------------------------------------------

std::string BindsEachSymbol(prop::Random& random, bool no_parameters) {
    Guest& guest = *g_guest;
    Java& java = J();
    java.natives.clear();
    struct Expected {
        const Class* type;
        const Method* method;
        std::string symbol;
        std::uint32_t number;
    };
    std::vector<Expected> expected;
    std::vector<armbat::GuestContainer::GuestExport> exports;
    const auto add = [&](const std::string& symbol) {
        // Code that leaves its own number behind.
        const auto number = static_cast<std::uint32_t>(exports.size()) + 1;
        const std::uint32_t at = Guest::kMemory + number * 32;
        const std::uint32_t code[] = {0xe3003000,           // movw r3, #0
                                      0xe3463001,           // movt r3, #0x6001, inside the memory
                                      0xe300c000 | number,  // movw r12, #number
                                      0xe583c000,           // str r12, [r3]
                                      0xe3a00000,           // mov r0, #0
                                      0xe12fff1e};          // bx lr
        guest.container.Machine().LoadCode(at, code, sizeof code);
        exports.push_back({symbol, at});
        return number;
    };
    std::vector<Class*> chosen;
    for (std::uint32_t i = 1 + random.Below(4); i != 0; --i) {
        Class* const type = random.Pick(g_classes);
        if (std::find(chosen.begin(), chosen.end(), type) == chosen.end()) {
            chosen.push_back(type);
            guest.Env(JNI_ENTRY(UnregisterNatives), {guest.Handle(type->object)});  // of an earlier round
            type->listing_fails = random.Chance(25);
        }
    }
    std::set<std::string> symbols;
    for (Class* const type : chosen) {
        for (const Method& method : type->methods) {
            if (!method.native || random.Chance(15)) {
                continue;
            }
            // The signature is part of the symbol when another native method
            // has the name; javah then writes it for every one, also for the
            // one without parameters, whose symbol ends in two underscores.
            // That one has a property of its own.
            std::uint32_t same = 0;
            for (const Method& other : type->methods) {
                same += other.native && other.name == method.name ? 1 : 0;
            }
            if (!no_parameters && same > 1 && method.signature[1] == ')') {
                continue;
            }
            std::string symbol = "Java_" + Mangle(type->name) + "_" + Mangle(method.name);
            if (same > 1 || random.Chance(10)) {
                symbol += "__" + Mangle(method.signature.substr(1, method.signature.find(')') - 1));
            }
            if (symbols.insert(symbol).second) {
                expected.push_back({type, &method, symbol, 0});
            }
        }
    }
    for (std::size_t i = expected.size(); i > 1; --i) {
        std::swap(expected[i - 1], expected[random.Below(static_cast<std::uint32_t>(i))]);
    }
    static const std::vector<std::string> noise = {
        "JNI_OnLoad", "Java_", "Java_a", "Java__", "Java_none_Such_method", "Java_none_1Such_method__I",
        "_Z4initv", "Java_none_00zzz_x", "Java_none_0"};
    for (Expected& entry : expected) {
        if (random.Chance(20)) {
            add(random.Pick(noise));
        }
        entry.number = add(entry.symbol);
    }
    const int globals = java.live['G'];
    guest.jni.BindExports(&g_env, exports);
    // Another library loaded later has some of the names, too: the method stays
    // with the first.
    const auto first = static_cast<std::ptrdiff_t>(exports.size());
    for (const Expected& entry : expected) {
        if (random.Chance(30)) {
            add(entry.symbol);
        }
    }
    guest.jni.BindExports(&g_env, {exports.begin() + first, exports.end()});
    if (java.pending != nullptr) {
        return "left " + java.pending->type + " pending";
    }

    for (const Class* const type : chosen) {
        for (const Method& method : type->methods) {
            const std::string key = type->name + "." + method.name + method.signature;
            const auto bound = java.natives.find(key);
            const auto wanted = std::find_if(expected.begin(), expected.end(),
                                             [&](const Expected& entry) { return entry.method == &method; });
            const std::string about = key + (type->listing_fails ? " (not listed)" : "");
            if ((bound != java.natives.end()) != (wanted != expected.end())) {
                std::string other;
                if (bound != java.natives.end()) {
                    other = " is bound and has no symbol";
                } else {
                    other = " is not bound to " + wanted->symbol;
                }
                return about + other;
            }
            if (wanted == expected.end()) {
                continue;
            }
            NativeCall call;
            Object* const self = java.New(type->name);
            const jobject reference = java.Refer(self, 'F');
            call.x[1] = reinterpret_cast<std::uint64_t>(reference);
            call.stack.assign(8, 0);
            guest.Write(0x60010000, 0);
            RunTrampoline(bound->second, call);
            java.Forget(Java::Ref(reference));
            const std::uint32_t ran = guest.Read(0x60010000);
            if (ran != wanted->number || !call.broke.empty()) {
                return about + " runs " + (ran == 0 ? "nothing" : exports[ran - 1].symbol) + ", not " + wanted->symbol +
                       call.broke;
            }
        }
    }
    // A class is looked up through a handle at most; none of it stays.
    if (java.live['G'] > globals + static_cast<int>(symbols.size()) + 12) {
        return "left " + std::to_string(java.live['G'] - globals) + " global references";
    }
    return java.misuse;
}

// ---- lookups -----------------------------------------------------------------

// Android hides members of its own classes from an application, but not from a
// library's JNI_OnLoad, which runs in the platform's frame. A member an
// application class does not have is missing in both.
std::string HiddenMembers(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    static int made = 0;
    const bool boot = random.Chance(60);
    Class* const type = java.AddClass("h/Hidden" + std::to_string(++made), boot);
    const bool is_static = random.Chance(50);
    const bool hidden = random.Chance(70);
    const bool exists = random.Chance(85);
    const bool field = random.Chance(50);
    const bool entry = random.Chance(50);
    if (exists && field) {
        Field member;
        member.name = "member";
        member.signature = "J";
        member.is_static = is_static;
        member.hidden = hidden;
        type->fields.push_back(member);
    } else if (exists) {
        java.AddMethod(type, "member", "()V", is_static)->hidden = hidden;
    }
    const char* const signature = field ? "J" : "()V";
    guest.WriteBytes(Guest::kMemory, "member", 7);
    guest.WriteBytes(Guest::kMemory + 16, signature, std::strlen(signature) + 1);
    static const std::size_t kEntries[2][2] = {{JNI_ENTRY(GetMethodID), JNI_ENTRY(GetStaticMethodID)},
                                               {JNI_ENTRY(GetFieldID), JNI_ENTRY(GetStaticFieldID)}};
    const std::uint32_t handle = guest.Handle(type->object);
    std::uint32_t id = 0;
    {
        std::unique_ptr<armbat::LibraryEntryScope> scope;
        if (entry) {
            scope = std::make_unique<armbat::LibraryEntryScope>();
        }
        id = guest.Env(kEntries[field ? 1 : 0][is_static ? 1 : 0], {handle, Guest::kMemory, Guest::kMemory + 16}).low;
    }
    // The class was not found and the guest asks on: null, as for a member that
    // is not there.
    if (guest.Env(kEntries[field ? 1 : 0][is_static ? 1 : 0], {0, Guest::kMemory, Guest::kMemory + 16}).low != 0) {
        return "a member of no class was found";
    }
    java.pending = nullptr;
    const bool found = exists && (!hidden || (boot && entry));
    if ((id != 0) != found) {
        return std::string(hidden ? "a hidden " : "a ") + (is_static ? "static " : "") + (field ? "field" : "method") +
               " of " + (boot ? "the platform" : "the app") + (exists ? "" : " that is not there") +
               (entry ? " in a library's entry" : "") + (found ? " was not found" : " was found");
    }
    return java.misuse;
}

// The names FindClass takes: "a/B", "[I", "[La/B;". A class only ART's own
// lookup finds (a loader a plugin made) is found too, and nothing for a name
// that is no class.
std::string FindsClasses(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    static const std::vector<std::string> arrays = {"[I", "[[J", "[Ljava/lang/String;", "[[La/B$C;"};
    static int made = 0;
    const std::uint32_t what = random.Below(4);
    std::string name = "no/Such$Class";
    const Class* want = nullptr;
    if (what == 0) {
        want = random.Pick(g_classes);
        name = want->name;
    } else if (what == 1) {
        name = random.Pick(arrays);
        want = java.ClassOf(name);
    } else if (what == 2) {
        name = "plugin/Class" + std::to_string(++made);
        Class* const added = java.AddClass(name);
        added->only_art_finds = true;
        want = added;
    }
    guest.WriteBytes(Guest::kMemory, name.c_str(), name.size() + 1);
    const std::uint32_t handle = guest.Env(JNI_ENTRY(FindClass), {Guest::kMemory}).low;
    const Object* const found = guest.Behind(handle);
    java.pending = nullptr;
    if (found != (want != nullptr ? want->object : nullptr)) {
        return "FindClass " + name + (found == nullptr ? " found nothing" : " found something else");
    }
    return java.misuse;
}

// A library's entry finds the classes of the loader the library is loaded for,
// also when one entry loads the next library for another loader, and nobody
// finds them after it (Netflix's libe272.so).
std::string FindsClassesOfTheEntrysLoader(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    static int made = 0;
    struct Loader {
        Object* object;
        Class* type;
    };
    std::vector<Loader> loaders;
    for (std::uint32_t i = 1 + random.Below(3); i != 0; --i) {
        Object* const object = java.New("java/lang/ClassLoader");
        Class* const type = java.AddClass("own/Class" + std::to_string(++made));
        type->only_on = object;
        loaders.push_back({object, type});
    }
    std::string wrong;
    const auto look = [&](const Loader* inside) {
        for (const Loader& loader : loaders) {
            guest.WriteBytes(Guest::kMemory, loader.type->name.c_str(), loader.type->name.size() + 1);
            const std::uint32_t handle = guest.Env(JNI_ENTRY(FindClass), {Guest::kMemory}).low;
            const Object* const want = &loader == inside ? loader.type->object : nullptr;
            if (guest.Behind(handle) != want) {
                wrong = want != nullptr ? "a class of the entry's loader was not found"
                                        : "a class of a loader the library is not loaded for was found";
            }
        }
        // The archive's own stay in sight.
        const Class* const own = random.Pick(g_classes);
        guest.WriteBytes(Guest::kMemory, own->name.c_str(), own->name.size() + 1);
        if (guest.Behind(guest.Env(JNI_ENTRY(FindClass), {Guest::kMemory}).low) != own->object) {
            wrong = "a class of the archive's was not found";
        }
    };
    const std::function<void(std::size_t)> enter = [&](std::size_t depth) {
        const Loader* const inside = depth < loaders.size() ? &loaders[depth] : nullptr;
        const jobject reference = inside != nullptr ? java.Refer(inside->object) : nullptr;
        {
            const armbat::LibraryEntryScope scope(reference);
            look(inside);
            if (inside != nullptr) {
                enter(depth + 1);
                look(inside);
            }
        }
    };
    enter(0);
    look(nullptr);
    java.pending = nullptr;
    return !wrong.empty() ? wrong : java.misuse;
}

// The class was not found and the guest asks on with null. ART ends the process
// for each of these.
std::string NullClasses(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    const Class* const type = random.Pick(g_classes);
    const std::uint32_t known = guest.Handle(type->object);
    guest.WriteBytes(Guest::kMemory + 16, "member", 7);
    guest.WriteBytes(Guest::kMemory + 32, "()V", 4);
    guest.Write(Guest::kMemory, Guest::kMemory + 16);
    guest.Write(Guest::kMemory + 4, Guest::kMemory + 32);
    guest.Write(Guest::kMemory + 8, Guest::kMemory + 64);
    const std::uint32_t count = random.Below(2);
    if (guest.Env(JNI_ENTRY(RegisterNatives), {0, Guest::kMemory, count}).low != static_cast<std::uint32_t>(JNI_ERR)) {
        return "RegisterNatives on no class did not fail";
    }
    if (guest.Env(JNI_ENTRY(IsInstanceOf), {known, 0}).low != 0) {
        return "an object is an instance of no class";
    }
    const bool first = random.Chance(50);
    if (guest.Env(JNI_ENTRY(IsAssignableFrom), {first ? 0 : known, first ? known : 0}).low != 0) {
        return "no class was assignable";
    }
    if (guest.Env(JNI_ENTRY(NewObjectArray), {random.Below(4), 0, 0}).low != 0) {
        return "an array of no class was made";
    }
    return java.misuse;
}

// A dialog or a toast a library shows is shown by the container, once, and
// what goes wrong there reaches the library; every other show(), and all of
// them without a container that takes them, goes where it was sent.
std::string ShowsThroughTheContainer(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    static int made = 0;
    const std::string number = std::to_string(++made);
    std::vector<std::pair<const Method*, Object*>> calls;
    const bool throws = random.Chance(30);
    // The bridge keeps what it learned of a method, so each case has new ones.
    const auto add = [&](Class* owner, const char* signature, bool is_static) -> const Method* {
        owner->methods.emplace_front();
        Method* const method = &owner->methods.front();
        method->owner = owner;
        method->name = "show";
        method->signature = signature;
        method->is_static = is_static;
        method->run = [&, method](Object* self, const jvalue* args) {
            calls.emplace_back(method, method->is_static ? J().Get(args[0].l, "GuestUi") : self);
            if (throws) {
                J().Throw("java/lang/IllegalStateException", "no window");
            }
            return jvalue{};
        };
        return method;
    };
    const auto derive = [&](const char* name, Class* parent) {
        Class* const type = java.AddClass(name + number);
        type->parent = parent;
        return type;
    };
    Class* const dialog = java.ClassOf("android/app/Dialog");
    Class* const toast = java.ClassOf("android/widget/Toast");
    Class* const alert = java.ClassOf("android/app/AlertDialog");
    alert->parent = dialog;
    Class* const own = derive("game/Own", dialog);
    Class* const stranger = derive("game/Stranger", nullptr);
    Class* const ui = derive("dev/armbat/GuestUi", nullptr);
    const Method* const dialog_show = add(dialog, "()V", false);
    const Method* const toast_show = add(toast, "()V", false);
    const Method* const own_show = add(own, "()V", false);
    const Method* const stranger_show = add(stranger, "()V", false);
    const Method* const ui_dialog = add(ui, "(Landroid/app/Dialog;)V", true);
    const bool takes_toasts = random.Chance(70);
    const Method* const ui_toast = takes_toasts ? add(ui, "(Landroid/widget/Toast;)V", true) : nullptr;

    const bool there = random.Chance(70);
    guest.jni.ShowThrough(&g_env, there ? static_cast<jclass>(java.Refer(ui->object)) : nullptr);
    if (java.pending != nullptr) {
        return "looking for the container's methods left an exception";
    }
    struct Case {
        Class* type;
        const Method* original;
        const Method* container;
    };
    const std::vector<Case> all = {{dialog, dialog_show, ui_dialog},
                                   {alert, dialog_show, ui_dialog},
                                   {derive("game/Box", alert), dialog_show, ui_dialog},
                                   {toast, toast_show, ui_toast},
                                   {own, own_show, nullptr},
                                   {derive("game/OwnBox", own), own_show, nullptr},
                                   {stranger, stranger_show, nullptr}};
    guest.WriteBytes(Guest::kMemory, "show", 5);
    guest.WriteBytes(Guest::kMemory + 16, "()V", 4);
    for (int i = 0; i < 6; ++i) {
        const Case& each = random.Pick(all);
        const std::uint32_t type = guest.Handle(each.type->object);
        Object* const object = java.New(each.type->name);
        const std::uint32_t receiver = guest.Handle(object);
        const std::uint32_t method =
            guest.Env(JNI_ENTRY(GetMethodID), {type, Guest::kMemory, Guest::kMemory + 16}).low;
        const bool nonvirtual = random.Chance(20);
        calls.clear();
        if (nonvirtual) {
            guest.Env(JNI_ENTRY(CallNonvirtualVoidMethod), {receiver, type, method});
        } else {
            const std::size_t entries[] = {JNI_ENTRY(CallVoidMethod), JNI_ENTRY(CallVoidMethodV),
                                           JNI_ENTRY(CallVoidMethodA)};
            guest.Env(entries[random.Below(3)], {receiver, method, Guest::kMemory + 64});
        }
        const Method* const want = there && !nonvirtual && each.container != nullptr ? each.container : each.original;
        if (calls.size() != 1 || calls[0].first != want || calls[0].second != object) {
            return "show() of " + each.type->name + (there ? "" : " without a container's") + (nonvirtual ? ", nonvirtual," : "") +
                   " went to " + (calls.empty() ? "nobody" : calls[0].first->owner->name) + ", " +
                   std::to_string(calls.size()) + " calls";
        }
        if ((guest.Env(JNI_ENTRY(ExceptionCheck), {}).low != 0) != throws) {
            return throws ? "the library does not see what show() threw" : "the library sees an exception nobody threw";
        }
        guest.Env(JNI_ENTRY(ExceptionClear), {});
    }
    guest.jni.ShowThrough(&g_env, nullptr);
    return java.misuse;
}

// A PendingIntent a library makes is made by the container's method of the same
// name and signature, with what was passed; any other call, and every one
// without a container's method, goes where it was sent. Battlepillars (Mono)
// makes its Java calls from native code, where no dex rewrite sees them.
std::string PendingThroughTheContainer(prop::Random& random) {
    Guest& guest = *g_guest;
    Java& java = J();
    static int made = 0;
    static const std::string one = "(Landroid/content/Context;ILandroid/content/Intent;I";
    static const std::string some = "(Landroid/content/Context;I[Landroid/content/Intent;I";
    static const std::string end = ")Landroid/app/PendingIntent;";
    static const std::string bundle = "Landroid/os/Bundle;";
    static const std::vector<std::pair<std::string, std::string>> factories = {
        {"getActivity", one + end},   {"getActivity", one + bundle + end},
        {"getActivities", some + end}, {"getActivities", some + bundle + end},
        {"getBroadcast", one + end},  {"getService", one + end}, {"getForegroundService", one + end}};
    Class* const pending = java.ClassOf("android/app/PendingIntent");
    Class* const maker = java.AddClass("dev/armbat/GuestPendingIntents" + std::to_string(++made));
    Class* const stranger = java.AddClass("game/Maker" + std::to_string(made));
    const bool throws = random.Chance(20);
    Object* const answer = random.Chance(20) ? nullptr : java.New("android/app/PendingIntent");
    struct Seen {
        const Method* method;
        Object* on;
        std::vector<jvalue> values;
        std::vector<Object*> objects;
    };
    std::vector<Seen> calls;
    // The bridge keeps what it learned of a method, so each case has new ones.
    const auto add = [&](Class* owner, const std::string& name, const std::string& signature) -> const Method* {
        owner->methods.emplace_front();
        Method* const method = &owner->methods.front();
        method->owner = owner;
        method->name = name;
        method->signature = signature;
        method->is_static = true;
        method->run = [&, method](Object* on, const jvalue* args) {
            Seen seen{method, on, {}, {}};
            for (int i = 0; i < 4; ++i) {
                seen.values.push_back(args[i]);
                seen.objects.push_back(i % 2 == 0 ? J().Get(args[i].l, "a factory") : nullptr);
            }
            calls.push_back(seen);
            if (throws) {
                J().Throw("java/lang/IllegalArgumentException", "one of FLAG_IMMUTABLE or FLAG_MUTABLE");
                return jvalue{};
            }
            jvalue result{};
            result.l = J().Refer(answer);
            return result;
        };
        return method;
    };
    struct Case {
        Class* type;
        std::string name;
        std::string signature;
        const Method* original;
        const Method* container;
    };
    std::vector<Case> all;
    for (const auto& [name, signature] : factories) {
        const Method* const own = add(pending, name, signature);
        const Method* const ours = random.Chance(85) ? add(maker, name, signature) : nullptr;
        all.push_back({pending, name, signature, own, ours});
        all.push_back({stranger, name, signature, add(stranger, name, signature), nullptr});
    }
    const std::string near = one + "I" + end;
    all.push_back({pending, "getBroadcast", near, add(pending, "getBroadcast", near), nullptr});
    const bool there = random.Chance(80);
    guest.jni.MakePendingThrough(&g_env, there ? static_cast<jclass>(java.Refer(maker->object)) : nullptr);
    if (java.pending != nullptr) {
        return "looking for the container's methods left an exception";
    }
    for (int i = 0; i < 6; ++i) {
        const Case& each = random.Pick(all);
        guest.WriteBytes(Guest::kMemory, each.name.c_str(), each.name.size() + 1);
        guest.WriteBytes(Guest::kMemory + 64, each.signature.c_str(), each.signature.size() + 1);
        const std::uint32_t type = guest.Handle(each.type->object);
        const std::uint32_t method =
            guest.Env(JNI_ENTRY(GetStaticMethodID), {type, Guest::kMemory, Guest::kMemory + 64}).low;
        Object* const context = java.New("android/content/Context");
        Object* const intent = java.New("android/content/Intent");
        const std::uint32_t code = random.Below(1000);
        const std::uint32_t flags = random.Chance(50) ? 0 : 1u << 28;
        // A jvalue is eight bytes, a va_list's words are four.
        const bool list = random.Chance(50);
        const std::uint32_t step = list ? 4 : 8;
        const std::uint32_t words[] = {guest.Handle(context), code, guest.Handle(intent), flags, 0};
        for (std::uint32_t at = 0; at < 5; ++at) {
            guest.Write(Guest::kMemory + 512 + at * step, words[at]);
        }
        calls.clear();
        const std::uint32_t got = guest.Env(list ? JNI_ENTRY(CallStaticObjectMethodV) : JNI_ENTRY(CallStaticObjectMethodA),
                                            {type, method, Guest::kMemory + 512}).low;
        const Method* const want = there && each.container != nullptr ? each.container : each.original;
        const std::string about = each.type->name + "." + each.name + each.signature + (there ? "" : " without a container's");
        if (calls.size() != 1 || calls[0].method != want) {
            return about + " went to " + (calls.empty() ? "nobody" : calls[0].method->owner->name);
        }
        if (calls[0].on != want->owner->object) {
            return about + " was called on the wrong class, which CheckJNI ends the process for";
        }
        const Seen& seen = calls[0];
        if (seen.objects[0] != context || seen.objects[2] != intent || seen.values[1].i != static_cast<jint>(code) ||
            seen.values[3].i != static_cast<jint>(flags)) {
            return about + " got other arguments";
        }
        if ((guest.Env(JNI_ENTRY(ExceptionCheck), {}).low != 0) != throws) {
            return about + (throws ? ": the library does not see what it threw" : ": an exception nobody threw");
        }
        guest.Env(JNI_ENTRY(ExceptionClear), {});
        if (!throws && (got == 0 ? nullptr : guest.Behind(got)) != answer) {
            return about + " gave another PendingIntent";
        }
    }
    guest.jni.MakePendingThrough(&g_env, nullptr);
    return java.misuse;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string folder = std::string(argc > 1 ? argv[1] : ".") + "/jni_names";
    mkdir(folder.c_str(), 0755);
    g_guest = new Guest;
    MakeWorld(folder);
    rmdir(folder.c_str());
    g_guest->Run([] {
        Check("a Java_* symbol is bound to the method it names", 600,
              [](prop::Random& random) { return BindsEachSymbol(random, false); });
        Check("an overload without parameters gets its own code", 300,
              [](prop::Random& random) { return BindsEachSymbol(random, true); });
        Check("a hidden member is found for a library's entry only", 300, HiddenMembers);
        Check("FindClass finds what Android finds", 200, FindsClasses);
        Check("a library's entry finds the classes it is loaded for", 200, FindsClassesOfTheEntrysLoader);
        Check("a null class never reaches Android", 50, NullClasses);
        Check("a library's dialog is shown by the container", 300, ShowsThroughTheContainer);
        Check("a library's PendingIntent is made by the container", 300, PendingThroughTheContainer);
    });
    std::fflush(stdout);
    std::_Exit(prop::Finish());  // the container's threads are still parked
}

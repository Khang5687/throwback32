// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// What the application's Java side asks of the container by JNI
// (runtime/src/jni/armbat_container.cpp, in no host library and therefore
// included here). Java is a small model that keeps the platform's rules: a
// hidden member is found only from a thread without Java frames, a compat
// change is on from the target after the one its annotation names.
#include "../../runtime/src/jni/armbat_container.cpp"

#include "jni_java.h"
#include "property.h"

#include <set>

using namespace fakejava;

// The phone's own parts, which a host library does not have.
namespace armbat {
void SetWindowFlagsMethod(void*, void*, void*) {}
std::uint32_t GuestWindowSurfaceCount() { return 0; }
}  // namespace armbat

namespace {

bool OnTrustedThread() { return std::this_thread::get_id() != J().main_thread; }

Object* Longs(const std::vector<jlong>& values) {
    Object* const array = J().New("[J");
    array->bytes.resize(values.size() * 8);
    if (!values.empty()) {
        std::memcpy(array->bytes.data(), values.data(), array->bytes.size());
    }
    return array;
}

// ---- the archive's target SDK ------------------------------------------------

struct Runtime {
    int target = 36;
    Object* object = nullptr;
    Field* disabled = nullptr;
    bool refuses = false;  // the setter throws
    // What ActivityThread gives each part of the platform with a rule of its own.
    struct Rule {
        std::string method;
        int value = -1;
        bool refuses = false;
        Method* set = nullptr;
    } rules[3] = {{"setTargetSdkVersion"}, {"updateCheckRecycle"}, {"setThrowExceptionForUpperArrayOutOfBounds"}};
} g_runtime;

void AddRuntime() {
    Java& java = J();
    Class* const type = java.AddClass("dalvik/system/VMRuntime", true);
    g_runtime.object = java.New("dalvik/system/VMRuntime");
    const auto add = [&](const char* name, const char* signature, bool is_static, auto run) {
        Method* const method = java.AddMethod(type, name, signature, is_static);
        method->hidden = true;
        method->run = run;
    };
    add("getRuntime", "()Ldalvik/system/VMRuntime;", true,
        [](Object*, const jvalue*) { return Answer(g_runtime.object); });
    add("getTargetSdkVersion", "()I", false, [](Object*, const jvalue*) {
        jvalue value{};
        value.i = g_runtime.target;
        return value;
    });
    add("setTargetSdkVersion", "(I)V", false, [](Object*, const jvalue* arguments) {
        g_runtime.target = arguments[0].i;
        return jvalue{};
    });
    add("setDisabledCompatChanges", "([J)V", false, [](Object*, const jvalue* arguments) {
        if (g_runtime.refuses) {
            J().Throw("java/lang/IllegalStateException");
        } else {
            g_runtime.disabled->object = J().Get(arguments[0].l, "setDisabledCompatChanges");
            // The caller's array: Java copies it, and its bytes outlive it here.
            g_runtime.disabled->object->frees_bytes = false;
        }
        return jvalue{};
    });
    Field field;
    field.name = "disabledCompatChanges";
    field.signature = "[J";
    field.hidden = true;
    type->fields.push_back(field);
    g_runtime.disabled = &type->fields.back();

    static const char* const kTypes[] = {"android/graphics/Compatibility", "android/os/Message", "android/util/UtilConfig"};
    for (int i = 0; i < 3; ++i) {
        Runtime::Rule* const rule = &g_runtime.rules[i];
        rule->set = java.AddMethod(java.AddClass(kTypes[i], true), rule->method, i == 2 ? "(Z)V" : "(I)V", true);
        rule->set->hidden = true;
        rule->set->run = [rule, i](Object*, const jvalue* arguments) {
            if (rule->refuses) {
                J().Throw("java/lang/IllegalStateException");
            } else {
                rule->value = i == 2 ? arguments[0].z : arguments[0].i;
            }
            return jvalue{};
        };
    }
}

// The platform opens its non-SDK lists by the target the VM was given and by
// compat changes that are on after a target. Without both, an archive that
// targets 29 is refused members a phone gives it. The VM only moves down, to 26
// at the lowest, and a change somebody else turned off stays off.
std::string TakesArchiveTarget(prop::Random& random) {
    // AOSP: @EnabledAfter(P), @EnabledAfter(Q), @EnabledAfter(Q).
    static const std::map<jlong, int> enabled_after = {{149997251, 28}, {149994052, 29}, {142365358, 29}};
    const int process = 26 + static_cast<int>(random.Below(12));
    const int archive = static_cast<int>(random.Below(42)) - 1;
    std::vector<jlong> before;
    for (std::uint32_t i = random.Below(4); i != 0; --i) {
        const jlong id = random.Chance(40) ? std::next(enabled_after.begin(), random.Below(3))->first
                                           : static_cast<jlong>(random.Below(1000000));
        if (std::find(before.begin(), before.end(), id) == before.end()) {
            before.push_back(id);
        }
    }
    g_runtime.target = process;
    g_runtime.refuses = random.Chance(10);
    g_runtime.disabled->object = before.empty() && random.Chance(50) ? nullptr : Longs(before);
    // The rules take the archive's own target, not the VM's 26 at least. An
    // Android without one of the calls, or one that throws, keeps that rule.
    for (Runtime::Rule& rule : g_runtime.rules) {
        rule.value = -1;
        rule.refuses = random.Chance(10);
        rule.set->name = random.Chance(10) ? "gone" : rule.method;
    }
    const int globals = J().live['G'];
    MatchVmTargetSdk(&g_env, archive);

    const std::string about =
        "process " + std::to_string(process) + ", archive " + std::to_string(archive) + ": ";
    const int target = archive <= 0 ? process : std::min(process, std::max(archive, 26));
    if (g_runtime.target != target) {
        return about + "the VM's target is " + std::to_string(g_runtime.target) + ", not " + std::to_string(target);
    }
    for (int i = 0; i < 3; ++i) {
        const Runtime::Rule& rule = g_runtime.rules[i];
        const int given = i < 2 ? archive : archive > 28;  // from Android 10 an index past the end throws
        const int value = archive <= 0 || rule.set->name == "gone" || rule.refuses ? -1 : given;
        if (rule.value != value) {
            return about + rule.method + " got " + std::to_string(rule.value) + ", not " + std::to_string(value);
        }
    }
    std::set<jlong> want(before.begin(), before.end());
    for (const auto& [id, last] : enabled_after) {
        if (archive > 0 && archive <= last && !g_runtime.refuses) {
            want.insert(id);
        }
    }
    std::vector<jlong> after;
    if (const Object* const array = g_runtime.disabled->object; array != nullptr && !array->bytes.empty()) {
        after.resize(array->bytes.size() / 8);
        std::memcpy(after.data(), array->bytes.data(), array->bytes.size());
    }
    if (std::set<jlong>(after.begin(), after.end()) != want || after.size() != want.size()) {
        return about + std::to_string(after.size()) + " compat changes are off, not " + std::to_string(want.size());
    }
    if (J().pending != nullptr || J().live['G'] != globals) {
        return about + "left an exception or a reference";
    }
    return J().misuse;
}

// ---- the rule for writable dex files -----------------------------------------

struct Compat {
    bool in_place = false;
    std::set<jlong> on;
    std::set<jlong> off;
} g_compat;

void AddCompat() {
    Java& java = J();
    Class* const type = java.AddClass("android/compat/Compatibility", true);
    Class* const config = java.AddClass("android/compat/Compatibility$ChangeConfig", true);
    Class* const set = java.AddClass("java/util/HashSet", true);
    Class* const number = java.AddClass("java/lang/Long", true);
    java.AddMethod(set, "<init>", "()V", false)->run = [](Object*, const jvalue*) { return jvalue{}; };
    java.AddMethod(set, "add", "(Ljava/lang/Object;)Z", false)->run = [](Object* self, const jvalue* arguments) {
        self->items.push_back(J().Get(arguments[0].l, "HashSet.add"));
        jvalue value{};
        value.z = JNI_TRUE;
        return value;
    };
    java.AddMethod(number, "valueOf", "(J)Ljava/lang/Long;", true)->run = [](Object*, const jvalue* arguments) {
        Object* const boxed = J().New("java/lang/Long");
        boxed->capacity = arguments[0].j;
        return Answer(boxed);
    };
    java.AddMethod(config, "<init>", "(Ljava/util/Set;Ljava/util/Set;)V", false)->run =
        [](Object* self, const jvalue* arguments) {
            self->items = {J().Get(arguments[0].l, "ChangeConfig"), J().Get(arguments[1].l, "ChangeConfig")};
            return jvalue{};
        };
    const auto hidden = [&](const char* name, const char* signature, auto run) {
        Method* const method = java.AddMethod(type, name, signature, true);
        method->hidden = true;
        method->run = run;
    };
    hidden("setOverrides", "(Landroid/compat/Compatibility$ChangeConfig;)V", [](Object*, const jvalue* arguments) {
        if (g_compat.in_place) {
            J().Throw("java/lang/IllegalStateException", "setOverrides has already been called!");
            return jvalue{};
        }
        const Object* const given = J().Get(arguments[0].l, "setOverrides");
        g_compat.in_place = true;
        for (const Object* const id : given->items[0]->items) {
            g_compat.on.insert(id->capacity);
        }
        for (const Object* const id : given->items[1]->items) {
            g_compat.off.insert(id->capacity);
        }
        return jvalue{};
    });
    hidden("clearOverrides", "()V", [](Object*, const jvalue*) {
        g_compat = Compat{};
        return jvalue{};
    });
    g_functions.CallVoidMethodV = [](JNIEnv*, jobject self, jmethodID id, va_list list) {
        Run('V', 0, self, id, ReadList(id, list).data());
    };
    g_functions.CallStaticVoidMethodV = [](JNIEnv*, jclass given, jmethodID id, va_list list) {
        Run('V', 2, given, id, ReadList(id, list).data());
    };
    g_functions.NewObjectV = [](JNIEnv*, jclass given, jmethodID id, va_list list) -> jobject {
        J().Entering("NewObject");
        Object* const made = J().New(J().Get(given, "NewObject")->names->name);
        reinterpret_cast<Method*>(id)->run(made, ReadList(id, list).data());
        return J().Refer(made);
    };
}

// Android 14 refuses a writable dex file to an application that targets 34 or
// later. The answer follows the archive's target, any number of times, and no
// other change is touched.
std::string ReadOnlyRuleFollows(prop::Random& random) {
    constexpr jlong kReadOnlyDex = 218865702;
    static bool ours = false;
    for (std::uint32_t i = 1 + random.Below(6); i != 0; --i) {
        const bool enforced = random.Chance(50);
        const bool foreign = !ours && !enforced && random.Chance(20);
        if (foreign) {
            g_compat.in_place = true;  // somebody else's
        }
        const bool said = Java_dev_armbat_GuestNatives_setReadOnlyDexEnforced(&g_env, nullptr, enforced) == JNI_TRUE;
        if (said == foreign) {
            return foreign ? "said it set what it could not" : "could not set the rule";
        }
        const bool holds = g_compat.off.count(kReadOnlyDex) == 0;
        if (!foreign && holds != enforced) {
            return std::string("a writable dex file is ") + (holds ? "refused" : "taken") + " and must be the other";
        }
        if (g_compat.off.size() + g_compat.on.size() > 1) {
            return "changed other rules";
        }
        ours = foreign ? ours : !enforced;
        if (foreign) {
            g_compat = Compat{};
        }
        if (J().pending != nullptr) {
            return "left an exception";
        }
    }
    return J().misuse;
}

// ---- fields the platform hides -----------------------------------------------

void AddReflection() {
    J().AddMethod(J().ClassOf("java/lang/Class"), "getDeclaredField", "(Ljava/lang/String;)Ljava/lang/reflect/Field;",
                  false)->run = [](Object* self, const jvalue* arguments) {
        const std::string name = J().Get(arguments[0].l, "getDeclaredField")->text;
        for (const Field& field : self->names->fields) {
            if (field.name == name && (!field.hidden || OnTrustedThread())) {
                Object* const reflected = J().New("java/lang/reflect/Field");
                reflected->text = self->names->name + "." + name;
                return Answer(reflected);
            }
        }
        J().Throw("java/lang/NoSuchFieldException", name);
        return jvalue{};
    };
}

// The archive's code finds a hidden platform field (LayoutInflater's
// mConstructorArgs), a missing one answers null with nothing pending, and the
// fields the platform sets on an activity get their values.
std::string FindsHiddenFields(prop::Random& random) {
    Java& java = J();
    static int made = 0;
    Class* const type = java.AddClass("p/Platform" + std::to_string(++made), true);
    const auto add = [&](const std::string& name, const std::string& signature) {
        Field field;
        field.name = name;
        field.signature = signature;
        field.hidden = random.Chance(70);
        type->fields.push_back(field);
        return &type->fields.back();
    };
    const std::uint32_t count = random.Below(4);
    for (std::uint32_t i = 0; i < count; ++i) {
        add("field" + std::to_string(i), "I");
    }
    const bool settable = random.Chance(80);
    const bool parent = random.Chance(50);
    const Field* const target = settable ? add(parent ? "mParent" : "mUiThread",
                                               parent ? "Landroid/app/Activity;" : "Ljava/lang/Thread;")
                                         : nullptr;
    const int globals = java.live['G'];
    const std::string wanted = "field" + std::to_string(random.Below(4));
    const bool exists = wanted < "field" + std::to_string(count);
    const jobject found = Java_dev_armbat_GuestNatives_trustedDeclaredField(
        &g_env, nullptr, static_cast<jclass>(java.Refer(type->object, 'F')),
        static_cast<jstring>(java.Refer(java.NewString(wanted), 'F')));
    const Object* const field = java.Get(found, "the application");
    if ((field != nullptr) != exists || (exists && field->text != type->name + "." + wanted)) {
        return wanted + " of " + std::to_string(count) + (exists ? " was not found" : " was found");
    }
    if (found != nullptr) {
        java.Drop(found, "L", "the application");
    }
    const jobject activity = java.Refer(java.New(type->name), 'F');
    Object* const value = java.New("p/Value");
    const jobject given = java.Refer(value, 'F');
    const jboolean written = parent ? Java_dev_armbat_GuestNatives_setActivityParent(&g_env, nullptr, activity, given)
                                    : Java_dev_armbat_GuestNatives_setActivityUiThread(&g_env, nullptr, activity, given);
    if ((written == JNI_TRUE) != settable || (settable && target->object != value)) {
        return std::string(parent ? "mParent" : "mUiThread") + (settable ? " was not set" : " was set and is not there");
    }
    if (java.pending != nullptr || java.live['G'] != globals) {
        return "left an exception or a reference";
    }
    return java.misuse;
}

// ---- an activity's own steps -------------------------------------------------

void AddActivity() {
    Java& java = J();
    Class* const type = java.AddClass("android/app/Activity", true);
    const auto step = [&](const std::string& name, const std::string& signature) {
        java.AddMethod(type, name, signature, false)->hidden = true;
    };
    step("dispatchActivityResult", "(Ljava/lang/String;IILandroid/content/Intent;Ljava/lang/String;)V");
    for (const char* const when : {"Pre", "Post"}) {
        for (const char* const what : {"Created", "SaveInstanceState"}) {
            step(std::string("dispatchActivity") + when + what, "(Landroid/os/Bundle;)V");
        }
        for (const char* const what : {"Started", "Resumed", "Paused", "Stopped", "Destroyed"}) {
            step(std::string("dispatchActivity") + when + what, "()V");
        }
    }
    g_functions.CallNonvirtualVoidMethodV = [](JNIEnv*, jobject self, jclass, jmethodID id, va_list list) {
        Run('V', 1, self, id, ReadList(id, list).data());
    };
}

// The platform hides the steps that hand an activity a result and tell its
// observers about its life. Each runs once, on the activity, with what it was
// given; one the platform does not have answers false.
std::string RunsActivitySteps(prop::Random& random) {
    Java& java = J();
    const auto maybe = [&](const char* type) -> jobject {
        return random.Chance(20) ? nullptr : java.Refer(java.New(type), 'F');
    };
    const auto object = [&](jobject reference) { return java.Get(reference, "a step"); };
    const jobject activity = java.Refer(java.New("a/Main"), 'F');
    java.last = Call{};
    bool runs = true;
    jboolean said = JNI_FALSE;
    std::string name = "dispatchActivityResult";
    bool same = true;
    const jobject state = maybe("android/os/Bundle");
    if (random.Chance(40)) {
        const auto who = static_cast<jstring>(maybe("java/lang/String"));
        const auto reason = static_cast<jstring>(maybe("java/lang/String"));
        const auto request = static_cast<jint>(random.Word());
        const auto result = static_cast<jint>(random.Word());
        said = Java_dev_armbat_GuestNatives_dispatchActivityResult(&g_env, nullptr, activity, who, request, result,
                                                                   state, reason);
        const std::vector<jvalue>& got = java.last.arguments;
        same = got.size() == 5 && object(got[0].l) == object(who) && got[1].i == request && got[2].i == result &&
               object(got[3].l) == object(state) && object(got[4].l) == object(reason);
    } else {
        static const char* const kSteps[] = {"Created", "SaveInstanceState", "Started", "Resumed",
                                             "Paused",  "Stopped",           "Destroyed", "Bound"};
        const std::uint32_t which = random.Below(8);
        name = std::string("dispatchActivity") + (random.Chance(50) ? "Pre" : "Post") + kSteps[which];
        runs = which != 7;
        said = Java_dev_armbat_GuestNatives_activityCallbacks(
            &g_env, nullptr, activity, static_cast<jstring>(java.Refer(java.NewString(name), 'F')), state);
        const std::vector<jvalue>& got = java.last.arguments;
        same = got.size() == (which < 2 ? 1u : 0u) && (which >= 2 || object(got[0].l) == object(state));
    }
    if ((said == JNI_TRUE) != runs || java.last.count != (runs ? 1 : 0)) {
        return name + " ran " + std::to_string(java.last.count) + " times";
    }
    if (runs && (java.last.method->name != name || java.last.self != object(activity) || !same)) {
        return name + " ran as " + java.last.method->name + " or with other arguments";
    }
    if (java.pending != nullptr) {
        return name + " left an exception";
    }
    return java.misuse;
}

// ---- input -------------------------------------------------------------------

armbat::InputEvent g_event;

void AddEvents() {
    Java& java = J();
    const auto add = [&](const char* type, const char* name, const char* signature, auto read) {
        java.AddMethod(java.ClassOf(type), name, signature, false)->run = [read](Object*, const jvalue* arguments) {
            jvalue value{};
            const auto result = read(arguments);
            std::memcpy(&value, &result, sizeof result);
            return value;
        };
    };
    static const char* const kMotion = "android/view/MotionEvent";
    static const char* const kKey = "android/view/KeyEvent";
    for (const char* const type : {kMotion, kKey}) {
        add(type, "getAction", "()I", [](const jvalue*) { return g_event.action; });
        add(type, "getSource", "()I", [](const jvalue*) { return g_event.source; });
        add(type, "getDeviceId", "()I", [](const jvalue*) { return g_event.device_id; });
        add(type, "getMetaState", "()I", [](const jvalue*) { return g_event.meta_state; });
        add(type, "getFlags", "()I", [](const jvalue*) { return g_event.flags; });
        add(type, "getDownTime", "()J", [](const jvalue*) { return g_event.down_time; });
        add(type, "getEventTime", "()J", [](const jvalue*) { return g_event.event_time; });
    }
    add(kKey, "getKeyCode", "()I", [](const jvalue*) { return g_event.key_code; });
    add(kKey, "getRepeatCount", "()I", [](const jvalue*) { return g_event.repeat_count; });
    add(kKey, "getScanCode", "()I", [](const jvalue*) { return g_event.scan_code; });
    add(kMotion, "getButtonState", "()I", [](const jvalue*) { return g_event.button_state; });
    add(kMotion, "getEdgeFlags", "()I", [](const jvalue*) { return g_event.edge_flags; });
    add(kMotion, "getPointerCount", "()I", [](const jvalue*) { return static_cast<jint>(g_event.pointers.size()); });
    const auto pointer = [&](const char* name, const char* signature, auto member) {
        add(kMotion, name, signature,
            [member](const jvalue* arguments) { return g_event.pointers.at(static_cast<std::size_t>(arguments[0].i)).*member; });
    };
    pointer("getPointerId", "(I)I", &armbat::InputPointer::id);
    pointer("getX", "(I)F", &armbat::InputPointer::x);
    pointer("getY", "(I)F", &armbat::InputPointer::y);
    pointer("getRawX", "(I)F", &armbat::InputPointer::raw_x);
    pointer("getRawY", "(I)F", &armbat::InputPointer::raw_y);
    pointer("getPressure", "(I)F", &armbat::InputPointer::pressure);
    pointer("getSize", "(I)F", &armbat::InputPointer::size);
    pointer("getToolType", "(I)I", &armbat::InputPointer::tool_type);
    add(kMotion, "getAxisValue", "(I)F", [](const jvalue* arguments) { return g_event.axes.at(static_cast<std::size_t>(arguments[0].i)); });
}

std::string Difference(const armbat::InputEvent& got, const armbat::InputEvent& want) {
    const std::vector<std::pair<const char*, bool>> same = {
        {"type", got.type == want.type},
        {"source", got.source == want.source},
        {"device", got.device_id == want.device_id},
        {"action", got.action == want.action},
        {"meta state", got.meta_state == want.meta_state},
        {"button state", got.button_state == want.button_state},
        {"flags", got.flags == want.flags},
        {"edge flags", got.edge_flags == want.edge_flags},
        {"key code", got.key_code == want.key_code},
        {"repeat count", got.repeat_count == want.repeat_count},
        {"scan code", got.scan_code == want.scan_code},
        {"down time", got.down_time == want.down_time},
        {"event time", got.event_time == want.event_time},
        {"position of a stick", got.axes == want.axes},
        {"number of fingers", got.pointers.size() == want.pointers.size()}};
    for (const auto& [name, equal] : same) {
        if (!equal) {
            return std::string("another ") + name;
        }
    }
    for (std::size_t i = 0; i < got.pointers.size(); ++i) {
        const armbat::InputPointer& a = got.pointers[i];
        const armbat::InputPointer& b = want.pointers[i];
        if (a.id != b.id || a.x != b.x || a.y != b.y || a.pressure != b.pressure || a.size != b.size ||
            a.tool_type != b.tool_type) {
            return "finger " + std::to_string(i) + " differs";
        }
        if (a.raw_x != b.raw_x || a.raw_y != b.raw_y) {
            return "finger " + std::to_string(i) + " is somewhere else on the screen";
        }
    }
    return "";
}

// A guest that took its window's input queue reads every touch and key from it,
// with each number the platform gave, and its Java side is not offered it too.
// The raw position is the one in the guest's window: the phone's own screen is
// larger than the one the guest sees. A gamepad's stick goes there too, and also
// to the Java side while the guest leaves sticks alone: it answered the last so.
std::string QueuesInput(prop::Random& random) {
    static bool refused = false;
    static armbat::GuestInputQueue& queue = armbat::GuestInputQueue::Instance();
    const bool key = random.Chance(40);
    const auto any = [&] { return static_cast<std::int32_t>(random.Word()); };
    armbat::InputEvent event;
    event.type = key ? 1 : 2;
    event.action = random.Chance(80) ? static_cast<std::int32_t>(random.Below(7)) : any();
    event.source = any();
    event.device_id = any();
    event.meta_state = any();
    event.flags = any();
    event.down_time = static_cast<std::int64_t>(random.Next());
    event.event_time = static_cast<std::int64_t>(random.Next());
    if (key) {
        event.key_code = random.Chance(50) ? 4 : any();  // AKEYCODE_BACK
        event.repeat_count = any();
        event.scan_code = any();
    } else {
        event.button_state = any();
        event.edge_flags = any();
        for (std::uint32_t i = 1 + random.Below(10); i != 0; --i) {
            armbat::InputPointer finger;
            finger.id = static_cast<std::int32_t>(random.Below(32));
            finger.x = static_cast<float>(random.Below(20000)) / 8 - 100;
            finger.y = static_cast<float>(random.Below(20000)) / 8 - 100;
            finger.raw_x = finger.x * 1.5f + 37;
            finger.raw_y = finger.y * 1.5f + 11;
            finger.pressure = static_cast<float>(random.Below(1000)) / 1000;
            finger.size = static_cast<float>(random.Below(1000)) / 1000;
            finger.tool_type = static_cast<std::int32_t>(random.Below(5));
            event.pointers.push_back(finger);
        }
    }
    const bool stick = !key && (event.source & 0x10) != 0;
    for (int axis = 0; stick && axis < 48; ++axis) {
        event.axes.push_back(static_cast<float>(random.Below(2001)) / 1000 - 1);
    }
    const bool taken = random.Chance(80);
    const bool live = random.Chance(90);
    const int fd = taken ? queue.Attach() : -1;
    g_input_live = live;
    g_event = event;
    const jobject given = J().Refer(J().New(key ? "android/view/KeyEvent" : "android/view/MotionEvent"), 'F');
    const bool ours = (key ? Java_dev_armbat_GuestNatives_key(&g_env, nullptr, given)
                           : Java_dev_armbat_GuestNatives_touch(&g_env, nullptr, given)) == JNI_TRUE;
    armbat::InputEvent got;
    const bool read = queue.Pop(&got);
    if (read && ours != !(stick && refused)) {
        return ours ? "the Java side misses a stick the guest leaves alone" : "the Java side gets what the guest takes";
    }
    const bool queued = read || ours;
    if (read && stick) {
        refused = random.Chance(50);
        queue.SetAnswerHandler(&KeyAnswered);
        queue.Answer(got.ticket, !refused);
    }
    if (taken) {
        queue.Detach(fd);
    }
    const std::string about = key ? "a key: " : "a touch: ";
    if (queued != (taken && live) || read != queued) {
        return about + (read ? "was queued" : "was not queued") + (taken && live ? "" : " for a guest without the queue");
    }
    if (read) {
        for (armbat::InputPointer& finger : event.pointers) {
            finger.raw_x = finger.x;
            finger.raw_y = finger.y;
        }
        if (const std::string wrong = Difference(got, event); !wrong.empty()) {
            return about + wrong;
        }
    }
    return J().misuse;
}

}  // namespace

int main() {
    Java::Instance() = new Java;
    BuildTable();
    AddFramework();
    g_invoke.AttachCurrentThreadAsDaemon = g_invoke.AttachCurrentThread;
    AddRuntime();
    AddCompat();
    AddReflection();
    AddActivity();
    AddEvents();
    Check("the VM takes the archive's target SDK", 1500, TakesArchiveTarget);
    Check("the rule for writable dex files follows the archive", 400, ReadOnlyRuleFollows);
    Check("a hidden platform field is found and set", 600, FindsHiddenFields);
    Check("a hidden step of an activity runs as it was asked", 800, RunsActivitySteps);
    Check("an input event reaches the queue as it was", 2000, QueuesInput);
    return prop::Finish();
}

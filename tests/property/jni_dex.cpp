// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The native methods of a class read from dex bytes
// (runtime/src/loader/dex_methods.cpp): in a made dex they are the ones put
// into it, and a cut dex only ever answers fewer of them.
#include "jni_dex.h"
#include "property.h"

#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "armbat/dex_methods.h"

namespace {

using namespace dex;

const std::vector<std::string> kNames = {"open", "close", "nativeInit", "<init>", "a", "h\xc3\xa9", "open0"};

std::vector<Method> MakeMethods(prop::Random& random) {
    static const std::vector<std::string> types = {
        "I", "J", "F", "D", "Z", "B", "C", "S", "[I", "[[Ljava/lang/String;", "Ljava/lang/String;",
        "Ljava/awt/Component;", "Lcom/sun/jna/Pointer;"};
    std::vector<Method> methods(random.Below(5));
    for (Method& method : methods) {
        method.name = random.Pick(kNames);
        method.parameters.resize(random.Below(5));
        for (std::string& parameter : method.parameters) {
            parameter = random.Pick(types);
        }
        method.result = random.Chance(40) ? "V" : random.Pick(types);
        method.native = random.Chance(60);
    }
    return methods;
}

std::vector<Class> MakeClasses(prop::Random& random) {
    static const std::vector<std::string> descriptors = {"Lcom/sun/jna/Native;", "La/b;", "La/b$c;", "La/bc;",
                                                         "Lg\xc3\xa9/X;"};
    std::vector<Class> classes;
    for (const std::string& descriptor : descriptors) {
        if (random.Chance(60)) {
            Class made;
            made.descriptor = descriptor;
            made.has_data = random.Chance(90);
            made.static_fields = random.Below(random.Chance(5) ? 200 : 3);
            made.instance_fields = random.Below(3);
            made.direct = MakeMethods(random);
            made.virtuals = MakeMethods(random);
            classes.push_back(made);
        }
    }
    return classes;
}

std::vector<std::string> Natives(const std::vector<Class>& classes, const std::string& descriptor,
                                 const std::string& name) {
    std::vector<std::string> signatures;
    for (const Class& made : classes) {
        if (made.descriptor != descriptor || !made.has_data) {
            continue;
        }
        for (const std::vector<Method>* const list : {&made.direct, &made.virtuals}) {
            for (const Method& method : *list) {
                if (method.native && method.name == name) {
                    signatures.push_back(method.Signature());
                }
            }
        }
    }
    return signatures;
}

std::string Join(const std::vector<std::string>& texts) {
    std::string all;
    for (const std::string& text : texts) {
        all += (all.empty() ? "" : " ") + text;
    }
    return "'" + all + "'";
}

std::string FindsNatives(prop::Random& random) {
    const std::vector<Class> classes = MakeClasses(random);
    Bytes dex = Assemble(random, classes);
    for (const char* const descriptor : {"Lcom/sun/jna/Native;", "La/b;", "La/bc;", "Lg\xc3\xa9/X;", "Lnone;"}) {
        for (const std::string& name : kNames) {
            const std::vector<std::string> want = Natives(classes, descriptor, name);
            const std::vector<std::string> got = armbat::DexNativeSignatures(dex, descriptor, name);
            if (got != want) {
                return std::string(descriptor) + " " + name + " has " + Join(want) + ", read " + Join(got);
            }
        }
    }
    return "";
}

// The part of a cut dex that is there still says the same, so nothing new can
// come out of it. A changed word may say anything, but not crash.
std::string CutAnswersLess(prop::Random& random) {
    const std::vector<Class> classes = MakeClasses(random);
    Bytes dex = Assemble(random, classes);
    const bool cut = random.Chance(60);
    if (cut) {
        dex.resize(random.Below(static_cast<std::uint32_t>(dex.size())));
        dex.shrink_to_fit();
    } else {
        for (std::uint32_t i = 1 + random.Below(2); i != 0; --i) {
            const std::uint32_t at = random.Below(static_cast<std::uint32_t>(dex.size() / 4));
            Put32(dex, at * 4, random.Word());
        }
    }
    for (const char* const descriptor : {"Lcom/sun/jna/Native;", "La/b;"}) {
        for (const std::string& name : kNames) {
            const std::vector<std::string> whole = Natives(classes, descriptor, name);
            const std::vector<std::string> got = armbat::DexNativeSignatures(dex, descriptor, name);
            if (cut && got.size() > whole.size()) {
                return "cut to " + std::to_string(dex.size()) + " bytes, " + descriptor + " " + name + " has " +
                       Join(got) + " of " + Join(whole);
            }
            for (const std::string& signature : got) {
                if (cut && std::find(whole.begin(), whole.end(), signature) == whole.end()) {
                    return "cut to " + std::to_string(dex.size()) + " bytes, " + descriptor + " " + name + " has " +
                           signature + ", not one of " + Join(whole);
                }
            }
        }
    }
    return "";
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::signal(SIGSEGV, [](int) {
        static const char text[] = "FAIL a cut dex answers no more than the whole one: read outside the file\n";
        (void)!::write(1, text, sizeof text - 1);
        std::_Exit(1);
    });
    prop::Check("the native methods of a class are the ones its dex declares", 1500, FindsNatives);
    prop::Check("a cut dex answers no more than the whole one", 3000, CutAnswersLess);
    return prop::Finish();
}

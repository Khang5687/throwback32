// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A library's constructor may call Java, long before the library's JNI_OnLoad: on
// a phone the Java VM is up before any library is.
//
// The launch and the load are the application's own entries (GuestNatives), over
// the small model of Java in jni_java.h; the library is
// tests/hard/constructor_java.c.
#include "../../runtime/src/jni/armbat_container.cpp"

#include "armbat/hle.h"
#include "jni_java.h"
#include "property.h"

using namespace fakejava;

// The phone's own parts, which a host library does not have.
namespace armbat {
void SetWindowFlagsMethod(void*, void*, void*) {}
std::uint32_t GuestWindowSurfaceCount() { return 0; }
}  // namespace armbat

namespace {

std::string g_folder;
std::string g_archive_path;

std::string ConstructorCallsJava(prop::Random&) {
    // The host build leaves libnativehelper out (runtime/src/hle/guest_newer_api.cpp).
    g_container = std::make_unique<armbat::GuestContainer>();
    std::string error;
    if (!g_container->Start(&error)) {
        return "start: " + error;
    }
    g_container->Imports().Add("JNI_GetCreatedJavaVMs", [](armbat::HleCall& call) {
        const std::uint32_t vm = g_container->Jni().GuestVm();
        const std::uint32_t count = 1;
        call.CopyOut(call.Arg(0), &vm, sizeof vm);
        call.CopyOut(call.Arg(2), &count, sizeof count);
        call.Return(JNI_OK);
    });
    const auto text = [](const std::string& value) {
        return static_cast<jstring>(J().Refer(J().NewString(value)));
    };
    Java_dev_armbat_GuestNatives_loadArchive(&g_env, nullptr, text(g_archive_path), nullptr, text(g_folder), 30,
                                             text(g_folder + "/data"), text(g_folder + "/obb"), text("com.example.game"),
                                             text(g_folder + "/shared"));
    if (!g_container->LibrariesLoaded()) {
        return "no libraries: " + g_last_report;
    }
    Java_dev_armbat_GuestNatives_registerNatives(&g_env, nullptr, nullptr);
    if (Java_dev_armbat_GuestNatives_libraryLoaded(&g_env, nullptr, text("tb32_constructor"), nullptr) !=
        JNI_VERSION_1_6) {
        return "the library did not load";
    }
    const std::uint32_t steps = g_container->FindExport("steps");
    std::uint32_t low = 0;
    std::uint32_t high = 0;
    if (steps == 0 || !g_container->RunOnGuestThread(steps, {}, &low, &high)) {
        return "steps() did not run";
    }
    return low == 15 ? "" : "the constructor got as far as " + std::to_string(low) + " of 15";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: tb32-prop-constructor_java <folder> <build>/bench\n");
        return 2;
    }
    g_folder = argv[1];
    g_archive_path = std::string(argv[2]) + "/tb32-constructor-java.apk";
    Java::Instance() = new Java;
    BuildTable();
    AddFramework();
    g_invoke.AttachCurrentThreadAsDaemon = g_invoke.AttachCurrentThread;
    prop::Check("a library's constructor calls Java", 1, ConstructorCallsJava);
    const int answer = prop::Finish();
    std::fflush(stdout);
    std::_Exit(answer);  // guest threads still run
}

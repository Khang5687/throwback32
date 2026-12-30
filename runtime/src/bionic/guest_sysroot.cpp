// Modified for Throwback32: serves the fast-call shims, the system-property library, the newer-libc library (libthrowback32_compat.so), the AAudio shim and the libGLESv3, libmediandk and libcamera2ndk shims; serves the libvulkan shim only while the Vulkan bridge is on.
// Also: serves the libnativewindow shim and ICU (libicuuc.so, libicui18n.so, built from third_party/icu).
// Also: serves c.so (runtime/guest/newer.c), a dependency of the guest's libc.so, and the libOpenMAXAL, libamidi, libbinder_ndk, libneuralnetworks, libnativehelper, libsync and libicu shims.
// Also: the processes of one app write the files one after another (SysrootLock).
// Also: serves the Roboto files of Android 7 (third_party/roboto) and a font list that names them.
#include "armbat/guest_sysroot.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <android/log.h>

#include "armbat/hle.h"
#include "armbat/log.h"

#include "font_robotobold.h"
#include "font_robotocondensedbold.h"
#include "font_robotoitalic.h"
#include "font_robotoregular.h"
#include "guest_boot.h"
#include "guest_compat.h"
#include "guest_fastmath.h"
#include "guest_fastmem.h"
#include "guest_ibstagefright.h"
#include "guest_ibui.h"
#include "guest_ibutils.h"
#include "guest_net.h"
#include "guest_newer.h"
#include "guest_props.h"
#include "shim_libaaudio.h"
#include "shim_libamidi.h"
#include "shim_libandroid.h"
#include "shim_libbinder_ndk.h"
#include "shim_libcamera2ndk.h"
#include "shim_libegl.h"
#include "shim_libglesv1.h"
#include "shim_libglesv2.h"
#include "shim_libglesv3.h"
#include "shim_libicu.h"
#include "shim_libjnigraphics.h"
#include "shim_liblog.h"
#include "shim_libmediandk.h"
#include "shim_libnativehelper.h"
#include "shim_libnativewindow.h"
#include "shim_libneuralnetworks.h"
#include "shim_libopenmaxal.h"
#include "shim_libopensles.h"
#include "shim_libsync.h"
#include "shim_libvulkan.h"
#include "sysroot_libc.h"
#include "sysroot_libdl.h"
#include "sysroot_libm.h"
#include "sysroot_linker.h"
#include "sysroot_libstdcpp.h"
#include "sysroot_libz.h"
#include "sysroot_libicuuc.h"
#include "sysroot_libicui18n.h"

namespace armbat {
namespace {

struct Image {
    const char* relative_path;  // inside the sysroot directory
    const char* guest_path;     // the path the guest uses
    const unsigned char* data;
    std::uint32_t size;
};

// Order matters only for diagnostics; the linker opens its dependencies itself.
// The last entries are not AOSP binaries: they are the platform shims the build
// generates from the NDK's API-24 stubs, exporting the Android API as traps into
// the HLE registry (see tools/gen_platform_shims.py).
const Image kImages[] = {
    {"armbat_boot", "/system/bin/armbat_boot", guest_boot::kBootImage, guest_boot::kBootSize},
    {"linker", "/system/bin/linker", sysroot_linker::kLinkerImage, sysroot_linker::kLinkerSize},
    {"libc.so", "/system/lib/libc.so", sysroot_libc::kLibcImage, sysroot_libc::kLibcSize},
    {"libm.so", "/system/lib/libm.so", sysroot_libm::kLibmImage, sysroot_libm::kLibmSize},
    {"libdl.so", "/system/lib/libdl.so", sysroot_libdl::kLibdlImage, sysroot_libdl::kLibdlSize},
    {"libstdc++.so", "/system/lib/libstdc++.so", sysroot_libstdcpp::kLibstdcppImage,
     sysroot_libstdcpp::kLibstdcppSize},
    {"libz.so", "/system/lib/libz.so", sysroot_libz::kLibzImage, sysroot_libz::kLibzSize},
    // ICU 76 from upstream source (third_party/icu): an app that opens
    // /system/lib/libicuuc.so itself (Viber's libsqliteX.so) finds it, as on a
    // phone with a 32-bit userland. Its data is the host's /apex/com.android.i18n
    // file (ICU_DATA in the guest's environment).
    {"libicuuc.so", "/system/lib/libicuuc.so", sysroot_libicuuc::kLibicuucImage,
     sysroot_libicuuc::kLibicuucSize},
    {"libicui18n.so", "/system/lib/libicui18n.so", sysroot_libicui18n::kLibicui18nImage,
     sysroot_libicui18n::kLibicui18nSize},
    {"libEGL.so", "/system/lib/libEGL.so", shims::kEglImage, shims::kEglSize},
    {"libGLESv1_CM.so", "/system/lib/libGLESv1_CM.so", shims::kGlesv1Image, shims::kGlesv1Size},
    {"libGLESv2.so", "/system/lib/libGLESv2.so", shims::kGlesv2Image, shims::kGlesv2Size},
    {"libGLESv3.so", "/system/lib/libGLESv3.so", shims::kGlesv3Image, shims::kGlesv3Size},
    {"libandroid.so", "/system/lib/libandroid.so", shims::kAndroidImage, shims::kAndroidSize},
    {"libjnigraphics.so", "/system/lib/libjnigraphics.so", shims::kJnigraphicsImage,
     shims::kJnigraphicsSize},
    {"liblog.so", "/system/lib/liblog.so", shims::kLogImage, shims::kLogSize},
    {"libmediandk.so", "/system/lib/libmediandk.so", shims::kMediandkImage,
     shims::kMediandkSize},
    {"libOpenSLES.so", "/system/lib/libOpenSLES.so", shims::kOpenslesImage, shims::kOpenslesSize},
    {"libaaudio.so", "/system/lib/libaaudio.so", shims::kAaudioImage, shims::kAaudioSize},
    {"libnativewindow.so", "/system/lib/libnativewindow.so", shims::kNativewindowImage,
     shims::kNativewindowSize},
    {"libcamera2ndk.so", "/system/lib/libcamera2ndk.so", shims::kCamera2ndkImage,
     shims::kCamera2ndkSize},
    // The Vulkan bridge's shim; HostPath hides it unless VulkanBridgeEnabled().
    {"libvulkan.so", "/system/lib/libvulkan.so", shims::kVulkanImage, shims::kVulkanSize},
    // Not part of the platform image: the container's answer to a name lookup,
    // mapped before the application so its getaddrinfo() is the one that wins.
    {"libarmbat_net.so", "/system/lib/libarmbat_net.so", guest_net::kNetImage,
     guest_net::kNetSize},
    // Throwback32 fast calls: memory/string entry points the host runs, and
    // sqrt as one VSQRT; mapped before the application unless
    // THROWBACK32_FASTCALLS turns them off.
    {"libthrowback32_mem.so", "/system/lib/libthrowback32_mem.so", guest_fastmem::kFastImage,
     guest_fastmem::kFastSize},
    {"libthrowback32_math.so", "/system/lib/libthrowback32_math.so",
     guest_fastmath::kFastImage, guest_fastmath::kFastSize},
    // Throwback32 system properties: the host's values (and
    // __system_property_read_callback) for the application's property calls.
    {"libthrowback32_props.so", "/system/lib/libthrowback32_props.so", guest_props::kPropsImage,
     guest_props::kPropsSize},
    // Throwback32 newer libc: the libc calls newer than the guest's Android 7
    // libc (getentropy, fdsan, nl_langinfo, SysV IPC...), as bionic does them.
    {"libthrowback32_compat.so", "/system/lib/libthrowback32_compat.so",
     guest_compat::kCompatImage, guest_compat::kCompatSize},
    // Throwback32: the calls newer than Android 7 that no library above has
    // (runtime/guest/newer.c). libc.so depends on it, so the linker loads it
    // with libc and searches it after the application's own libraries.
    {"c.so", "/system/lib/c.so", guest_newer::kNewerImage, guest_newer::kNewerSize},
    // Throwback32: platform libraries newer than API 24, and OpenMAX AL. The
    // _ib ones only refuse, so dlopen does not find them by their real name
    // (src/kernel/refused_imports.cpp).
    {"_ibOpenMAXAL.so", "/system/lib/_ibOpenMAXAL.so", shims::kOpenmaxalImage,
     shims::kOpenmaxalSize},
    {"_ibamidi.so", "/system/lib/_ibamidi.so", shims::kAmidiImage, shims::kAmidiSize},
    {"_ibbinder_ndk.so", "/system/lib/_ibbinder_ndk.so", shims::kBinderNdkImage,
     shims::kBinderNdkSize},
    {"_ibneuralnetworks.so", "/system/lib/_ibneuralnetworks.so", shims::kNeuralnetworksImage,
     shims::kNeuralnetworksSize},
    // Throwback32: what old Adobe AIR links of Android 4's private media
    // libraries (runtime/guest/oldmedia.cpp), under hidden names as well.
    {"_ibstagefright.so", "/system/lib/_ibstagefright.so", guest_oldmedia::kStagefrightImage,
     guest_oldmedia::kStagefrightSize},
    {"_ibutils.so", "/system/lib/_ibutils.so", guest_oldmedia::kUtilsImage,
     guest_oldmedia::kUtilsSize},
    {"_ibui.so", "/system/lib/_ibui.so", guest_oldmedia::kUiImage, guest_oldmedia::kUiSize},
    {"libnativehelper.so", "/system/lib/libnativehelper.so", shims::kNativehelperImage,
     shims::kNativehelperSize},
    {"libsync.so", "/system/lib/libsync.so", shims::kSyncImage, shims::kSyncSize},
    {"libicu.so", "/system/lib/libicu.so", shims::kIcuImage, shims::kIcuSize},
    // Throwback32: Android 7's Roboto (WithRoboto in guest_sysroot.h), under names
    // of their own: /system/fonts/Roboto-Regular.ttf stays the phone's file.
    {"RobotoStatic-Regular.ttf", "/system/fonts/RobotoStatic-Regular.ttf",
     font_robotoregular::kRobotoRegularImage, font_robotoregular::kRobotoRegularSize},
    {"RobotoStatic-Bold.ttf", "/system/fonts/RobotoStatic-Bold.ttf",
     font_robotobold::kRobotoBoldImage, font_robotobold::kRobotoBoldSize},
    {"RobotoStatic-Italic.ttf", "/system/fonts/RobotoStatic-Italic.ttf",
     font_robotoitalic::kRobotoItalicImage, font_robotoitalic::kRobotoItalicSize},
    {"RobotoStatic-CondensedBold.ttf", "/system/fonts/RobotoStatic-CondensedBold.ttf",
     font_robotocondensedbold::kRobotoCondensedBoldImage,
     font_robotocondensedbold::kRobotoCondensedBoldSize},
};

constexpr std::string_view kFontListPath = "/system/etc/fonts.xml";
constexpr const char* kFontListFile = "fonts.xml";  // in the sysroot directory
constexpr std::string_view kRobotoFamily = R"(    <family name="throwback32-roboto">
        <font weight="400" style="normal">RobotoStatic-Regular.ttf</font>
        <font weight="400" style="italic">RobotoStatic-Italic.ttf</font>
        <font weight="700" style="normal">RobotoStatic-Bold.ttf</font>
    </family>
    <family name="throwback32-roboto-condensed">
        <font weight="700" style="normal">RobotoStatic-CondensedBold.ttf</font>
    </family>
)";

bool FileSize(const std::string& path, std::uint32_t* size) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        return false;
    }
    *size = static_cast<std::uint32_t>(st.st_size);
    return true;
}

// One process at a time in the sysroot directory. An app may start several at
// once, each with a world of its own, and on the first launch each found the
// files missing: they wrote to one temporary name, one renamed it away and the
// other's rename failed, so that process had no guest world (Rolling Sky right
// after its install, three processes). The system lets go of the lock when its
// holder dies.
class SysrootLock {
public:
    explicit SysrootLock(const std::string& directory)
        : fd_(::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {
        while (fd_ >= 0 && ::flock(fd_, LOCK_EX) != 0 && errno == EINTR) {
        }
    }
    ~SysrootLock() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    SysrootLock(const SysrootLock&) = delete;
    SysrootLock& operator=(const SysrootLock&) = delete;

private:
    int fd_;
};

// The caller holds the SysrootLock.
bool WriteFile(const std::string& path, const void* data, std::uint32_t size, std::string* error) {
    // A partially written file from an interrupted run must never be treated as
    // the real library: write to a temporary name and rename over it.
    const std::string temporary = path + ".tmp";
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        *error = "cannot create " + temporary + ": " + std::strerror(errno);
        return false;
    }
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::uint32_t written = 0;
    while (written < size) {
        const ssize_t count = ::write(fd, bytes + written, size - written);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            *error = "cannot write " + temporary + ": " + std::strerror(errno);
            ::close(fd);
            ::unlink(temporary.c_str());
            return false;
        }
        written += static_cast<std::uint32_t>(count);
    }
    if (::close(fd) != 0) {
        *error = "cannot close " + temporary + ": " + std::strerror(errno);
        ::unlink(temporary.c_str());
        return false;
    }
    if (::rename(temporary.c_str(), path.c_str()) != 0) {
        *error = "cannot rename " + temporary + ": " + std::strerror(errno);
        ::unlink(temporary.c_str());
        return false;
    }
    return true;
}

}  // namespace

GuestSysroot::GuestSysroot(std::string directory, std::string phone_fonts)
    : directory_(std::move(directory)), phone_fonts_(std::move(phone_fonts)) {}

std::string GuestSysroot::DefaultDirectory(const std::string& code_cache_dir) {
    return code_cache_dir + "/sysroot";
}

bool GuestSysroot::Materialize(std::string* error) {
    if (ready_) {
        return true;
    }
    if (directory_.empty()) {
        *error = "no sysroot directory";
        return false;
    }
    if (::mkdir(directory_.c_str(), 0755) != 0 && errno != EEXIST) {
        *error = "cannot create " + directory_ + ": " + std::strerror(errno);
        return false;
    }

    const SysrootLock lock(directory_);
    for (const Image& image : kImages) {
        const std::string path = directory_ + "/" + image.relative_path;
        std::uint32_t existing = 0;
        if (FileSize(path, &existing) && existing == image.size) {
            continue;
        }
        if (!WriteFile(path, image.data, image.size, error)) {
            return false;
        }
    }

    ready_ = true;
    std::string disk;
    for (const Image& image : kImages) {
        std::uint32_t actual = 0;
        FileSize(directory_ + "/" + image.relative_path, &actual);
        disk += std::string(disk.empty() ? "" : ", ") + image.relative_path + "=" +
                std::to_string(actual);
    }
    ARMBAT_LOG_INFO("Armbat", "sysroot: %s (%s) disk: %s",
                        directory_.c_str(), Inventory().c_str(), disk.c_str());
    return true;
}

std::optional<std::string> GuestSysroot::HostPath(std::string_view guest_path) const {
    if (!ready_) {
        return std::nullopt;
    }
    if (guest_path == kFontListPath) {
        return FontList();
    }
    for (const Image& image : kImages) {
        if (image.guest_path == guest_path) {
            if (image.data == shims::kVulkanImage && !VulkanBridgeEnabled()) {
                return std::nullopt;
            }
            return directory_ + "/" + image.relative_path;
        }
    }
    // A path the sysroot does not carry: let the real filesystem answer, which
    // is what a missing library or file should look like anyway.
    return std::nullopt;
}

std::string GuestSysroot::WithRoboto(std::string phone_list) {
    const std::size_t end = phone_list.rfind("</familyset>");
    if (end != std::string::npos) {
        phone_list.insert(end, kRobotoFamily);
    }
    return phone_list;
}

std::optional<std::string> GuestSysroot::FontList() const {
    const std::string path = directory_ + "/" + kFontListFile;
    std::call_once(fonts_once_, [&] {
        std::ifstream file(phone_fonts_, std::ios::binary);
        if (!file) {
            return;  // the guest finds what the phone has: nothing
        }
        const std::string list = WithRoboto({std::istreambuf_iterator<char>(file), {}});
        const SysrootLock lock(directory_);
        std::string error;
        fonts_ready_ = WriteFile(path, list.data(), static_cast<std::uint32_t>(list.size()), &error);
        if (fonts_ready_) {
            ARMBAT_LOG_INFO("Armbat", "sysroot: the font list is asked for, with Android 7's Roboto");
        } else {
            ARMBAT_LOG_WARN("Armbat", "sysroot: the phone's own font list: %s", error.c_str());
        }
    });
    return fonts_ready_ ? std::optional(path) : std::nullopt;
}

std::string GuestSysroot::Inventory() const {
    std::string text;
    for (const Image& image : kImages) {
        if (!text.empty()) {
            text += ", ";
        }
        text += image.guest_path;
        text += "=";
        text += std::to_string(image.size);
    }
    return text;
}

}  // namespace armbat

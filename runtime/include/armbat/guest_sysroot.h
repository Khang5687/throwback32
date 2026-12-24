#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace armbat {

// The real ARMv7 Android userland the guest runs on: the bionic linker and the
// libc family from the pinned system image.
//
// The images are embedded in the runtime at build time, which keeps the APK
// self-contained and makes the guest's /system paths independent of the host's
// asset pipeline. They are written to a directory once and then opened by the
// guest through GuestKernel's path translation.
class GuestSysroot {
public:
    // `phone_fonts` is the phone's font list; a test names one of its own.
    explicit GuestSysroot(std::string directory, std::string phone_fonts = "/system/etc/fonts.xml");

    // The directory a container uses for a given host code-cache dir.
    static std::string DefaultDirectory(const std::string& code_cache_dir);

    // Writes every image that is missing or has the wrong size. Idempotent.
    bool Materialize(std::string* error);

    const std::string& Directory() const { return directory_; }

    // Maps /system/bin/linker, /system/lib/<name>, the Roboto files and the font
    // list to the host file. Returns nullopt for a path this sysroot does not
    // serve, so callers can fall back to the real filesystem.
    std::optional<std::string> HostPath(std::string_view guest_path) const;

    // The phone's font list with the Roboto files of the guest's own Android 7
    // added at its end, under a name nobody asks for; a text that is no font list
    // comes back as it is.
    //
    // Android 7 had one file per weight and wrote its name alone between <font>
    // and </font>. Since Android 12 one Roboto-Regular.ttf serves every weight and
    // each entry holds the axis values too, so a reader of the old form takes the
    // name with a line break behind it and finds no such file. The Apportable
    // games' libCoreGraphics.so (The Blockheads) then knows no plain font at all,
    // and its last resort, a bold Roboto that Android 7 always had, is null.
    static std::string WithRoboto(std::string phone_list);

    // For diagnostics: "linker 621708, libc.so 771876, ...".
    std::string Inventory() const;

private:
    std::optional<std::string> FontList() const;

    std::string directory_;
    std::string phone_fonts_;
    bool ready_ = false;
    // Written when the first guest asks: most never do.
    mutable std::once_flag fonts_once_;
    mutable bool fonts_ready_ = false;
};

}  // namespace armbat

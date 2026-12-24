// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The phone's font list as the guest reads it (GuestSysroot::WithRoboto). A
// reader from the days of Android 7 takes what stands between <font> and the
// next tag as a file name, asks for that file in /system/fonts, and names the
// font by what the file says. On any list, old or new, it must find a plain, a
// bold and an italic Roboto and the condensed bold one; and the phone's own
// entries stay as they are.
#include "property.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include <unistd.h>

#include "armbat/guest_sysroot.h"

namespace {

std::string g_dir;

struct ListShape {
    std::uint32_t families = 0;
    std::uint32_t form = 0;    // how the file name is written
    std::uint32_t odd = 0;     // what stands around the families
};

// One <font> entry in the forms AOSP has used. 0: Android 7. 1: Android 12 and
// later. 2: Android 16, the name on a line of its own.
std::string Font(const std::string& name, std::uint32_t form) {
    switch (form) {
    case 0:
        return "        <font weight=\"400\" style=\"normal\">" + name + "</font>\n";
    case 1:
        return "        <font weight=\"400\" style=\"normal\">" + name +
               "\n          <axis tag=\"ital\" stylevalue=\"0\" />\n"
               "          <axis tag=\"wght\" stylevalue=\"400\" />\n        </font>\n";
    default:
        return "        <font supportedAxes=\"wght,ital\">\n            " + name +
               "\n          <axis tag=\"wdth\" stylevalue=\"100\" />\n        </font>\n";
    }
}

std::string List(const ListShape& shape) {
    if (shape.odd == 1) {
        return {};
    }
    if (shape.odd == 2) {
        return "not a font list";
    }
    std::string text = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<familyset version=\"23\">\n";
    for (std::uint32_t i = 0; i < shape.families; ++i) {
        text += "    <family" + (i == 0 ? std::string(" name=\"sans-serif\"") : std::string()) + ">\n" +
                Font(i == 0 ? "Roboto-Regular.ttf" : "Noto" + std::to_string(i) + ".otf", shape.form) +
                "    </family>\n";
    }
    if (shape.odd == 3) {
        text += "    <!-- <familyset> </familyset> -->\n";
    }
    return text + "</familyset>\n";
}

std::uint32_t Big(const std::string& data, std::size_t at, int bytes) {
    std::uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) {
        value = value << 8 | static_cast<unsigned char>(data.at(at + i));
    }
    return value;
}

// The PostScript name (name table, id 6) of a font file; "" for no such file.
std::string PostScriptName(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(file), {}};
    if (data.size() < 12 || Big(data, 0, 4) != 0x00010000) {
        return {};
    }
    for (std::uint32_t i = 0; i < Big(data, 4, 2); ++i) {
        const std::size_t entry = 12 + 16 * i;
        if (data.compare(entry, 4, "name") != 0) {
            continue;
        }
        const std::size_t table = Big(data, entry + 8, 4);
        const std::size_t strings = table + Big(data, table + 4, 2);
        for (std::uint32_t k = 0; k < Big(data, table + 2, 2); ++k) {
            const std::size_t record = table + 6 + 12 * k;
            if (Big(data, record + 6, 2) != 6) {
                continue;
            }
            std::string name;
            for (std::uint32_t c = 0; c < Big(data, record + 8, 2); ++c) {
                if (const char ch = data.at(strings + Big(data, record + 10, 2) + c); ch != 0) {
                    name += ch;
                }
            }
            return name;
        }
    }
    return {};
}

// The old reader: every font whose file it finds, by the file's own name.
std::set<std::string> OldReader(const std::string& list, const armbat::GuestSysroot& sysroot) {
    std::set<std::string> found;
    for (std::size_t at = 0; (at = list.find("<font", at)) != std::string::npos;) {
        const std::size_t text = list.find('>', at) + 1;
        at = list.find('<', text);
        const std::string path = "/system/fonts/" + list.substr(text, at - text);
        if (const auto host = sysroot.HostPath(path)) {
            found.insert(PostScriptName(*host));
        }
    }
    return found;
}

std::string Broken(const ListShape& shape) {
    const std::string phone = List(shape);
    const std::string phone_file = g_dir + "/phone.xml";
    std::ofstream(phone_file, std::ios::binary) << phone;
    armbat::GuestSysroot sysroot(g_dir + "/sysroot", phone_file);
    std::string error;
    if (!sysroot.Materialize(&error)) {
        return error;
    }
    const auto served = sysroot.HostPath("/system/etc/fonts.xml");
    if (!served) {
        return "the font list is not served";
    }
    std::ifstream file(*served, std::ios::binary);
    std::string list{std::istreambuf_iterator<char>(file), {}};
    if (shape.odd == 1 || shape.odd == 2) {
        return list == phone ? "" : "a text that is no list was changed";
    }
    const std::set<std::string> found = OldReader(list, sysroot);
    for (const char* name : {"Roboto-Regular", "Roboto-Bold", "Roboto-Italic", "RobotoCondensed-Bold"}) {
        if (found.count(name) == 0) {
            return std::string("an old reader finds no ") + name;
        }
    }
    // Without what was added, inside the list and behind every entry of it, the
    // phone's own is left.
    const std::size_t added = list.find("    <family name=\"throwback32-roboto\">");
    const std::size_t last = list.rfind("</family>\n") + 10;
    if (added == std::string::npos || list.substr(last) != "</familyset>\n") {
        return "the added families are not the last ones in the list";
    }
    return list.erase(added, last - added) == phone ? "" : "the phone's own entries changed";
}

}  // namespace

int main() {
    char folder[] = "/tmp/tb32-fonts-XXXXXX";
    if (::mkdtemp(folder) == nullptr) {
        return 2;
    }
    g_dir = folder;
    prop::Check("an old reader finds Android 7's Roboto in any phone's list", 60, [](prop::Random& random) {
        ListShape shape;
        shape.families = random.Below(40);
        shape.form = random.Below(3);
        shape.odd = random.Chance(20) ? 1 + random.Below(3) : 0;
        const std::string broke = Broken(shape);
        return broke.empty() ? broke
                             : broke + " (" + std::to_string(shape.families) + " families, form " +
                                   std::to_string(shape.form) + ", odd " + std::to_string(shape.odd) + ")";
    });
    prop::Check("a phone without a font list keeps none", 1, [](prop::Random&) -> std::string {
        armbat::GuestSysroot sysroot(g_dir + "/sysroot", g_dir + "/missing.xml");
        std::string error;
        if (!sysroot.Materialize(&error)) {
            return error;
        }
        return sysroot.HostPath("/system/etc/fonts.xml") ? "a list was made up" : "";
    });
    std::filesystem::remove_all(g_dir);
    return prop::Finish();
}

// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-library-stamps <cache-directory>`
//
// GuestApk::ExtractNativeLibraries keeps the libraries an earlier start
// extracted. All games share one folder, and their libraries often share a
// name, so a kept file that is not the archive's would run the wrong code.
// This writes small archives and checks that a file is kept when nothing
// changed, and extracted again when the archive was replaced (also by one of
// the same size and modification time), when another archive used the folder in
// between, and when the extracted file was written to. The same for a library
// that GuestApk::PrepareNativeLibrary unpacked before the first start.
//
// One "STAMPS <name> PASS|FAIL detail" line per check, then "STAMPS DONE
// fails=N"; the exit status is 0 only when nothing failed.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <zlib.h>

#include "armbat/guest_apk.h"

namespace {

namespace fs = std::filesystem;

void Put16(std::string* out, std::uint32_t value) {
    out->push_back(static_cast<char>(value & 0xff));
    out->push_back(static_cast<char>((value >> 8) & 0xff));
}

void Put32(std::string* out, std::uint32_t value) {
    Put16(out, value & 0xffff);
    Put16(out, value >> 16);
}

std::string Deflate(const std::string& bytes) {
    z_stream stream{};
    deflateInit2(&stream, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::string out(deflateBound(&stream, bytes.size()), '\0');
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
    stream.avail_in = static_cast<uInt>(bytes.size());
    stream.next_out = reinterpret_cast<Bytef*>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return out;
}

// An archive with one library, lib/armeabi-v7a/<file>.
void WriteArchive(const fs::path& path, const std::string& library, bool deflated,
                  const std::string& file = "libmain.so") {
    const std::string name = "lib/armeabi-v7a/" + file;
    const std::string data = deflated ? Deflate(library) : library;
    const auto crc = static_cast<std::uint32_t>(
        crc32(0, reinterpret_cast<const Bytef*>(library.data()), static_cast<uInt>(library.size())));
    std::string common;  // the fields both headers share, from the flags on
    Put16(&common, 0);
    Put16(&common, deflated ? 8 : 0);
    Put32(&common, 0);
    Put32(&common, crc);
    Put32(&common, static_cast<std::uint32_t>(data.size()));
    Put32(&common, static_cast<std::uint32_t>(library.size()));
    Put16(&common, static_cast<std::uint32_t>(name.size()));
    Put16(&common, 0);

    std::string zip;
    Put32(&zip, 0x04034b50);
    Put16(&zip, 20);
    zip += common + name + data;
    const auto directory = static_cast<std::uint32_t>(zip.size());
    Put32(&zip, 0x02014b50);
    Put16(&zip, 20);
    Put16(&zip, 20);
    zip += common;
    Put16(&zip, 0);
    Put16(&zip, 0);
    Put16(&zip, 0);
    Put32(&zip, 0);
    Put32(&zip, 0);
    zip += name;
    const auto directory_size = static_cast<std::uint32_t>(zip.size()) - directory;
    Put32(&zip, 0x06054b50);
    Put16(&zip, 0);
    Put16(&zip, 0);
    Put16(&zip, 1);
    Put16(&zip, 1);
    Put32(&zip, directory_size);
    Put32(&zip, directory);
    Put16(&zip, 0);
    std::ofstream(path, std::ios::binary | std::ios::trunc) << zip;
}

std::string Contents(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct stat About(const fs::path& path) {
    struct stat about {};
    ::stat(path.c_str(), &about);
    return about;
}

// Gives `path` the times `about` had, as a copy that keeps times does.
void KeepTimes(const fs::path& path, const struct stat& about) {
    const struct timespec times[2] = {about.st_atim, about.st_mtim};
    ::utimensat(AT_FDCWD, path.c_str(), times, 0);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: tb32-library-stamps <cache-directory>\n");
        return 2;
    }
    const fs::path root = fs::path(argv[1]) / "library-stamps";
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root);
    const fs::path libraries = root / "app-libs";
    const fs::path file = libraries / "libmain.so";
    const fs::path stamp = root / "app-libs.stamps" / "libmain.so";

    int fails = 0;
    const auto check = [&fails](const char* name, bool ok, const std::string& detail) {
        std::printf("STAMPS %s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
        std::fflush(stdout);
        fails += ok ? 0 : 1;
    };
    // One start: the time it took in ms, or -1.
    const fs::path ahead = root / "app-libs-ahead" / "com.game";
    const auto extract = [&](const fs::path& archive, bool take = false) {
        armbat::GuestApk apk;
        std::string error;
        std::vector<armbat::GuestApk::ExtractedNative> found;
        const auto started = std::chrono::steady_clock::now();
        if (!apk.Open(archive.string(), &error) ||
            !apk.ExtractNativeLibraries(libraries.string(), &found, &error,
                                        take ? ahead.string() : std::string()) ||
            found.size() != 1) {
            std::printf("extract: %s\n", error.c_str());
            return -1.0;
        }
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
            .count();
    };
    // The stamp is written behind the start's back; waits for the one that
    // describes the file as it is now.
    const auto stamped = [&] {
        const std::string inode = "\n" + std::to_string(About(file).st_ino) + " ";
        for (int i = 0; i < 1000; ++i) {
            if (Contents(stamp).find(inode) != std::string::npos) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };

    // Bytes that deflate about as well as code does.
    std::string first(40u << 20, '\0');
    std::uint32_t state = 1;
    for (char& byte : first) {
        state = state * 1664525u + 1013904223u;
        byte = static_cast<char>((state >> 24) & 0x0f);
    }
    const fs::path one = root / "one.apk";
    WriteArchive(one, first, true);
    const double fresh_ms = extract(one);
    check("fresh", Contents(file) == first, std::to_string(fresh_ms) + " ms");
    check("stamped", stamped(), stamp.string());

    const struct stat before = About(file);
    const double kept_ms = extract(one);
    check("kept", kept_ms >= 0 && About(file).st_ino == before.st_ino && Contents(file) == first,
          std::to_string(kept_ms) + " ms");

    // The guest writes into its library folder and puts the time back.
    {
        std::fstream edit(file, std::ios::binary | std::ios::in | std::ios::out);
        edit.write("changed", 7);
    }
    KeepTimes(file, before);
    extract(one);
    check("file_changed", Contents(file) == first, "written to, same size and time");
    check("file_stamped", stamped(), "");

    // Another archive in the same place, of the same size and time.
    const fs::path small = root / "small.apk";
    WriteArchive(small, std::string(5000, 'a'), false);
    extract(small);
    check("small_stamped", stamped(), "");
    const struct stat replaced = About(small);
    WriteArchive(small, std::string(5000, 'b'), false);
    KeepTimes(small, replaced);
    extract(small);
    check("archive_replaced", Contents(file) == std::string(5000, 'b'), "same path, size and time");
    check("replaced_stamped", stamped(), "");

    // Another game's library of the same name, then the first game again.
    const fs::path other = root / "other.apk";
    WriteArchive(other, std::string(5000, 'c'), false);
    extract(other);
    check("other_archive", Contents(file) == std::string(5000, 'c'), "");
    check("other_stamped", stamped(), "");
    extract(small);
    check("back_again", Contents(file) == std::string(5000, 'b'), "");

    fs::remove(file, ignored);
    extract(small);
    check("file_missing", Contents(file) == std::string(5000, 'b'), "");

    // Unpacked ahead: the start moves the very file, and leaves nothing behind.
    const fs::path ready = ahead / "libmain.so";
    const auto prepare = [&](const fs::path& archive) {
        armbat::GuestApk apk;
        std::string error;
        return apk.Open(archive.string(), &error) && apk.PrepareNativeLibrary(0, ahead.string(), &error) &&
               !apk.PrepareNativeLibrary(1, ahead.string(), &error) && error.empty();
    };
    // The start's own thread empties the folder.
    const auto emptied = [&] {
        const fs::path stamps = ahead.string() + ".stamps";
        for (int i = 0; i < 1000 && (fs::exists(ahead) || fs::exists(stamps)); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return !fs::exists(ahead) && !fs::exists(stamps);
    };
    const bool made = prepare(one);
    const struct stat unpacked = About(ready);
    check("ahead",
          made && Contents(ready) == first && prepare(one) && About(ready).st_ino == unpacked.st_ino,
          "one library, once");
    const double taken_ms = extract(one, true);
    check("ahead_taken", Contents(file) == first && About(file).st_ino == unpacked.st_ino,
          std::to_string(taken_ms) + " ms");
    check("ahead_stamped", stamped(), "");
    check("ahead_emptied", emptied(), "");
    extract(one, true);
    check("ahead_kept", About(file).st_ino == unpacked.st_ino, "the second start");
    emptied();

    // A start that comes in the middle of it takes what is being unpacked.
    extract(small);
    stamped();
    {
        std::thread maker([&] { prepare(one); });
        const auto begun = [&] {
            return fs::exists(ahead) && fs::directory_iterator(ahead, ignored) != fs::directory_iterator();
        };
        for (int i = 0; i < 100000 && !begun(); ++i) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        // It keeps its number when it gets its name.
        std::uint64_t making = 0;
        for (const auto& entry : fs::directory_iterator(ahead, ignored)) {
            making = About(entry.path()).st_ino;
        }
        extract(one, true);
        maker.join();
        check("ahead_awaited", Contents(file) == first && About(file).st_ino == making, "");
        emptied();
        stamped();
    }

    // What was unpacked is not what the archive holds now.
    const auto prepare_small = [&] {
        extract(other);
        stamped();
        prepare(small);
    };
    const auto refused = [&](const char* name, const std::string& want) {
        extract(small, true);
        check(name, Contents(file) == want, "");
        emptied();
        stamped();
    };
    prepare_small();
    const struct stat old = About(small);
    WriteArchive(small, std::string(5000, 'd'), false);
    KeepTimes(small, old);
    refused("ahead_archive_replaced", std::string(5000, 'd'));
    prepare_small();
    const struct stat whole = About(ready);
    fs::resize_file(ready, 2000);
    KeepTimes(ready, whole);
    refused("ahead_cut_short", std::string(5000, 'd'));
    prepare_small();
    fs::remove(ahead.string() + ".stamps/libmain.so");
    std::ofstream(ready, std::ios::binary | std::ios::trunc) << std::string(5000, 'x');
    refused("ahead_never_stamped", std::string(5000, 'd'));

    std::printf("STAMPS DONE fails=%d\n", fails);
    stamped();  // the last stamp's thread still uses the folder
    fs::remove_all(root, ignored);
    return fails == 0 ? 0 : 1;
}

// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Assets, input events, bitmaps and windows (guest_android.cpp): what the guest
// reads is what the archive, the event, the Java bitmap or the platform window
// holds, whatever the order of the calls.
#if !__has_include(<android/looper.h>)
#include <cstdio>
int main() {
    std::puts("SKIP media_android: no NDK headers");
    return 0;
}
#else
#include "media_android.h"

#include <fcntl.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <vector>

#include "armbat/guest_heap.h"
#include "armbat/guest_kernel.h"
#include "property.h"

using media::Words;
using prop::Random;

namespace {

constexpr std::uint32_t kOut = media::Guest::kCells;
constexpr std::uint32_t kName = media::Guest::kCells + 0x1000;
constexpr std::uint32_t kInto = media::Guest::kCells + 0x4000;
constexpr std::uint32_t kIntoBytes = 0x20000;

media::Guest* g_guest = nullptr;

std::uint32_t Call(const char* name, const std::vector<std::uint32_t>& args) { return g_guest->Call(name, args); }

std::int32_t Between(Random& random, std::int64_t low, std::int64_t high) { return static_cast<std::int32_t>(random.Range(low, high)); }

// ---- the soft keyboard ----------------------------------------------------------

// The Java objects of a request, each named by the call that answers it, and
// what the input method manager was asked.
std::string g_asked;

jobject JavaObject(const char* name) {
    static std::set<std::string> names;
    return reinterpret_cast<jobject>(const_cast<std::string*>(&*names.insert(name).first));
}
const std::string& JavaName(const void* object) { return *static_cast<const std::string*>(object); }

JNIEnv* KeyboardEnvironment() {
    static JNINativeInterface table = [] {
        JNINativeInterface t{};
        t.GetObjectClass = [](JNIEnv*, jobject object) { return static_cast<jclass>(object); };
        t.GetMethodID = [](JNIEnv*, jclass, const char* name, const char*) { return reinterpret_cast<jmethodID>(JavaObject(name)); };
        t.NewStringUTF = [](JNIEnv*, const char* text) { return static_cast<jstring>(JavaObject(text)); };
        t.CallObjectMethodV = [](JNIEnv*, jobject, jmethodID method, va_list) { return JavaObject(JavaName(method).c_str()); };
        t.CallBooleanMethodV = [](JNIEnv*, jobject object, jmethodID method, va_list args) -> jboolean {
            const jobject target = va_arg(args, jobject);
            g_asked += JavaName(object) + "." + JavaName(method) + "(" + JavaName(target) + ", " + std::to_string(va_arg(args, jint)) + ")";
            return JNI_TRUE;
        };
        t.PushLocalFrame = [](JNIEnv*, jint) -> jint { return JNI_OK; };
        t.PopLocalFrame = [](JNIEnv*, jobject) -> jobject { return nullptr; };
        t.ExceptionCheck = [](JNIEnv*) -> jboolean { return JNI_FALSE; };
        t.ExceptionClear = [](JNIEnv*) {};
        return t;
    }();
    static JNIEnv environment;
    environment.functions = &table;
    return &environment;
}

// The guest's request names the window's decor, the one view Android serves
// while no other has the focus. In the root module too, where the platform's
// own function would name a view that is never served.
std::string KeyboardProperty(Random& random) {
    armbat::FakeJniBridge bridge;
    bridge.environment = KeyboardEnvironment;
    bridge.resolve = [](std::uint32_t handle) { return handle == 7 ? JavaObject("activity") : nullptr; };
    armbat::FakeBridge() = &bridge;
    int platform_activity = 0;
    const bool module = random.Chance(50);
    armbat::SetHostNativeActivity(module ? &platform_activity : nullptr);
    g_guest->Put<std::uint32_t>(kInto + 12, 7);  // ANativeActivity.clazz
    const bool show = random.Chance(50);
    const std::uint32_t flags = random.Below(4);
    g_asked.clear();
    Call(show ? "ANativeActivity_showSoftInput" : "ANativeActivity_hideSoftInput", {kInto, flags});
    armbat::SetHostNativeActivity(nullptr);
    armbat::FakeBridge() = nullptr;
    const std::string expected = std::string("getSystemService.") + (show ? "showSoftInput(getDecorView, " : "hideSoftInputFromWindow(getWindowToken, ") + std::to_string(flags) + ")";
    return g_asked == expected ? "" : std::string(module ? "module" : "app") + ": asked '" + g_asked + "', not '" + expected + "'";
}

// ---- assets ---------------------------------------------------------------------

struct File {
    std::string name;  // below assets/
    std::string bytes;
    bool deflated = false;
};
std::vector<File> g_files;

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

// An APK with g_files under assets/, local headers padded as zipalign does.
void WriteApk(const std::string& path) {
    std::string zip;
    std::string directory;
    for (const File& file : g_files) {
        const std::string name = "assets/" + file.name;
        const std::string data = file.deflated ? Deflate(file.bytes) : file.bytes;
        const std::uint32_t extra = file.deflated ? 0 : (4 - (zip.size() + 30 + name.size()) % 4) % 4;
        std::string common;
        Put16(&common, 0);
        Put16(&common, file.deflated ? 8 : 0);
        Put32(&common, 0);
        Put32(&common, static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(file.bytes.data()), static_cast<uInt>(file.bytes.size()))));
        Put32(&common, static_cast<std::uint32_t>(data.size()));
        Put32(&common, static_cast<std::uint32_t>(file.bytes.size()));
        Put16(&common, static_cast<std::uint32_t>(name.size()));
        const auto at = static_cast<std::uint32_t>(zip.size());
        Put32(&zip, 0x04034b50);
        Put16(&zip, 20);
        zip += common;
        Put16(&zip, extra);
        zip += name + std::string(extra, '\0') + data;
        Put32(&directory, 0x02014b50);
        Put16(&directory, 20);
        Put16(&directory, 20);
        directory += common;
        for (int i = 0; i < 4; ++i) Put16(&directory, 0);  // extra, comment, disk, attributes
        Put32(&directory, 0);
        Put32(&directory, at);
        directory += name;
    }
    const auto start = static_cast<std::uint32_t>(zip.size());
    zip += directory;
    Put32(&zip, 0x06054b50);
    Put32(&zip, 0);
    Put16(&zip, static_cast<std::uint32_t>(g_files.size()));
    Put16(&zip, static_cast<std::uint32_t>(g_files.size()));
    Put32(&zip, static_cast<std::uint32_t>(directory.size()));
    Put32(&zip, start);
    Put16(&zip, 0);
    std::ofstream(path, std::ios::binary | std::ios::trunc) << zip;
}

void MakeFiles() {
    Random random(20261222);
    const char* const names[] = {"a", "b.txt", "dir/a", "dir/b.bin", "dir/sub/c", "dir2/a", "dir/z", "empty", "dir/none", "d.ogg", "dir/big", "pack"};
    const std::uint32_t sizes[] = {1, 7, 300, 5000, 64, 4096, 70000, 0, 0, 40000, 90000, 1u << 20};
    for (std::size_t i = 0; i < std::size(names); ++i) {
        File file{names[i], {}, i % 2 == 1 && i != 11};  // the pack is stored: quick to open
        for (std::uint32_t at = 0; at < sizes[i]; ++at) file.bytes.push_back(static_cast<char>(random.Chance(30) ? random.Next() : at));
        g_files.push_back(file);
    }
    g_files[8].deflated = true;  // an empty file, deflated; "empty" is stored
    g_files[7].deflated = false;
}

struct Open {
    std::uint32_t handle = 0;
    const File* file = nullptr;
    std::int64_t position = 0;
    std::uint32_t buffer = 0;
};
struct AssetRules {
    bool seek64 = false;
    bool empty = false;  // AAsset_getBuffer of an empty file
};

std::string CheckBuffer(const Open& open) {
    const std::string& bytes = open.file->bytes;
    if (std::memcmp(g_guest->Arena().Ptr(open.buffer), bytes.data(), bytes.size()) == 0) return "";
    return "the buffer of " + open.file->name + " does not hold the file";
}

// AAsset_openFileDescriptor gives a stored file's bytes inside the APK; a
// deflated one has none there and answers -1.
std::string CheckDescriptor(const Open& open, bool wide) {
    g_guest->Put<std::uint64_t>(kOut, 0x7777777777777777u);
    g_guest->Put<std::uint64_t>(kOut + 8, 0x7777777777777777u);
    const auto fd = static_cast<std::int32_t>(Call(wide ? "AAsset_openFileDescriptor64" : "AAsset_openFileDescriptor", {open.handle, kOut, kOut + 8}));
    if (open.file->deflated) return fd == -1 ? "" : "a descriptor for a deflated file";
    if (fd < 0) return "no descriptor for a stored file";
    const std::int64_t start = wide ? g_guest->Get<std::int64_t>(kOut) : g_guest->Get<std::int32_t>(kOut);
    const std::int64_t length = wide ? g_guest->Get<std::int64_t>(kOut + 8) : g_guest->Get<std::int32_t>(kOut + 8);
    const bool narrow_kept = wide || (g_guest->Get<std::uint32_t>(kOut + 4) == 0x77777777u && g_guest->Get<std::uint32_t>(kOut + 12) == 0x77777777u);
    std::string bytes(open.file->bytes.size(), '\0');
    const bool read = length == static_cast<std::int64_t>(bytes.size()) && ::pread(fd, bytes.data(), bytes.size(), start) == length;
    ::close(fd);
    if (!narrow_kept) return "openFileDescriptor wrote 64 bits where off_t has 32";
    return read && bytes == open.file->bytes ? "" : "the descriptor's range is not the file";
}

// Any mix of opens, reads, seeks, buffers and closes on several assets reads
// what the files hold.
std::string AssetProperty(Random& random, const AssetRules& rules) {
    std::vector<Open> open;
    std::string broke;
    std::string last;
    const std::uint32_t manager = Call("AAssetManager_fromJava", {0, 7});
    if (manager == 0) return "a null asset manager";  // an engine gives up on it
    const std::uint32_t count = 10 + random.Below(80);
    for (std::uint32_t step = 0; step < count && broke.empty(); ++step) {
        if (open.empty() || random.Chance(20)) {
            const bool missing = random.Chance(10);
            const File& file = g_files[random.Below(static_cast<std::uint32_t>(g_files.size() - 1))];  // not the pack
            const char* const forms[] = {"", "/", "./"};
            g_guest->PutText(kName, missing ? "dir/missing" : forms[random.Below(3)] + file.name);
            const std::uint32_t handle = Call("AAssetManager_open", {manager, kName, random.Below(4)});
            last = "open " + file.name;
            if ((handle == 0) != missing) broke = missing ? "a missing asset opened" : "a null handle for an asset that is there";
            for (const Open& other : open) {
                if (other.handle == handle) broke = "two open assets share a handle";
            }
            if (!missing) open.push_back({handle, &file, 0, 0});
            continue;
        }
        const std::size_t which = random.Below(static_cast<std::uint32_t>(open.size()));
        Open& asset = open[which];
        const auto size = static_cast<std::int64_t>(asset.file->bytes.size());
        switch (random.Below(rules.seek64 ? 9 : 8)) {
            case 0:
            case 1: {
                const std::uint32_t wanted = random.Chance(20) ? random.Below(kIntoBytes) : random.Below(200);
                std::memset(g_guest->Arena().Ptr(kInto), 0x5A, wanted + 1);
                const auto got = static_cast<std::int32_t>(Call("AAsset_read", {asset.handle, kInto, wanted}));
                const std::int64_t expected = std::min<std::int64_t>(wanted, size - asset.position);
                last = "read " + std::to_string(wanted) + " at " + std::to_string(asset.position) + " of " + std::to_string(size);
                if (got != expected || std::memcmp(g_guest->Arena().Ptr(kInto), asset.file->bytes.data() + asset.position, static_cast<std::size_t>(expected)) != 0 ||
                    *g_guest->Arena().Ptr(kInto + static_cast<std::uint32_t>(expected)) != std::byte{0x5A}) {
                    broke = "answered " + std::to_string(got) + " or other bytes";
                }
                asset.position += expected;
                break;
            }
            case 2:
            case 8: {
                const bool wide = rules.seek64 && random.Chance(70);
                const std::uint32_t whence = random.Chance(5) ? 3 + random.Below(5) : random.Below(3);
                const std::int64_t base = whence == 1 ? asset.position : whence == 2 ? size : 0;
                std::int64_t offset = random.Chance(30) ? static_cast<std::int32_t>(random.Next()) : Between(random, 0, static_cast<std::int32_t>(size)) - base;
                if (random.Chance(20)) offset = Between(random, -2, 2) + (random.Chance(50) ? size : 0) - base;
                if (wide && random.Chance(20)) offset += (std::int64_t{1} << 32) * Between(random, -2, 2);
                const std::int64_t target = base + offset;
                const std::int64_t expected = whence < 3 && target >= 0 && target <= size ? target : -1;
                const std::int64_t got = wide ? g_guest->Call64("AAsset_seek64", Words().Add(asset.handle).Add64(offset).Add(whence))
                                              : static_cast<std::int32_t>(Call("AAsset_seek", {asset.handle, static_cast<std::uint32_t>(offset), whence}));
                last = std::string(wide ? "seek64 " : "seek ") + std::to_string(offset) + " from " + std::to_string(whence) + " at " +
                       std::to_string(asset.position) + " of " + std::to_string(size);
                if (got != expected) broke = "answered " + std::to_string(got) + ", expected " + std::to_string(expected);
                if (expected >= 0) asset.position = expected;
                break;
            }
            case 3:
                last = "lengths";
                if (Call("AAsset_getLength", {asset.handle}) != size || g_guest->Call64("AAsset_getLength64", {asset.handle}) != size) broke = "a wrong length";
                if (Call("AAsset_getRemainingLength", {asset.handle}) != size - asset.position ||
                    g_guest->Call64("AAsset_getRemainingLength64", {asset.handle}) != size - asset.position) {
                    broke = "a wrong remaining length";
                }
                break;
            case 4: {
                if (size == 0 && !rules.empty) break;
                last = "getBuffer of " + asset.file->name;
                const std::uint32_t buffer = Call("AAsset_getBuffer", {asset.handle});
                if (buffer == 0) {
                    broke = "null, for " + std::to_string(size) + " bytes";
                } else if (asset.buffer != 0 && buffer != asset.buffer) {
                    broke = "the buffer moved";
                } else {
                    asset.buffer = buffer;
                    broke = CheckBuffer(asset);
                }
                break;
            }
            case 5:
                last = "openFileDescriptor of " + asset.file->name;
                broke = CheckDescriptor(asset, random.Chance(50));
                break;
            default: {
                last = "close";
                const std::uint32_t handle = asset.handle;
                if (asset.buffer != 0) broke = CheckBuffer(asset);  // good until the close
                Call("AAsset_close", {handle});
                open.erase(open.begin() + static_cast<std::ptrdiff_t>(which));
                if (Call("AAsset_getLength", {handle}) != 0 || Call("AAsset_read", {handle, kInto, 1}) != 0xFFFFFFFFu) broke = "a closed asset still answers";
                break;
            }
        }
    }
    for (const Open& asset : open) {
        if (broke.empty() && asset.buffer != 0) broke = CheckBuffer(asset);
        Call("AAsset_close", {asset.handle});
    }
    return broke.empty() ? "" : last + ": " + broke;
}

// An engine keeps the whole contents of many packs at once: more than the
// 16 MiB of the runtime's own data area, over and over.
std::string BigBuffersProperty(Random& random) {
    std::vector<Open> open;
    std::string broke;
    const std::uint32_t count = 17 + random.Below(6);
    for (std::uint32_t i = 0; i < count && broke.empty(); ++i) {
        g_guest->PutText(kName, "pack");
        Open asset{Call("AAssetManager_open", {1, kName, 0}), &g_files.back(), 0, 0};
        asset.buffer = Call("AAsset_getBuffer", {asset.handle});
        if (asset.buffer == 0) broke = "no buffer for pack " + std::to_string(i + 1) + " of 1 MiB";
        open.push_back(asset);
    }
    for (const Open& asset : open) {
        if (broke.empty()) broke = CheckBuffer(asset);
        Call("AAsset_close", {asset.handle});
    }
    return broke;
}

// A directory lists its own files, each once; one that is not there is an empty
// list, never null, and a list can start again.
std::string DirectoryProperty(Random& random) {
    const char* const names[] = {"", "dir", "dir/", "dir/sub", "dir2", "nowhere", "dir/none"};
    const std::string directory = names[random.Below(std::size(names))];
    std::string prefix = directory;
    if (!prefix.empty() && prefix.back() != '/') prefix += '/';
    std::vector<std::string> expected;
    for (const File& file : g_files) {
        if (file.name.compare(0, prefix.size(), prefix) == 0 && file.name.find('/', prefix.size()) == std::string::npos) expected.push_back(file.name.substr(prefix.size()));
    }
    std::sort(expected.begin(), expected.end());
    g_guest->PutText(kName, directory);
    const std::uint32_t handle = Call("AAssetManager_openDir", {1, kName});
    if (handle == 0) return "openDir(" + directory + ") answered null";
    std::string broke;
    for (int round = 0; round < 2 && broke.empty(); ++round) {
        std::vector<std::string> got;
        const std::uint32_t stop = round == 0 ? random.Below(10) : 1000;
        while (got.size() < stop) {
            const std::uint32_t name = Call("AAssetDir_getNextFileName", {handle});
            if (name == 0) break;
            got.push_back(g_guest->Text(name));
        }
        std::sort(got.begin(), got.end());
        if (stop > expected.size() ? got != expected : got.size() != stop) broke = "openDir(" + directory + ") lists " + std::to_string(got.size()) + " files of " + std::to_string(expected.size());
        Call("AAssetDir_rewind", {handle});
    }
    Call("AAssetDir_close", {handle});
    return broke;
}

// ---- input events ------------------------------------------------------------------

float Coordinate(Random& random) { return static_cast<float>(Between(random, -4000, 4000)) / 8.0f + static_cast<float>(random.Below(1000)); }

armbat::InputEvent NewEvent(Random& random) {
    armbat::InputEvent event;
    event.type = random.Chance(30) ? 1 : 2;  // AINPUT_EVENT_TYPE_KEY, _MOTION
    for (std::int32_t* field : {&event.source, &event.device_id, &event.action, &event.meta_state, &event.button_state, &event.flags, &event.edge_flags,
                                &event.key_code, &event.repeat_count, &event.scan_code}) {
        *field = static_cast<std::int32_t>(random.Next() >> 33);
    }
    // Milliseconds since boot: past 2^32 nanoseconds within five seconds.
    event.down_time = static_cast<std::int64_t>(random.Next() >> (random.Chance(50) ? 34 : 44));
    event.event_time = event.down_time + random.Below(5000);
    if (event.type == 2) event.pointers.resize(1 + random.Below(random.Chance(30) ? 16 : 3));
    std::int32_t id = 0;
    for (armbat::InputPointer& pointer : event.pointers) {
        id += 1 + static_cast<std::int32_t>(random.Below(3));
        pointer.id = id;
        for (float* field : {&pointer.x, &pointer.y, &pointer.raw_x, &pointer.raw_y, &pointer.pressure, &pointer.size, &pointer.touch_major, &pointer.touch_minor}) {
            *field = Coordinate(random);
        }
        pointer.tool_type = static_cast<std::int32_t>(random.Below(5));
    }
    // A gamepad's sticks, hat and triggers.
    if (event.type == 2 && random.Chance(40)) {
        for (int axis = 0; axis < 48; ++axis) event.axes.push_back(Coordinate(random));
    }
    return event;
}

// Every getter of the NDK's input.h that has an answer in the event, by the
// name of what it is documented to answer.
std::string CheckEvent(std::uint32_t handle, const armbat::InputEvent& event, Random& random) {
    std::string broke;
    const auto word = [&](const char* name, const std::vector<std::uint32_t>& args, std::int32_t expected) {
        const auto got = static_cast<std::int32_t>(Call(name, args));
        if (got != expected && broke.empty()) broke = std::string(name) + " answered " + std::to_string(got) + ", the event has " + std::to_string(expected);
    };
    const auto real = [&](const char* name, const std::vector<std::uint32_t>& args, float expected) {
        const float got = std::bit_cast<float>(Call(name, args));
        if (got != expected && broke.empty()) broke = std::string(name) + " answered " + std::to_string(got) + ", the event has " + std::to_string(expected);
    };
    const auto time = [&](const char* name, const std::vector<std::uint32_t>& args, std::int64_t millis) {
        const std::int64_t got = g_guest->Call64(name, args);
        if (got != millis * 1000000 && broke.empty()) broke = std::string(name) + " answered " + std::to_string(got) + " ns, the event has " + std::to_string(millis) + " ms";
    };
    const std::uint32_t e = handle;
    word("AInputEvent_getType", {e}, event.type);
    word("AInputEvent_getSource", {e}, event.source);
    word("AInputEvent_getDeviceId", {e}, event.device_id);
    if (event.type == 1) {
        word("AKeyEvent_getAction", {e}, event.action);
        word("AKeyEvent_getFlags", {e}, event.flags);
        word("AKeyEvent_getKeyCode", {e}, event.key_code);
        word("AKeyEvent_getScanCode", {e}, event.scan_code);
        word("AKeyEvent_getMetaState", {e}, event.meta_state);
        word("AKeyEvent_getRepeatCount", {e}, event.repeat_count);
        time("AKeyEvent_getDownTime", {e}, event.down_time);
        time("AKeyEvent_getEventTime", {e}, event.event_time);
        return broke;
    }
    word("AMotionEvent_getAction", {e}, event.action);
    word("AMotionEvent_getFlags", {e}, event.flags);
    word("AMotionEvent_getMetaState", {e}, event.meta_state);
    word("AMotionEvent_getButtonState", {e}, event.button_state);
    word("AMotionEvent_getEdgeFlags", {e}, event.edge_flags);
    word("AMotionEvent_getPointerCount", {e}, static_cast<std::int32_t>(event.pointers.size()));
    time("AMotionEvent_getDownTime", {e}, event.down_time);
    time("AMotionEvent_getEventTime", {e}, event.event_time);
    // A stream without batches asks for historical sample 0 all the same: it is
    // the sample the event carries.
    time("AMotionEvent_getHistoricalEventTime", {e, 0}, event.event_time);
    for (std::uint32_t i = 0; i < event.pointers.size(); ++i) {
        const armbat::InputPointer& p = event.pointers[i];
        word("AMotionEvent_getPointerId", {e, i}, p.id);
        word("AMotionEvent_getToolType", {e, i}, p.tool_type);
        const struct {
            const char* name;
            float value;
            int axis;
        } fields[] = {  // the axis numbers of input.h
                      {"X", p.x, 0},
                      {"Y", p.y, 1},
                      {"RawX", p.raw_x, -1},
                      {"RawY", p.raw_y, -1},
                      {"Pressure", p.pressure, 2},
                      {"Size", p.size, 3},
                      {"TouchMajor", p.touch_major, 4},
                      {"TouchMinor", p.touch_minor, 5}};
        const auto& field = fields[random.Below(std::size(fields))];
        real((std::string("AMotionEvent_get") + field.name).c_str(), {e, i}, field.value);
        real((std::string("AMotionEvent_getHistorical") + field.name).c_str(), {e, i, 0}, field.value);
        if (field.axis >= 0) {
            real("AMotionEvent_getAxisValue", {e, static_cast<std::uint32_t>(field.axis), i}, field.value);
            real("AMotionEvent_getHistoricalAxisValue", {e, static_cast<std::uint32_t>(field.axis), i, 0}, field.value);
        }
        const std::uint32_t axis = 8 + random.Below(48);  // 47 is the last there is
        const float value = i == 0 && axis < event.axes.size() ? event.axes[axis] : 0.0f;
        real("AMotionEvent_getAxisValue", {e, axis, i}, value);
        real("AMotionEvent_getHistoricalAxisValue", {e, axis, i, 0}, value);
    }
    return broke;
}

// Several events are out at once; each keeps its fields until it is finished.
std::string InputProperty(Random& random, std::uint32_t most) {
    armbat::GuestInputQueue& queue = armbat::GuestInputQueue::Instance();
    std::vector<std::pair<std::uint32_t, armbat::InputEvent>> out;
    std::string broke;
    const std::uint32_t count = 1 + random.Below(30);
    for (std::uint32_t i = 0; i < count && broke.empty(); ++i) {
        const armbat::InputEvent event = NewEvent(random);
        if (!queue.Push(event)) return "the queue took no event";
        if (out.size() == most) {
            const std::size_t done = random.Below(static_cast<std::uint32_t>(out.size()));
            Call("AInputQueue_finishEvent", {1, out[done].first, 1});
            out.erase(out.begin() + static_cast<std::ptrdiff_t>(done));
        }
        if (static_cast<std::int32_t>(Call("AInputQueue_getEvent", {1, kOut})) < 0) {
            broke = "an event was lost with " + std::to_string(out.size()) + " not finished";
            break;
        }
        out.emplace_back(g_guest->Get<std::uint32_t>(kOut), event);
        for (const auto& [handle, held] : out) {
            if (broke.empty()) broke = CheckEvent(handle, held, random);
        }
    }
    for (const auto& [handle, held] : out) Call("AInputQueue_finishEvent", {1, handle, 1});
    return broke;
}

// ---- bitmaps ---------------------------------------------------------------------------

struct Bitmap {
    std::int32_t width = 0, height = 0, stride = 0;
    std::string config;
    bool is_mutable = false;
    std::string pixels;
};
Bitmap g_bitmap;
int g_config_object;

enum Method : std::intptr_t { kWidth = 1, kHeight, kStride, kConfig, kConfigName, kCopyTo, kCopyFrom, kMutable };
struct DirectBuffer {
    void* address;
    jlong bytes;
};
DirectBuffer g_buffer;

jobject BitmapObject() { return reinterpret_cast<jobject>(&g_bitmap); }

// The JNI calls the bitmap code makes, answered by g_bitmap.
JNIEnv* BitmapEnvironment() {
    static JNINativeInterface table = [] {
        JNINativeInterface t{};
        t.GetObjectClass = [](JNIEnv*, jobject object) { return static_cast<jclass>(object); };
        t.GetMethodID = [](JNIEnv*, jclass, const char* name, const char*) {
            const std::pair<const char*, Method> methods[] = {{"getWidth", kWidth}, {"getHeight", kHeight}, {"getRowBytes", kStride}, {"getConfig", kConfig}, {"name", kConfigName},
                                                              {"copyPixelsToBuffer", kCopyTo}, {"copyPixelsFromBuffer", kCopyFrom}, {"isMutable", kMutable}};
            for (const auto& [text, method] : methods) {
                if (std::strcmp(text, name) == 0) return reinterpret_cast<jmethodID>(method);
            }
            return static_cast<jmethodID>(nullptr);
        };
        t.CallIntMethodV = [](JNIEnv*, jobject, jmethodID method, va_list) -> jint {
            switch (reinterpret_cast<std::intptr_t>(method)) {
                case kWidth: return g_bitmap.width;
                case kHeight: return g_bitmap.height;
                default: return g_bitmap.stride;
            }
        };
        t.CallObjectMethodV = [](JNIEnv*, jobject, jmethodID method, va_list) -> jobject {
            if (reinterpret_cast<std::intptr_t>(method) == kConfig) return reinterpret_cast<jobject>(&g_config_object);
            return reinterpret_cast<jobject>(&g_bitmap.config);
        };
        t.CallBooleanMethodV = [](JNIEnv*, jobject, jmethodID, va_list) -> jboolean { return g_bitmap.is_mutable; };
        t.CallVoidMethodV = [](JNIEnv*, jobject, jmethodID method, va_list) {
            const std::size_t bytes = std::min<std::size_t>(g_bitmap.pixels.size(), static_cast<std::size_t>(g_buffer.bytes));
            if (reinterpret_cast<std::intptr_t>(method) == kCopyTo) std::memcpy(g_buffer.address, g_bitmap.pixels.data(), bytes);
            if (reinterpret_cast<std::intptr_t>(method) == kCopyFrom) std::memcpy(g_bitmap.pixels.data(), g_buffer.address, bytes);
        };
        t.NewDirectByteBuffer = [](JNIEnv*, void* address, jlong bytes) {
            g_buffer = {address, bytes};
            return reinterpret_cast<jobject>(&g_buffer);
        };
        t.GetStringUTFChars = [](JNIEnv*, jstring, jboolean*) { return g_bitmap.config.c_str(); };
        t.ReleaseStringUTFChars = [](JNIEnv*, jstring, const char*) {};
        t.DeleteLocalRef = [](JNIEnv*, jobject) {};
        t.NewGlobalRef = [](JNIEnv*, jobject object) { return object; };
        t.DeleteGlobalRef = [](JNIEnv*, jobject) {};
        t.IsSameObject = [](JNIEnv*, jobject first, jobject second) -> jboolean { return first == second; };
        t.ExceptionCheck = [](JNIEnv*) -> jboolean { return JNI_FALSE; };
        t.ExceptionClear = [](JNIEnv*) {};
        return t;
    }();
    static JNIEnv environment;
    environment.functions = &table;
    return &environment;
}

// The guest sees a Java bitmap's size, format and pixels, may write them, and
// they go back into a bitmap that can change.
std::string BitmapProperty(Random& random) {
    const std::pair<const char*, std::pair<std::uint32_t, std::int32_t>> configs[] = {
        // android/bitmap.h: AndroidBitmapFormat, and the bytes of a pixel.
        {"ARGB_8888", {1, 4}}, {"RGB_565", {4, 2}}, {"RGBA_4444", {7, 2}}, {"ALPHA_8", {8, 1}}, {"RGBA_F16", {9, 8}}, {"RGBA_1010102", {10, 4}}, {"HARDWARE", {0, 4}}};
    const auto& [name, format] = configs[random.Below(std::size(configs))];
    g_bitmap = Bitmap{Between(random, 1, 40), Between(random, 1, 40), 0, name, random.Chance(50), {}};
    g_bitmap.stride = g_bitmap.width * format.second + Between(random, 0, 3) * 4;
    for (std::int32_t i = 0; i < g_bitmap.stride * g_bitmap.height; ++i) g_bitmap.pixels.push_back(static_cast<char>(random.Next()));
    armbat::FakeJniBridge bridge;
    bridge.environment = BitmapEnvironment;
    bridge.resolve = [](std::uint32_t handle) { return handle == 7 ? BitmapObject() : nullptr; };
    armbat::FakeBridge() = &bridge;
    std::string broke;
    std::memset(g_guest->Arena().Ptr(kOut), 0x5A, 64);
    if (Call("AndroidBitmap_getInfo", {1, 7, kOut}) != 0) broke = "getInfo failed";
    const std::uint32_t expected[] = {static_cast<std::uint32_t>(g_bitmap.width), static_cast<std::uint32_t>(g_bitmap.height), static_cast<std::uint32_t>(g_bitmap.stride), format.first};
    if (broke.empty() && std::memcmp(g_guest->Arena().Ptr(kOut), expected, sizeof(expected)) != 0) broke = std::string("getInfo of a ") + name + " bitmap is wrong";
    g_guest->Put<std::uint32_t>(kOut, 0);
    if (broke.empty() && Call("AndroidBitmap_lockPixels", {1, 7, kOut}) != 0) broke = "lockPixels failed";
    const auto pixels = g_guest->Get<std::uint32_t>(kOut);
    if (broke.empty() && (pixels == 0 || std::memcmp(g_guest->Arena().Ptr(pixels), g_bitmap.pixels.data(), g_bitmap.pixels.size()) != 0)) broke = "the locked pixels are not the bitmap's";
    if (broke.empty()) {
        std::string after = g_bitmap.pixels;
        for (int i = 0; i < 5; ++i) {
            const std::uint32_t at = random.Below(static_cast<std::uint32_t>(after.size()));
            const char value = static_cast<char>(random.Next());
            g_guest->Put(pixels + at, value);
            if (g_bitmap.is_mutable) after[at] = value;
        }
        if (Call("AndroidBitmap_unlockPixels", {1, 7}) != 0) broke = "unlockPixels failed";
        if (g_bitmap.pixels != after) broke = g_bitmap.is_mutable ? "what the guest drew is not in the bitmap" : "a bitmap that cannot change did";
    }
    if (broke.empty() && (Call("AndroidBitmap_getInfo", {1, 8, kOut}) != 0xFFFFFFFFu || Call("AndroidBitmap_lockPixels", {1, 8, kOut}) != 0xFFFFFFFFu)) {
        broke = "an object that is not there has a bitmap";
    }
    armbat::FakeBridge() = nullptr;
    return broke;
}

// ---- windows -------------------------------------------------------------------------------

struct Window {
    std::int32_t width, height, format;
    int references;
    std::vector<std::int32_t> geometry;
};
Window g_windows[3];

// Every window call reaches the platform's window with what the guest gave it,
// and its answer comes back.
std::string WindowProperty(Random& random, bool geometry) {
    for (Window& window : g_windows) window = {Between(random, 1, 4000), Between(random, 1, 4000), Between(random, 1, 5), 5, {}};
    int references[3] = {5, 5, 5};
    const std::uint32_t count = 1 + random.Below(15);
    for (std::uint32_t step = 0; step < count; ++step) {
        const std::uint32_t which = random.Below(3);
        Window& window = g_windows[which];
        const std::uint32_t handle = armbat::RegisterHostHandle(&window);
        switch (random.Below(geometry ? 4 : 3)) {
            case 0:
                Call("ANativeWindow_acquire", {handle});
                ++references[which];
                break;
            case 1:
                if (references[which] == 1) break;
                Call("ANativeWindow_release", {handle});
                --references[which];
                break;
            case 2:
                if (static_cast<std::int32_t>(Call("ANativeWindow_getWidth", {handle})) != window.width || static_cast<std::int32_t>(Call("ANativeWindow_getHeight", {handle})) != window.height ||
                    static_cast<std::int32_t>(Call("ANativeWindow_getFormat", {handle})) != window.format) {
                    return "a window's size or format is not the platform's";
                }
                if (static_cast<std::int32_t>(Call("ANativeWindow_getFormat", {0})) >= 0) return "a null window has a format";
                break;
            default: {
                const std::vector<std::int32_t> asked = {Between(random, 1, 2000), Between(random, 1, 2000), Between(random, 0, 5)};
                const std::uint32_t result = Call("ANativeWindow_setBuffersGeometry", {handle, static_cast<std::uint32_t>(asked[0]), static_cast<std::uint32_t>(asked[1]), static_cast<std::uint32_t>(asked[2])});
                if (window.geometry != asked || result != 0) {
                    return "setBuffersGeometry(" + std::to_string(asked[0]) + ", " + std::to_string(asked[1]) + ", format " + std::to_string(asked[2]) + ") did not reach the window";
                }
                break;
            }
        }
        for (int i = 0; i < 3; ++i) {
            if (g_windows[i].references != references[i]) return "the platform's window has " + std::to_string(g_windows[i].references) + " references, the guest left " + std::to_string(references[i]);
        }
    }
    return "";
}

}  // namespace

int main(int argc, char** argv) {
    const std::string folder = argc > 1 ? argv[1] : ".";
    const std::string path = folder + "/media-android-" + std::to_string(::getpid()) + ".apk";
    MakeFiles();
    WriteApk(path);
    armbat::GuestApk apk;
    std::string error;
    const bool opened = apk.Open(path, &error);
    ::unlink(path.c_str());

    media::Provide("ANativeWindow_getWidth", +[](void* window) { return static_cast<Window*>(window)->width; });
    media::Provide("ANativeWindow_getHeight", +[](void* window) { return static_cast<Window*>(window)->height; });
    media::Provide("ANativeWindow_getFormat", +[](void* window) { return static_cast<Window*>(window)->format; });
    media::Provide("ANativeWindow_acquire", +[](void* window) { ++static_cast<Window*>(window)->references; });
    media::Provide("ANativeWindow_release", +[](void* window) { --static_cast<Window*>(window)->references; });
    media::Provide("ANativeWindow_setBuffersGeometry", +[](void* window, std::int32_t width, std::int32_t height, std::int32_t format) {
        static_cast<Window*>(window)->geometry = {width, height, format};
        return 0;
    });

    media::Provide("ANativeActivity_showSoftInput", +[](void*, std::uint32_t) { g_asked += "the platform's own"; });
    media::Provide("ANativeActivity_hideSoftInput", +[](void*, std::uint32_t) { g_asked += "the platform's own"; });

    media::Guest guest;
    g_guest = &guest;
    armbat::GuestKernel kernel(guest.Machine(), guest.Arena());
    armbat::GuestMemory memory(guest.Arena(), 0x04000000, 0x09000000, 0x03000000, 0x03100000);
    armbat::GuestHeap heap(guest.Arena(), 0x02000000, 0x00800000);
    armbat::MediaSetGuestApk(&apk);
    armbat::MediaSetGuestKernel(&kernel);
    armbat::MediaSetGuestMemory(&memory);
    armbat::MediaSetGuestHeap(&heap);
    armbat::MediaRegisterAndroidFunctions(guest.Registry());
    if (!opened || !guest.Ready() || !heap.Init(&error)) {
        std::printf("FAIL media_android: no guest (%s)\n", error.c_str());
        return 1;
    }
    guest.Call("AInputQueue_attachLooper", {1, 0, 1, 0, 0});

    prop::Check("assets: any mix of open, read, seek, buffer, descriptor and close gives the file", 100, [](Random& random) { return AssetProperty(random, {}); });
    prop::Check("assets: many packs' contents at once", 5, BigBuffersProperty);  // 85 MiB in a window of 80
    prop::Check("assets: a directory lists its files", 300, DirectoryProperty);
    prop::Check("input: every getter answers the event's field, for each event still out", 40, [](Random& random) { return InputProperty(random, 8); });
    prop::Check("bitmap: the guest's pixels are the Java bitmap's", 400, BitmapProperty);
    prop::Check("keyboard: asked for with the window's decor, in the app and in the module", 100, KeyboardProperty);
    prop::Check("window: references, size and format are the platform's", 500, [](Random& random) { return WindowProperty(random, false); });
    prop::Check("assets: seek64 reads its offset where the ABI puts it", 50, [](Random& random) { return AssetProperty(random, {.seek64 = true}); });
    prop::Check("assets: an empty file has a buffer", 50, [](Random& random) { return AssetProperty(random, {.empty = true}); });
    prop::Check("input: no event is lost while many are out", 30, [](Random& random) { return InputProperty(random, 20); });
    prop::Check("window: setBuffersGeometry reaches the window", 500, [](Random& random) { return WindowProperty(random, true); });
    guest.Call("AInputQueue_detachLooper", {1});
    return prop::Finish();
}
#endif

// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// OpenGL ES calls (runtime/src/hle/guest_gles*.cpp) as a guest makes them: ARM
// code jumps to the stub, and a driver of this file, behind dlopen and dlsym,
// writes down what arrives and keeps the GL rules for buffers, vertex arrays,
// pixel storage and errors. What a call looks like comes from the Khronos
// registry (third_party/registry/gl.xml). The ES 3 core calls
// (guest_gles3.cpp) join in where the GLES headers are there.
#include "property.h"

#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/guest_arena.h"
#include "armbat/guest_memory.h"
#include "armbat/hle.h"
#include "gles_ext.h"
#include "texture_decode.h"

// The library has a stand-in for this one (runtime/host/host_platform.cpp).
#if __has_include(<GLES3/gl32.h>) && __has_include(<GLES/gl.h>) && __has_include(<GLES/glext.h>)
#define RegisterGlesCoreForwarders RegisterGlesCoreForwardersForTest
#include "guest_gles3.cpp"
#undef RegisterGlesCoreForwarders
#define HAS_ES3_CORE 1
#else
#define HAS_ES3_CORE 0
#endif

namespace {

// ---- gl.xml ---------------------------------------------------------------------

struct Param {
    std::string type;  // "GLint", "const void *"
    std::string name;
    bool pointer = false;
    bool text = false;  // const GLchar *
};

struct Command {
    std::string name;
    std::string alias;
    std::string result;
    std::vector<Param> params;
    bool es = false;       // in an ES version or an ES extension
    bool es1_only = false;
    bool core = false;     // in an ES version
};

struct Extension {
    std::string name;
    bool es1 = false;
    bool es2 = false;
    std::vector<std::string> es1_commands;
    std::vector<std::string> es2_commands;
};

std::vector<Command> g_commands;
std::map<std::string, int> g_by_name;
std::vector<Extension> g_extensions;

std::string Between(const std::string& text, const std::string& open, const std::string& close, std::size_t* at) {
    const std::size_t begin = text.find(open, *at);
    if (begin == std::string::npos) {
        return "";
    }
    const std::size_t end = text.find(close, begin + open.size());
    if (end == std::string::npos) {
        return "";
    }
    *at = end + close.size();
    return text.substr(begin + open.size(), end - begin - open.size());
}

std::string Attribute(const std::string& tag, const std::string& name) {
    std::size_t at = 0;
    return Between(tag, " " + name + "=\"", "\"", &at);
}

// "<ptype>GLint</ptype> *<name>params</name>" as a type and a name.
Param ReadParam(const std::string& text) {
    Param param;
    std::size_t at = 0;
    param.name = Between(text, "<name>", "</name>", &at);
    bool tag = false;
    for (const char c : text.substr(0, text.find("<name>"))) {
        tag = tag || c == '<';
        if (!tag) {
            param.type += c;
        }
        tag = tag && c != '>';
    }
    while (!param.type.empty() && param.type.back() == ' ') {
        param.type.pop_back();
    }
    param.pointer = param.type.find('*') != std::string::npos;
    param.text = param.type.rfind("const GLchar", 0) == 0 && std::count(param.type.begin(), param.type.end(), '*') == 1;
    return param;
}

void ReadRegistry() {
    std::string path = __FILE__;
    path = path.substr(0, path.rfind("tests/property/")) + "third_party/registry/gl.xml";
    std::FILE* const file = std::fopen(path.c_str(), "rb");
    std::string xml;
    char part[65536];
    for (std::size_t n = 0; file != nullptr && (n = std::fread(part, 1, sizeof part, file)) > 0;) {
        xml.append(part, n);
    }
    if (file != nullptr) {
        std::fclose(file);
    }
    // Some lines of the registry are only a remark.
    for (std::size_t from = 0; (from = xml.find("<!--", from)) != std::string::npos;) {
        const std::size_t to = xml.find("-->", from);
        std::fill(xml.begin() + static_cast<std::ptrdiff_t>(from), to == std::string::npos ? xml.end() : xml.begin() + static_cast<std::ptrdiff_t>(to) + 3, ' ');
    }
    std::map<std::string, Command> all;
    std::size_t at = xml.find("<commands namespace=\"GL\">");
    const std::size_t commands_end = xml.find("</commands>", at == std::string::npos ? 0 : at);
    while (at != std::string::npos && at < commands_end) {
        const std::string body = Between(xml, "<command>", "</command>", &at);
        if (body.empty() || at > commands_end) {
            break;
        }
        Command command;
        std::size_t in = 0;
        const Param proto = ReadParam(Between(body, "<proto", "</proto>", &in).insert(0, "<proto"));
        command.name = proto.name;
        command.result = proto.type;
        for (std::string param; !(param = Between(body, "<param", "</param>", &in)).empty();) {
            command.params.push_back(ReadParam("<param" + param));
        }
        in = 0;
        command.alias = Attribute(" " + Between(body, "<alias", "/>", &in), "name");
        all[command.name] = command;
    }
    std::set<std::string> es1;
    std::set<std::string> es2;
    std::set<std::string> core;
    const auto names = [](const std::string& body, bool es1_side, bool es2_side) {
        std::vector<std::string> out;
        std::size_t in = 0;
        for (std::size_t next = 0; (next = body.find("<require", in)) != std::string::npos;) {
            const std::string tag = body.substr(next, body.find('>', next) - next + 1);
            const std::string block = body.substr(next, body.find("</require>", next) - next);
            in = next + 8;
            const std::string api = Attribute(tag, "api");
            if (tag.back() == '>' && tag[tag.size() - 2] == '/') {
                continue;
            }
            if (!api.empty() && !(api == "gles1" && es1_side) && !(api == "gles2" && es2_side)) {
                continue;
            }
            std::size_t inside = 0;
            for (std::string name; !(name = Between(block, "<command name=\"", "\"", &inside)).empty();) {
                out.push_back(name);
            }
        }
        return out;
    };
    for (at = 0; (at = xml.find("<feature api=\"gles", at)) != std::string::npos;) {
        const bool one = xml.compare(at, 20, "<feature api=\"gles1\"") == 0;
        const std::string body = Between(xml, ">", "</feature>", &at);
        for (const std::string& name : names(body, one, !one)) {
            (one ? es1 : es2).insert(name);
            core.insert(name);
        }
    }
    for (at = 0; (at = xml.find("<extension name=\"", at)) != std::string::npos;) {
        const std::size_t tag_end = xml.find('>', at);
        const std::string tag = xml.substr(at, tag_end - at);
        std::string body;
        at = tag_end;
        if (tag.back() != '/') {
            body = Between(xml, ">", "</extension>", &at);
        }
        const std::string supported = "|" + Attribute(tag, "supported") + "|";
        Extension extension;
        extension.name = Attribute(tag, "name");
        extension.es1 = supported.find("|gles1|") != std::string::npos;
        extension.es2 = supported.find("|gles2|") != std::string::npos;
        if (extension.es1) {
            extension.es1_commands = names(body, true, false);
            es1.insert(extension.es1_commands.begin(), extension.es1_commands.end());
        }
        if (extension.es2) {
            extension.es2_commands = names(body, false, true);
            es2.insert(extension.es2_commands.begin(), extension.es2_commands.end());
        }
        if (extension.es1 || extension.es2) {
            g_extensions.push_back(extension);
        }
    }
    for (auto& [name, command] : all) {
        command.es = es1.count(name) != 0 || es2.count(name) != 0;
        command.es1_only = command.es && es2.count(name) == 0;
        command.core = core.count(name) != 0;
        if (command.es) {
            g_by_name[name] = static_cast<int>(g_commands.size());
            g_commands.push_back(command);
        }
    }
}

// ---- the driver -------------------------------------------------------------------

// One call as it reached the driver: a value per parameter, and the text a
// `const GLchar *` pointed at.
struct Arrived {
    int command = 0;
    std::vector<std::uint64_t> value;
    std::vector<std::string> text;
    std::uint32_t U(std::size_t i) const { return static_cast<std::uint32_t>(value[i]); }
    std::int64_t Size(std::size_t i) const { return static_cast<std::int64_t>(value[i]); }
    template <typename T>
    T* P(std::size_t i) const { return reinterpret_cast<T*>(value[i]); }
};

struct Buffer {
    std::vector<std::uint8_t> bytes;
    // While mapped: the driver's own copy, given back to the pool at the unmap.
    std::unique_ptr<std::vector<std::uint8_t>> view;
    std::int64_t offset = 0;
    std::uint32_t access = 0;
};

struct Upload {
    std::uint32_t format = 0;  // internal format
    std::vector<std::uint8_t> bytes;
};

struct Attribute3 {
    std::uint32_t buffer = 0;
    std::uint64_t pointer = 0;
};

struct Driver {
    int version = 32;  // of the ES 2+ context: 20, 30, 31, 32
    int client = 3;    // the current context: 1, 2 or 3
    std::string extensions;
    std::vector<int> compressed;  // GL_COMPRESSED_TEXTURE_FORMATS
    std::uint32_t error = 0;
    std::uint32_t raise = 0;  // what the next recorded call raises
    std::map<std::uint32_t, std::uint32_t> bound;  // target to buffer
    std::map<std::uint32_t, Buffer> buffers;
    std::map<std::uint32_t, std::uint32_t> arrays{{0, 0}};  // vertex array to element buffer
    std::uint32_t array = 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, Attribute3> attributes;
    std::map<std::uint32_t, int> store{{0x0cf5, 4}, {0x0d05, 4}};
    std::vector<Upload> uploads;
    bool keep_uploads = false;
    std::string source;  // the last glShaderSource
    std::vector<std::unique_ptr<std::vector<std::uint8_t>>> gone;  // views that are no longer mapped
    std::string broke;  // a rule the bridge broke
    std::uint64_t answer = 0;
};
Driver g;
std::vector<Arrived> g_arrived;
using Model = std::function<std::uint64_t(const Arrived&)>;
std::vector<Model> g_models;

void Raise(std::uint32_t error) {
    if (g.error == 0) {
        g.error = error;
    }
}

std::uint32_t Element() { return g.arrays[g.array]; }
std::uint32_t Bound(std::uint32_t target) { return target == 0x8893 ? Element() : g.bound[target]; }

std::uint64_t Enter(int index, const std::uint64_t* ints, const double* reals, const std::uint64_t* stack) {
    const Command& command = g_commands[static_cast<std::size_t>(index)];
    Arrived call;
    call.command = index;
    std::size_t next_int = 0;
    std::size_t next_real = 0;
    std::size_t next_stack = 0;
    for (const Param& param : command.params) {
        std::uint64_t value = 0;
        if (!param.pointer && (param.type == "GLfloat" || param.type == "GLclampf" || param.type == "GLdouble")) {
            if (next_real < 8) {
                std::memcpy(&value, &reals[next_real++], 8);
            } else {
                value = stack[next_stack++];
            }
        } else {
            value = next_int < 6 ? ints[next_int++] : stack[next_stack++];
        }
        call.value.push_back(value);
        call.text.push_back(param.text && value != 0 ? reinterpret_cast<const char*>(value) : "");
    }
    g_arrived.push_back(call);
    std::uint64_t result = g.answer;
    if (const Model& model = g_models[static_cast<std::size_t>(index)]) {
        result = model(call);
    }
    if (g.raise != 0) {
        Raise(g.raise);
        g.raise = 0;
    }
    return result;
}

// Stands for any GL function: on x86-64 whole numbers and pointers come in six
// registers, floats in eight others, and the rest on the stack.
template <int Index>
std::uint64_t Entry(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e,
                    std::uint64_t f, double p, double q, double r, double s, double t, double u, double v, double w,
                    std::uint64_t s0, std::uint64_t s1, std::uint64_t s2, std::uint64_t s3, std::uint64_t s4,
                    std::uint64_t s5, std::uint64_t s6, std::uint64_t s7, std::uint64_t s8, std::uint64_t s9) {
    const std::uint64_t ints[] = {a, b, c, d, e, f};
    const double reals[] = {p, q, r, s, t, u, v, w};
    const std::uint64_t stack[] = {s0, s1, s2, s3, s4, s5, s6, s7, s8, s9};
    return Enter(Index, ints, reals, stack);
}

constexpr int kEntries = 1400;
template <int... Index>
void* EntryAt(int index, std::integer_sequence<int, Index...>) {
    static void* const table[] = {reinterpret_cast<void*>(&Entry<Index>)...};
    return table[index];
}

// Which library has a name: an ES 1 call is in libGLESv1_CM.so alone, and
// eglGetProcAddress need not know a core one.
void* FindEntry(const char* name, bool es1_library, bool proc_address) {
    const auto found = g_by_name.find(name);
    if (found == g_by_name.end()) {
        return nullptr;
    }
    const Command& command = g_commands[static_cast<std::size_t>(found->second)];
    if (command.es1_only && !es1_library && !proc_address) {
        return nullptr;
    }
    return EntryAt(found->second, std::make_integer_sequence<int, kEntries>{});
}

char g_gles2_library;
char g_gles1_library;
char g_egl_library;

void* GetProcAddress(const char* name) { return FindEntry(name, false, true); }
void* GetCurrent() { return &g; }
unsigned int QueryContext(void*, void*, int name, int* value) {
    *value = g.client;
    return name == 0x3098 ? 1 : 0;
}

// A shader compiler, a texture unit and a buffer store, as far as the rules go.
void Unmap(std::uint32_t name, bool write_back) {
    Buffer& buffer = g.buffers[name];
    if (buffer.view == nullptr) {
        return;
    }
    if (write_back && (buffer.access & 0x12) == 0x02) {
        std::copy(buffer.view->begin(), buffer.view->end(), buffer.bytes.begin() + buffer.offset);
    }
    // Nobody may write here any more.
    std::fill(buffer.view->begin(), buffer.view->end(), std::uint8_t{0xee});
    g.gone.push_back(std::move(buffer.view));
}

std::uint64_t MapRange(std::uint32_t target, std::int64_t offset, std::int64_t length, std::uint32_t access) {
    const std::uint32_t name = Bound(target);
    const bool legal = (access & 3) != 0 && ((access & 1) == 0 || (access & 0x2c) == 0) &&
                       ((access & 0x10) == 0 || (access & 2) != 0);
    if (name == 0 || !legal || g.buffers[name].view != nullptr) {
        Raise(0x0502);
        return 0;
    }
    Buffer& buffer = g.buffers[name];
    if (offset < 0 || length <= 0 || offset + length > static_cast<std::int64_t>(buffer.bytes.size())) {
        Raise(0x0501);
        return 0;
    }
    buffer.view = std::make_unique<std::vector<std::uint8_t>>(buffer.bytes.begin() + offset, buffer.bytes.begin() + offset + length);
    if ((access & 0x0c) != 0) {
        std::fill(buffer.view->begin(), buffer.view->end(), std::uint8_t{0xdd});
    }
    buffer.offset = offset;
    buffer.access = access;
    return reinterpret_cast<std::uint64_t>(buffer.view->data());
}

template <typename T>
void GetValues(std::uint32_t name, T* out) {
    static const std::map<std::uint32_t, std::uint32_t> targets = {
        {0x8894, 0x8892}, {0x8895, 0x8893}, {0x88ed, 0x88eb}, {0x88ef, 0x88ec}, {0x8f36, 0x8f36}, {0x8f37, 0x8f37},
        {0x8c8f, 0x8c8e}, {0x8a28, 0x8a11}, {0x8f43, 0x8f3f}, {0x90ef, 0x90ee}, {0x90d3, 0x90d2}, {0x92c1, 0x92c0},
        {0x8c2a, 0x8c2a}};
    // A guest's 64-bit answer may lie on a 4-byte address, which arm64 stores to as well.
    const auto put = [&](std::int64_t value) {
        const T answer = sizeof(T) == 1 ? static_cast<T>(value != 0) : static_cast<T>(value);
        std::memcpy(out, &answer, sizeof(answer));
    };
    const bool es1 = g.client == 1;
    const bool es3 = !es1 && g.version >= 30;
    if (const auto target = targets.find(name); target != targets.end()) {
        if (name != 0x8894 && name != 0x8895 && !es3) {
            Raise(0x0500);
            return;
        }
        put(Bound(target->second));
    } else if (name == 0x0cf5 || name == 0x0d05) {
        put(g.store[name]);
    } else if (name == 0x0cf2 || name == 0x0cf3 || name == 0x0cf4 || name == 0x806d || name == 0x806e) {
        es3 ? put(g.store[name]) : Raise(0x0500);
    } else if (name == 0x85b5) {
        es1 ? Raise(0x0500) : put(g.array);
    } else if (name == 0x86a2) {
        put(static_cast<std::int64_t>(g.compressed.size()));
    } else if (name == 0x86a3) {
        for (const int format : g.compressed) {
            put(format);
            ++out;
        }
    } else if (name == 0x821b || name == 0x821c || name == 0x821d) {
        const std::int64_t extensions = std::count(g.extensions.begin(), g.extensions.end(), ' ') + 1;
        es3 ? put(name == 0x821b ? g.version / 10 : name == 0x821c ? g.version % 10 : extensions) : Raise(0x0500);
    } else {
        put(0);
    }
}

// What the driver takes from memory for `w` by `h` by `d` RGBA8 texels.
std::vector<std::uint8_t> TakeTexels(const std::uint8_t* from, std::int64_t w, std::int64_t h, std::int64_t d) {
    std::vector<std::uint8_t> out;
    const std::int64_t align = g.store[0x0cf5];
    const std::int64_t length = g.store[0x0cf2] != 0 ? g.store[0x0cf2] : w;
    const std::int64_t rows = d > 1 && g.store[0x806e] != 0 ? g.store[0x806e] : h;
    const std::int64_t stride = (length * 4 + align - 1) / align * align;
    for (std::int64_t z = 0; z < d; ++z) {
        for (std::int64_t y = 0; y < h; ++y) {
            const std::uint8_t* row = from + (z + (d > 1 ? g.store[0x806d] : 0)) * rows * stride +
                                      (y + g.store[0x0cf3]) * stride + g.store[0x0cf4] * 4;
            out.insert(out.end(), row, row + w * 4);
        }
    }
    return out;
}

// The bytes a pixel or image pointer stands for: in the bound buffer, or in
// memory.
const std::uint8_t* Source(std::uint64_t pointer) {
    const std::uint32_t name = g.client == 1 ? 0 : g.bound[0x88ec];
    return name != 0 ? g.buffers[name].bytes.data() + pointer : reinterpret_cast<const std::uint8_t*>(pointer);
}

void AddModels() {
    g_models.resize(g_commands.size());
    const auto add = [](std::vector<const char*> names, Model model) {
        for (const char* const name : names) {
            if (const auto found = g_by_name.find(name); found != g_by_name.end()) {
                g_models[static_cast<std::size_t>(found->second)] = model;
            }
        }
    };
    add({"glGetError"}, [](const Arrived&) -> std::uint64_t { return std::exchange(g.error, 0u); });
    add({"glGetString"}, [](const Arrived& a) -> std::uint64_t {
        static const std::string es1 = "OpenGL ES-CM 1.1 V@0615.0";
        static std::string es2;
        es2 = "OpenGL ES " + std::to_string(g.version / 10) + "." + std::to_string(g.version % 10) + " V@0615.0";
        switch (a.U(0)) {
            case 0x1f00: return reinterpret_cast<std::uint64_t>("Qualcomm");
            case 0x1f01: return reinterpret_cast<std::uint64_t>("Adreno (TM) 830");
            case 0x1f02: return reinterpret_cast<std::uint64_t>((g.client == 1 ? es1 : es2).c_str());
            case 0x1f03: return reinterpret_cast<std::uint64_t>(g.extensions.c_str());
            case 0x8b8c: return reinterpret_cast<std::uint64_t>("OpenGL ES GLSL ES 3.20");
            default: Raise(0x0500); return 0;
        }
    });
    add({"glGetIntegerv"}, [](const Arrived& a) -> std::uint64_t { GetValues(a.U(0), a.P<std::int32_t>(1)); return 0; });
    add({"glGetFloatv"}, [](const Arrived& a) -> std::uint64_t { GetValues(a.U(0), a.P<float>(1)); return 0; });
    add({"glGetBooleanv"}, [](const Arrived& a) -> std::uint64_t { GetValues(a.U(0), a.P<std::uint8_t>(1)); return 0; });
    add({"glGetInteger64v"}, [](const Arrived& a) -> std::uint64_t { GetValues(a.U(0), a.P<std::int64_t>(1)); return 0; });
    add({"glPixelStorei"}, [](const Arrived& a) -> std::uint64_t {
        if (a.U(0) == 0x0cf5 || a.U(0) == 0x0d05 || (g.client != 1 && g.version >= 30)) {
            g.store[a.U(0)] = static_cast<int>(a.U(1));
        } else {
            Raise(0x0500);
        }
        return 0;
    });
    // Buffers. A name given back is the next one handed out, as drivers do.
    add({"glGenBuffers"}, [](const Arrived& a) -> std::uint64_t {
        std::uint32_t name = 1;
        for (std::uint32_t i = 0; i < a.U(0); ++i) {
            while (g.buffers.count(name) != 0) {
                ++name;
            }
            g.buffers[name];
            a.P<std::uint32_t>(1)[i] = name;
        }
        return 0;
    });
    add({"glDeleteBuffers"}, [](const Arrived& a) -> std::uint64_t {
        for (std::uint32_t i = 0; i < a.U(0); ++i) {
            const std::uint32_t name = a.P<const std::uint32_t>(1)[i];
            if (name == 0 || g.buffers.count(name) == 0) {
                continue;
            }
            Unmap(name, false);
            g.buffers.erase(name);
            for (auto& [target, buffer] : g.bound) {
                buffer = buffer == name ? 0 : buffer;
            }
            if (g.arrays[g.array] == name) {
                g.arrays[g.array] = 0;
            }
        }
        return 0;
    });
    add({"glBindBuffer"}, [](const Arrived& a) -> std::uint64_t {
        if (a.U(1) != 0) {
            g.buffers[a.U(1)];
        }
        (a.U(0) == 0x8893 ? g.arrays[g.array] : g.bound[a.U(0)]) = a.U(1);
        return 0;
    });
    add({"glBufferData"}, [](const Arrived& a) -> std::uint64_t {
        const std::uint32_t name = Bound(a.U(0));
        if (name == 0) {
            Raise(0x0502);
            return 0;
        }
        Unmap(name, false);
        const auto* const from = a.P<const std::uint8_t>(2);
        std::vector<std::uint8_t>& bytes = g.buffers[name].bytes;
        bytes.assign(static_cast<std::size_t>(a.Size(1)), 0);
        if (from != nullptr) {
            std::memcpy(bytes.data(), from, bytes.size());
        }
        return 0;
    });
    add({"glMapBufferRange", "glMapBufferRangeEXT"}, [](const Arrived& a) -> std::uint64_t {
        return MapRange(a.U(0), a.Size(1), a.Size(2), a.U(3));
    });
    add({"glMapBufferOES"}, [](const Arrived& a) -> std::uint64_t {
        const std::uint32_t name = Bound(a.U(0));
        return MapRange(a.U(0), 0, name != 0 ? static_cast<std::int64_t>(g.buffers[name].bytes.size()) : 0, 2);
    });
    add({"glFlushMappedBufferRange", "glFlushMappedBufferRangeEXT"}, [](const Arrived& a) -> std::uint64_t {
        const std::uint32_t name = Bound(a.U(0));
        if (name == 0) {
            Raise(0x0502);
            return 0;
        }
        Buffer& buffer = g.buffers[name];
        if (buffer.view == nullptr || (buffer.access & 0x10) == 0) {
            Raise(0x0502);
        } else if (a.Size(1) < 0 || a.Size(2) < 0 || a.Size(1) + a.Size(2) > static_cast<std::int64_t>(buffer.view->size())) {
            Raise(0x0501);
        } else {
            std::copy_n(buffer.view->begin() + a.Size(1), a.Size(2), buffer.bytes.begin() + buffer.offset + a.Size(1));
        }
        return 0;
    });
    add({"glUnmapBuffer", "glUnmapBufferOES"}, [](const Arrived& a) -> std::uint64_t {
        const std::uint32_t name = Bound(a.U(0));
        if (name == 0 || g.buffers[name].view == nullptr) {
            Raise(0x0502);
            return 0;
        }
        Unmap(name, true);
        return 1;
    });
    add({"glGetBufferParameteriv"}, [](const Arrived& a) -> std::uint64_t {
        const std::uint32_t name = Bound(a.U(0));
        if (name == 0) {
            Raise(0x0502);
            return 0;
        }
        const Buffer& buffer = g.buffers[name];
        *a.P<std::int32_t>(2) = a.U(1) == 0x8764 ? static_cast<std::int32_t>(buffer.bytes.size()) : a.U(1) == 0x88bc ? buffer.view != nullptr : 0;
        return 0;
    });
    // Vertex arrays: the element buffer is the array's own.
    add({"glGenVertexArrays", "glGenVertexArraysOES"}, [](const Arrived& a) -> std::uint64_t {
        std::uint32_t name = 1;
        for (std::uint32_t i = 0; i < a.U(0); ++i) {
            while (g.arrays.count(name) != 0) {
                ++name;
            }
            g.arrays[name] = 0;
            a.P<std::uint32_t>(1)[i] = name;
        }
        return 0;
    });
    add({"glBindVertexArray", "glBindVertexArrayOES"}, [](const Arrived& a) -> std::uint64_t {
        g.arrays.count(a.U(0)) != 0 ? void(g.array = a.U(0)) : Raise(0x0502);
        return 0;
    });
    add({"glDeleteVertexArrays", "glDeleteVertexArraysOES"}, [](const Arrived& a) -> std::uint64_t {
        for (std::uint32_t i = 0; i < a.U(0); ++i) {
            const std::uint32_t name = a.P<const std::uint32_t>(1)[i];
            if (name != 0 && g.arrays.erase(name) != 0) {
                g.array = g.array == name ? 0 : g.array;
                std::erase_if(g.attributes, [name](const auto& entry) { return entry.first.first == name; });
            }
        }
        return 0;
    });
    add({"glVertexAttribPointer"}, [](const Arrived& a) -> std::uint64_t {
        g.attributes[{g.array, a.U(0)}] = {g.bound[0x8892], a.value[5]};
        return 0;
    });
    add({"glGetVertexAttribPointerv"}, [](const Arrived& a) -> std::uint64_t {
        *a.P<std::uint64_t>(2) = g.attributes[{g.array, a.U(0)}].pointer;
        return 0;
    });
    add({"glGetVertexAttribiv"}, [](const Arrived& a) -> std::uint64_t {
        *a.P<std::uint32_t>(2) = a.U(1) == 0x889f ? g.attributes[{g.array, a.U(0)}].buffer : 0;
        return 0;
    });
    add({"glShaderSource"}, [](const Arrived& a) -> std::uint64_t {
        g.source.clear();
        const auto* const parts = a.P<const char* const>(2);
        const auto* const lengths = a.P<const std::int32_t>(3);
        for (std::uint32_t i = 0; i < a.U(1); ++i) {
            g.source += lengths != nullptr && lengths[i] >= 0 ? std::string(parts[i], static_cast<std::size_t>(lengths[i])) : std::string(parts[i]);
        }
        return 0;
    });
    add({"glFenceSync"}, [](const Arrived&) -> std::uint64_t {
        static char fences[4096];
        static std::size_t next = 0;
        return reinterpret_cast<std::uint64_t>(&fences[next++ % sizeof fences]);
    });
    // Texture uploads, kept as the texels or blocks the driver would see.
    const auto texels = [](std::uint32_t format, std::uint64_t pointer, std::int64_t w, std::int64_t h, std::int64_t d) {
        if (g.keep_uploads) {
            g.uploads.push_back({format, pointer != 0 || g.bound[0x88ec] != 0 ? TakeTexels(Source(pointer), w, h, d) : std::vector<std::uint8_t>{}});
        }
        return std::uint64_t{0};
    };
    add({"glTexImage2D"}, [texels](const Arrived& a) { return texels(a.U(2), a.value[8], a.U(3), a.U(4), 1); });
    add({"glTexSubImage2D"}, [texels](const Arrived& a) { return texels(a.U(6), a.value[8], a.U(4), a.U(5), 1); });
    add({"glTexImage3D"}, [texels](const Arrived& a) { return texels(a.U(2), a.value[9], a.U(3), a.U(4), a.U(5)); });
    add({"glTexSubImage3D"}, [texels](const Arrived& a) { return texels(a.U(8), a.value[10], a.U(5), a.U(6), a.U(7)); });
    const auto blocks = [](std::uint32_t format, std::uint64_t pointer, std::uint32_t size) {
        if (g.keep_uploads) {
            const std::uint8_t* const from = Source(pointer);
            g.uploads.push_back({format, std::vector<std::uint8_t>(from, from + size)});
        }
        return std::uint64_t{0};
    };
    add({"glCompressedTexImage2D"}, [blocks](const Arrived& a) { return blocks(a.U(2), a.value[7], a.U(6)); });
    add({"glCompressedTexSubImage2D"}, [blocks](const Arrived& a) { return blocks(a.U(6), a.value[8], a.U(7)); });
    add({"glCompressedTexImage3D"}, [blocks](const Arrived& a) { return blocks(a.U(2), a.value[8], a.U(7)); });
    add({"glCompressedTexSubImage3D"}, [blocks](const Arrived& a) { return blocks(a.U(8), a.value[10], a.U(9)); });
}

}  // namespace

// The bridge opens the platform's GL libraries: those three are this file's.
// Hidden: only this program's own calls come here. ThreadSanitizer looks up
// the libc functions with dlsym before it can run instrumented code like this,
// and died in it before main.
extern "C" [[gnu::visibility("hidden")]] void* dlopen(const char* name, int flags) noexcept {
    const std::string_view wanted = name != nullptr ? name : "";
    if (wanted == "libGLESv2.so") {
        return &g_gles2_library;
    }
    if (wanted == "libGLESv1_CM.so") {
        return &g_gles1_library;
    }
    if (wanted == "libEGL.so") {
        return &g_egl_library;
    }
    using Open = void* (*)(const char*, int);
    static const auto next = reinterpret_cast<Open>(dlvsym(RTLD_NEXT, "dlopen", "GLIBC_2.34"));
    static const auto older = reinterpret_cast<Open>(dlvsym(RTLD_NEXT, "dlopen", "GLIBC_2.2.5"));
    return (next != nullptr ? next : older)(name, flags);
}

extern "C" [[gnu::visibility("hidden")]] void* dlsym(void* library, const char* name) noexcept {
    if (library == &g_gles2_library || library == &g_gles1_library) {
        return FindEntry(name, library == &g_gles1_library, false);
    }
    if (library == &g_egl_library) {
        const std::string_view wanted = name;
        return wanted == "eglGetProcAddress"                                           ? reinterpret_cast<void*>(&GetProcAddress)
               : wanted == "eglQueryContext"                                           ? reinterpret_cast<void*>(&QueryContext)
               : wanted == "eglGetCurrentDisplay" || wanted == "eglGetCurrentContext" ? reinterpret_cast<void*>(&GetCurrent)
                                                                                       : nullptr;
    }
    using Find = void* (*)(void*, const char*);
    static const auto next = reinterpret_cast<Find>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"));
    static const auto older = reinterpret_cast<Find>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5"));
    return (next != nullptr ? next : older)(library, name);
}

namespace {

// ---- the guest -------------------------------------------------------------------

constexpr std::uint32_t kStubs = 0x00e00000;
constexpr std::uint32_t kTrap = 0x00f00000;
constexpr std::uint32_t kStack = 0x00800000;
constexpr std::uint32_t kStackSize = 0x00040000;
// The guest's own memory; the page behind it is not mapped.
constexpr std::uint32_t kData = 0x03000000;
constexpr std::uint32_t kDataEnd = 0x03100000;

class Guest {
public:
    Guest() : arena_(0x0a000000), machine_(arena_), registry_(machine_, arena_, kStubs),
              memory_(arena_, 0x05000000, 0x09000000, 0x04000000, 0x04100000) {
        const std::uint32_t halt = 0xefffffffu;
        std::string error;
        bool ok = arena_.Ok() && arena_.Map(kTrap, 0x1000) && arena_.Map(kStack, kStackSize) && arena_.Map(kData, kDataEnd - kData);
        if (ok) {
            std::memcpy(arena_.Ptr(kTrap), &halt, 4);
            machine_.SetReturnTrap(kTrap);
            armbat::SetGuestMemory(&memory_);
            armbat::RegisterGlesFunctions(registry_);
#if HAS_ES3_CORE
            // As on the phone the core calls come before the generated ones,
            // which then add the extension names of the new core calls.
            armbat::RegisterGlesCoreForwardersForTest(registry_);
            armbat::RegisterGeneratedGlesFunctions(registry_);
#endif
            ok = registry_.Prepare(&error);
        }
        if (!ok) {
            std::printf("FAIL no guest: %s\n", error.c_str());
            std::exit(1);
        }
    }

    bool Has(const std::string& name) const { return registry_.Resolve(name) != 0; }

    std::uint32_t Call(const std::string& name, const std::vector<std::uint32_t>& words) {
        const std::uint32_t stub = registry_.Resolve(name);
        if (stub == 0) {
            g.broke = name + " is not served";
            return 0;
        }
        machine_.SetSp(kStack + kStackSize - 64);
        return machine_.CallFunction(stub, words);
    }

    std::uint8_t* At(std::uint32_t address) { return reinterpret_cast<std::uint8_t*>(arena_.Base()) + address; }
    std::uint32_t Word(std::uint32_t address) {
        std::uint32_t word = 0;
        std::memcpy(&word, At(address), 4);
        return word;
    }
    void SetWord(std::uint32_t address, std::uint32_t word) { std::memcpy(At(address), &word, 4); }
    std::string Text(std::uint32_t address) { return address != 0 ? reinterpret_cast<const char*>(At(address)) : "(null)"; }
    std::uint64_t Host(std::uint32_t address) { return reinterpret_cast<std::uint64_t>(At(address)); }
    std::uint32_t High() const { return machine_.Reg(1); }
    armbat::HleRegistry& Registry() { return registry_; }

private:
    armbat::GuestArena arena_;
    armbat::A32Machine machine_;
    armbat::HleRegistry registry_;
    armbat::GuestMemory memory_;
};
Guest* guest = nullptr;

std::string Hex(std::uint64_t value) {
    char text[32];
    std::snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

constexpr std::uint32_t kBufferTargets[] = {0x8892, 0x8893, 0x88eb, 0x88ec, 0x8a11, 0x8f36};

// Nothing bound, nothing left over: every buffer and array goes the way the
// guest lets go of it.
void Clean() {
    g.client = 3;
    g.raise = 0;
    g.keep_uploads = false;
    guest->Call("glBindVertexArrayOES", {0});
    for (const auto& [pname, value] : std::map<std::uint32_t, int>(g.store)) {
        guest->Call("glPixelStorei", {pname, pname == 0x0cf5 || pname == 0x0d05 ? 4u : 0u});
    }
    while (g.arrays.size() > 1) {
        guest->SetWord(kData, g.arrays.rbegin()->first);
        guest->Call("glDeleteVertexArraysOES", {1, kData});
    }
    while (!g.buffers.empty()) {
        guest->SetWord(kData, g.buffers.begin()->first);
        guest->Call("glDeleteBuffers", {1, kData});
    }
    for (const std::uint32_t target : kBufferTargets) {
        if (Bound(target) != 0) {
            guest->Call("glBindBuffer", {target, 0});
        }
    }
    while (guest->Call("glGetError", {}) != 0) {
    }
    g.gone.clear();
    g.attributes.clear();
    g.broke.clear();
    g_arrived.clear();
}

// ---- any call --------------------------------------------------------------------

// Calls a test of plain arguments can not judge: they hand back host pointers,
// take tables of pointers, or stand for another call. The other properties and
// the exact tests have them.
bool HasOwnRules(const Command& command) {
    static const std::set<std::string> names = {
        "glGetError", "glGetIntegerv", "glGetFloatv", "glGetBooleanv", "glGetInteger64v", "glShaderSource",
        "glGetVertexAttribPointerv", "glMapBufferRange", "glMapBufferRangeEXT", "glUnmapBuffer", "glUnmapBufferOES",
        "glMapBufferOES", "glFlushMappedBufferRange", "glFlushMappedBufferRangeEXT", "glFenceSync",
        "glFenceSyncAPPLE", "glDeleteSync", "glDeleteSyncAPPLE", "glObjectPtrLabel", "glObjectPtrLabelKHR",
        "glGetObjectPtrLabel", "glGetObjectPtrLabelKHR"};
    if (names.count(command.name) != 0 || command.result.find('*') != std::string::npos || command.result == "GLsync") {
        return true;
    }
    for (const Param& param : command.params) {
        // Pointers to pointers, EGL images, callbacks, client buffers.
        if (std::count(param.type.begin(), param.type.end(), '*') > 1 || param.type.find("GLeglImage") != std::string::npos ||
            param.type.find("GLDEBUGPROC") != std::string::npos || param.type.find("GLeglClientBuffer") != std::string::npos ||
            param.type.find("struct") != std::string::npos || param.type.find("GLVULKANPROC") != std::string::npos ||
            param.type.find("GLsync *") != std::string::npos) {
            return true;
        }
    }
    return false;
}

// The buffer target that turns this pointer into an offset, or 0.
std::uint32_t OffsetTarget(const Command& command, const Param& param) {
    const std::string& name = command.name;
    if (name.find("DrawElements") != std::string::npos || name.find("DrawRangeElements") != std::string::npos) {
        return param.name == "indices" ? 0x8893 : 0;
    }
    if (param.name == "pointer" && name.find("Pointer") != std::string::npos) {
        return 0x8892;
    }
    if (name.find("TexImage") != std::string::npos || name.find("TexSubImage") != std::string::npos) {
        return name.rfind("glCompressedTex", 0) == 0 || name.rfind("glTex", 0) == 0 ? 0x88ec : 0;
    }
    return name.rfind("glReadPixels", 0) == 0 || name.rfind("glReadnPixels", 0) == 0 ? 0x88eb : 0;
}

std::vector<int> g_plain;  // the commands AnyCall draws from

// A call reaches the driver under its own name or the name the registry says
// is the same call, and every argument is what the guest passed: a guest
// address as the host's, an offset as it is while a buffer is bound.
std::string AnyCall(prop::Random& random) {
    Clean();
    const Command& command = g_commands[static_cast<std::size_t>(random.Pick(g_plain))];
    std::map<std::uint32_t, std::uint32_t> bound;
    for (const std::uint32_t target : {0x8892u, 0x8893u, 0x88ebu, 0x88ecu}) {
        if (random.Chance(40)) {
            bound[target] = 1 + random.Below(3);
            guest->Call("glBindBuffer", {target, bound[target]});
        }
    }
    std::vector<std::uint32_t> words;
    std::vector<std::uint64_t> want;
    std::vector<std::string> text;
    std::uint32_t memory = kData + 0x1000;
    for (const Param& param : command.params) {
        std::uint32_t word = random.Word();
        std::uint64_t expected = 0;
        std::string expected_text;
        if (param.pointer) {
            const std::uint32_t target = OffsetTarget(command, param);
            const bool offset = (target != 0 && bound[target] != 0) || param.name == "indirect";
            word = offset ? random.Below(0x10000) : memory + 4 * random.Below(64);
            memory += 0x10000;
            expected = offset ? word : guest->Host(word);
            if (param.text) {
                expected_text = "name" + std::to_string(random.Below(1000));
                std::memcpy(guest->At(word), expected_text.c_str(), expected_text.size() + 1);
            } else if (!offset) {
                std::memset(guest->At(word), 0, 256);
            }
        } else if (param.type == "GLsizei" || param.name == "first") {
            word = random.Below(9);  // counts under zero are left to the exact tests
            expected = word;
        } else if (param.type == "GLintptr" || param.type == "GLsizeiptr" || param.type == "GLintptrARB" || param.type == "GLsizeiptrARB") {
            word = random.Below(4096);
            expected = word;
        } else if (param.type == "GLsync") {
            word = guest->Call("glFenceSync", {0x9117, 0});
            expected = 0;
        } else if (param.type.find("64") != std::string::npos || param.type == "GLdouble") {
            const std::uint32_t high = random.Word();
            words.resize((words.size() + 1) / 2 * 2, 0xabababab);  // an even word
            words.push_back(word);
            expected = (static_cast<std::uint64_t>(high) << 32) | word;
            word = high;
        } else if (param.type == "GLboolean") {
            word = random.Below(2);
            expected = word;
        } else {
            word = param.type == "GLuint" && word == 0 ? 1 : word;  // name 0 is no object
            expected = word;
        }
        words.push_back(word);
        want.push_back(expected);
        text.push_back(expected_text);
    }
    g_arrived.clear();
    const bool truth = command.result == "GLboolean";
    g.answer = truth ? random.Below(2) : (random.Next() | 1);
    const std::uint32_t result = guest->Call(command.name, words);
    const std::uint32_t high = guest->High();
    // One call under two names: the registry's alias, or an extension's name
    // for what became core. An ES 1 call stands for no other: glGenFramebuffers
    // is not glGenFramebuffersOES.
    const auto alias = [](const std::string& name) {
        const Command& one = g_commands[static_cast<std::size_t>(g_by_name.at(name))];
        std::string plain = name;
        for (const std::string_view maker : {"OES", "EXT", "KHR", "ANGLE", "APPLE", "NV", "QCOM"}) {
            if (name.ends_with(maker)) {
                plain = name.substr(0, name.size() - maker.size());
            }
        }
        const auto core = g_by_name.find(plain);
        return !one.alias.empty()                                      ? one.alias
               : one.es1_only || core == g_by_name.end()               ? name
               : g_commands[static_cast<std::size_t>(core->second)].params.size() == one.params.size() ? plain
                                                                                                       : name;
    };
    const Arrived* arrived = nullptr;
    for (const Arrived& call : g_arrived) {
        const std::string& name = g_commands[static_cast<std::size_t>(call.command)].name;
        if (arrived == nullptr && (name == command.name || alias(name) == alias(command.name))) {
            arrived = &call;
        }
    }
    std::string what = command.name + "(";
    for (const std::uint32_t word : words) {
        what += (what.back() == '(' ? "" : ", ") + Hex(word);
    }
    what += ")";
    if (arrived == nullptr) {
        std::string instead;
        for (const Arrived& call : g_arrived) {
            instead += " " + g_commands[static_cast<std::size_t>(call.command)].name;
        }
        return what + " did not reach the driver, which saw:" + instead;
    }
    for (std::size_t i = 0; i < want.size() && i < arrived->value.size(); ++i) {
        const Param& param = command.params[i];
        const std::uint64_t mask = param.type == "GLboolean" || param.type == "GLubyte" || param.type == "GLbyte" ? 0xff
                                   : param.type == "GLshort" || param.type == "GLushort" || param.type == "GLhalfNV" ? 0xffff
                                   : param.pointer || param.type.find("ptr") != std::string::npos || param.type.find("64") != std::string::npos || param.type == "GLdouble" ? ~0ull
                                                                                                                            : 0xffffffffu;
        const bool same = param.text              ? arrived->text[i] == text[i]
                          : param.type == "GLsync" ? arrived->value[i] != 0
                                                   : (arrived->value[i] & mask) == (want[i] & mask);
        if (!same) {
            return what + ": the driver got " + param.name + " = " + (param.text ? arrived->text[i] : Hex(arrived->value[i] & mask)) +
                   ", not " + (param.text ? text[i] : Hex(want[i] & mask));
        }
    }
    const bool wide = command.result.find("64") != std::string::npos;
    if (command.result != "void" && !g_models[static_cast<std::size_t>(arrived->command)] &&
        (result != static_cast<std::uint32_t>(g.answer) || (wide && high != static_cast<std::uint32_t>(g.answer >> 32)))) {
        return what + " returned " + Hex(result) + ", not " + Hex(g.answer);
    }
    return "";
}

// ---- buffers and vertex arrays -----------------------------------------------------

// What the guest knows of one of its buffers: the bytes GL says it holds (-1
// where they are undefined) and the map it has open.
struct Known {
    std::vector<int> bytes;
    std::uint32_t pointer = 0;
    std::uint32_t offset = 0;
    std::uint32_t access = 0;
    std::vector<int> view;
    std::vector<bool> written;
};

// Any order of binds, uploads, maps, draws and deletes: the driver is given an
// offset exactly while the current vertex array has an element buffer, and a
// buffer holds what the guest wrote through its maps and nothing else.
std::string BuffersAndArrays(prop::Random& random) {
    Clean();
    std::map<std::uint32_t, Known> known;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> pointers;  // array and index
    std::string log;
    const auto pick = [&](const auto& from) {
        auto at = from.begin();
        std::advance(at, random.Below(static_cast<std::uint32_t>(from.size())));
        return at->first;
    };
    const auto check = [&](std::uint32_t name) -> std::string {
        const std::vector<std::uint8_t>& bytes = g.buffers[name].bytes;
        const Known& want = known[name];
        for (std::size_t i = 0; i < want.bytes.size(); ++i) {
            if (want.bytes[i] >= 0 && (i >= bytes.size() || bytes[i] != want.bytes[i])) {
                return "buffer " + std::to_string(name) + " holds the wrong byte at " + std::to_string(i);
            }
        }
        return "";
    };
    for (int step = 0; step < 40; ++step) {
        std::string broke;
        const std::uint32_t kind = random.Below(17);
        const std::uint32_t target = kBufferTargets[random.Below(std::size(kBufferTargets))];
        const std::uint32_t name = g.buffers.empty() ? 0 : pick(g.buffers);
        const bool mapped = name != 0 && known[name].pointer != 0;
        const std::string n = std::to_string(name);
        if (kind == 0 || name == 0) {
            guest->Call("glGenBuffers", {1, kData});
            log += " gen-buffer";
        } else if (kind == 1) {
            guest->Call(random.Chance(50) || !guest->Has("glGenVertexArrays") ? "glGenVertexArraysOES" : "glGenVertexArrays", {1, kData});
            log += " gen-array";
        } else if (kind == 2 || kind == 3) {
            const std::uint32_t array = pick(g.arrays);
            guest->Call("glBindVertexArray", {array});
            log += " array:" + std::to_string(array);
        } else if (kind == 4 && random.Chance(50)) {
            const std::uint32_t array = pick(g.arrays);
            guest->SetWord(kData, array);
            guest->Call("glDeleteVertexArrays", {1, kData});
            if (array != 0) {
                std::erase_if(pointers, [array](const auto& entry) { return entry.first.first == array; });
            }
            log += " delete-array:" + std::to_string(array);
        } else if (kind == 5 || kind == 6) {
            const std::uint32_t any = random.Chance(30) ? 0 : name;
            guest->Call("glBindBuffer", {target, any});
            log += " bind:" + Hex(target) + "=" + std::to_string(any);
        } else if (kind == 7 && random.Chance(40)) {
            guest->SetWord(kData, name);
            guest->Call("glDeleteBuffers", {1, kData});
            known.erase(name);
            log += " delete:" + n;
        } else if (kind == 8 || (kind == 9 && known[name].bytes.empty())) {
            const std::uint32_t size = 1 + random.Below(64);
            const bool data = random.Chance(70);
            known[name] = Known{};
            for (std::uint32_t i = 0; i < size; ++i) {
                const auto byte = static_cast<std::uint8_t>(random.Next());
                *guest->At(kData + 64 + i) = byte;
                known[name].bytes.push_back(data ? byte : -1);
            }
            guest->Call("glBindBuffer", {target, name});
            guest->Call("glBufferData", {target, size, data ? kData + 64 : 0, 0x88e4});
            broke = check(name);
            log += " data:" + n + "[" + std::to_string(size) + "]";
        } else if (kind == 9 || kind == 10) {
            Known& one = known[name];
            if (mapped || one.bytes.empty()) {
                continue;
            }
            guest->Call("glBindBuffer", {target, name});
            one.offset = random.Below(static_cast<std::uint32_t>(one.bytes.size()));
            std::uint32_t length = 1 + random.Below(static_cast<std::uint32_t>(one.bytes.size()) - one.offset);
            one.access = random.Pick<std::uint32_t>({1, 2, 2, 3, 3 | 0x10, 2 | 0x10, 2 | 4, 2 | 8, 2 | 0x20, 2 | 4 | 0x10, 2 | 4 | 0x20});
            if (random.Chance(25)) {
                one.offset = 0;
                length = static_cast<std::uint32_t>(one.bytes.size());
                one.access = 2;
                one.pointer = guest->Call("glMapBufferOES", {target, 0x88b9});
            } else {
                one.pointer = guest->Call("glMapBufferRange", {target, one.offset, length, one.access});
            }
            log += " map:" + n + "+" + std::to_string(one.offset) + "," + std::to_string(length) + "/" + Hex(one.access);
            if (one.pointer == 0) {
                broke = "the map gave no pointer";
            } else {
                if ((one.access & 8) != 0) {
                    std::fill(one.bytes.begin(), one.bytes.end(), -1);
                } else if ((one.access & 4) != 0) {
                    std::fill_n(one.bytes.begin() + one.offset, length, -1);
                }
                one.view.assign(one.bytes.begin() + one.offset, one.bytes.begin() + one.offset + length);
                one.written.assign(length, false);
                for (std::uint32_t i = 0; i < length && (one.access & 1) != 0; ++i) {
                    if (one.view[i] >= 0 && *guest->At(one.pointer + i) != one.view[i]) {
                        broke = "the map does not show byte " + std::to_string(i);
                    }
                }
                guest->Call("glGetBufferPointerv", {target, 0x88bd, kData});
                if (broke.empty() && guest->Word(kData) != one.pointer) {
                    broke = "glGetBufferPointerv answers " + Hex(guest->Word(kData)) + ", not " + Hex(one.pointer);
                }
            }
        } else if (kind == 11 && mapped && (known[name].access & 2) != 0) {
            Known& one = known[name];
            const std::uint32_t from = random.Below(static_cast<std::uint32_t>(one.view.size()));
            const std::uint32_t length = 1 + random.Below(static_cast<std::uint32_t>(one.view.size()) - from);
            for (std::uint32_t i = from; i < from + length; ++i) {
                one.view[i] = static_cast<std::uint8_t>(random.Next());
                one.written[i] = true;
                *guest->At(one.pointer + i) = static_cast<std::uint8_t>(one.view[i]);
            }
            log += " write:" + n + "+" + std::to_string(from) + "," + std::to_string(length);
            if ((one.access & 0x10) != 0 && random.Chance(70)) {
                guest->Call("glBindBuffer", {target, name});
                guest->Call("glFlushMappedBufferRange", {target, from, length});
                for (std::uint32_t i = from; i < from + length; ++i) {
                    one.bytes[one.offset + i] = one.view[i];
                    one.written[i] = false;
                }
                log += " flush";
                broke = check(name);
            }
        } else if (kind == 12 && mapped) {
            Known& one = known[name];
            guest->Call("glBindBuffer", {target, name});
            const std::uint32_t kept = guest->Call(random.Chance(30) ? "glUnmapBufferOES" : "glUnmapBuffer", {target});
            for (std::size_t i = 0; i < one.view.size(); ++i) {
                // Written and never flushed: undefined.
                if (one.written[i]) {
                    one.bytes[one.offset + i] = (one.access & 0x10) != 0 ? -1 : one.view[i];
                }
            }
            // A game that writes on dies there, and the report names the buffer.
            char was[128] = "";
            const std::uint32_t late = one.pointer + random.Below(static_cast<std::uint32_t>(one.view.size()));
            const bool named = armbat::DescribeReturnedGlBuffer(late, was, sizeof(was));
            one.pointer = 0;
            log += " unmap:" + n;
            broke = kept == 1 ? check(name) : "the unmap returned " + std::to_string(kept);
            if (broke.empty() && (!named || std::string(was).find("GL buffer " + n + " (") == std::string::npos)) {
                broke = "the copy given back is said to be \"" + std::string(was) + "\"";
            }
            if (broke.empty() && armbat::DescribeReturnedGlBuffer(kData, was, sizeof(was))) {
                broke = "memory that never was a copy is said to be one";
            }
            guest->Call("glGetBufferPointerv", {target, 0x88bd, kData});
            if (broke.empty() && guest->Word(kData) != 0) {
                broke = "glGetBufferPointerv still answers a pointer";
            }
        } else if (kind == 13) {
            const std::uint32_t index = random.Below(4);
            const std::uint32_t pointer = kData + 0x100 + random.Below(64);
            guest->Call("glVertexAttribPointer", {index, 4, 0x1406, 0, 16, pointer});
            const Attribute3& got = g.attributes[{g.array, index}];
            pointers[{g.array, index}] = pointer;
            log += " attribute:" + std::to_string(index);
            if (got.pointer != (g.bound[0x8892] != 0 ? pointer : guest->Host(pointer))) {
                broke = "attribute " + std::to_string(index) + " points at " + Hex(got.pointer);
            }
        } else if (kind == 14) {
            const std::uint32_t index = random.Below(4);
            guest->Call("glGetVertexAttribPointerv", {index, 0x8645, kData});
            const auto set = pointers.find({g.array, index});
            const std::uint32_t want = set != pointers.end() ? set->second : 0;
            if (guest->Word(kData) != want) {
                broke = "attribute " + std::to_string(index) + " is said to be at " + Hex(guest->Word(kData)) + ", not " + Hex(want);
            }
            log += " get-attribute:" + std::to_string(index);
        } else if (kind == 15) {
            guest->Call("glBindBuffer", {target, name});
            guest->Call("glGetBufferPointerv", {target, 0x88bd, kData});
            log += " get-pointer:" + n;
            if (guest->Word(kData) != known[name].pointer) {
                broke = "glGetBufferPointerv answers " + Hex(guest->Word(kData)) + ", not " + Hex(known[name].pointer);
            }
        } else {
            const std::uint32_t pointer = kData + 0x100 + random.Below(64);
            g_arrived.clear();
            guest->Call("glDrawElements", {4, 3, 0x1401, pointer});
            const std::uint64_t want = Element() != 0 ? pointer : guest->Host(pointer);
            log += " draw";
            std::uint64_t got = 0;
            for (const Arrived& call : g_arrived) {
                got = g_commands[static_cast<std::size_t>(call.command)].name == "glDrawElements" ? call.value[3] : got;
            }
            if (got != want) {
                broke = "glDrawElements(" + Hex(pointer) + ") went out with " + Hex(got) + ", not " + Hex(want);
            }
        }
        for (const auto& view : g.gone) {
            if (std::count(view->begin(), view->end(), std::uint8_t{0xee}) != static_cast<std::ptrdiff_t>(view->size())) {
                broke = "a map the driver had closed was written";
            }
        }
        if (broke.empty()) {
            broke = g.broke;
        }
        if (const std::uint32_t error = guest->Call("glGetError", {}); broke.empty() && error != 0) {
            broke = "GL error " + Hex(error);
        }
        if (!broke.empty()) {
            return broke + ", after" + log;
        }
    }
    return "";
}

// ---- errors ----------------------------------------------------------------------

// The guest's glGetError gives an error its calls raised, never hides that
// there was one, and never makes one up.
std::string Errors(prop::Random& random) {
    Clean();
    static const std::vector<std::string> kCalls = {"glEnable", "glActiveTexture", "glUseProgram", "glCullFace", "glDepthFunc",
                                                    "glLineWidth", "glFrontFace", "glClear", "glStencilMask", "glDisable"};
    std::vector<std::uint32_t> raised;  // not read yet
    std::string log;
    for (int step = 0; step < 60; ++step) {
        const std::uint32_t kind = random.Below(10);
        if (kind < 6) {
            const std::string name = random.Pick(kCalls);
            // Among the busy calls one the bridge no longer looks after.
            const std::uint32_t repeat = random.Chance(10) ? 70 : 1;
            for (std::uint32_t i = 0; i < repeat; ++i) {
                guest->Call(name, {1});
            }
            if (random.Chance(40)) {
                g.raise = random.Pick<std::uint32_t>({0x0500, 0x0501, 0x0502, 0x0505, 0x0506});
                raised.push_back(g.raise);
                guest->Call(name, {1});
                log += " " + name + "!" + Hex(raised.back());
            } else {
                log += " " + name;
            }
        } else if (kind == 6) {
            const std::uint32_t result = guest->Call("armbat_gl_unresolved", {1, 2, 3, 4});
            raised.push_back(0x0502);
            log += " unresolved";
            if (result != 0) {
                return "a call the bridge does not have returned " + Hex(result) + ", after" + log;
            }
        } else {
            const std::uint32_t error = guest->Call("glGetError", {});
            log += " get-error=" + Hex(error);
            if (raised.empty() ? error != 0 : std::count(raised.begin(), raised.end(), error) == 0) {
                return "glGetError answered " + Hex(error) + ", after" + log;
            }
            // A driver may keep more than one.
            for (int more = 0; more < 3; ++more) {
                const std::uint32_t next = guest->Call("glGetError", {});
                if (next != 0 && std::count(raised.begin(), raised.end(), next) == 0) {
                    return "glGetError made up " + Hex(next) + ", after" + log;
                }
            }
            raised.clear();
        }
    }
    return "";
}

// ---- pixels ----------------------------------------------------------------------

// An image whose pixels are all in mapped memory is uploaded or read back,
// wherever in the texture it goes and wherever in memory it ends.
std::string ImagesReach(prop::Random& random) {
    Clean();
    struct Layout {
        std::uint32_t format;
        std::uint32_t type;
        std::uint32_t size;
    };
    const Layout layout = random.Pick<Layout>({{0x1908, 0x1401, 4}, {0x1907, 0x1401, 3}, {0x190a, 0x1401, 2}, {0x1909, 0x1401, 1},
                                               {0x1906, 0x1401, 1}, {0x1907, 0x8363, 2}, {0x1908, 0x8033, 2}, {0x1908, 0x1406, 16},
                                               {0x1907, 0x8d61, 6}});
    const std::uint32_t alignment = 1u << random.Below(4);
    const std::uint32_t width = 1 + random.Below(9);
    const std::uint32_t height = 1 + random.Below(9);
    const std::uint32_t kind = random.Below(5);
    const std::uint32_t depth = kind == 2 || kind == 3 ? 1 + random.Below(3) : 1;
    const std::uint32_t x = random.Below(2000);
    const std::uint32_t y = random.Below(2000);
    const std::uint32_t row = (width * layout.size + alignment - 1) / alignment * alignment;
    // GL reads to the last pixel and no further.
    const std::uint32_t length = row * (height * depth - 1) + width * layout.size;
    const std::uint32_t pixels = kDataEnd - length - (random.Chance(50) ? 0 : random.Below(64));
    guest->Call("glPixelStorei", {kind == 4 ? 0x0d05u : 0x0cf5u, alignment});
    const std::uint32_t f = layout.format;
    const std::uint32_t t = layout.type;
    const std::vector<std::pair<std::string, std::vector<std::uint32_t>>> calls = {
        {"glTexImage2D", {0x0de1, 0, f, width, height, 0, f, t, pixels}},
        {"glTexSubImage2D", {0x0de1, 0, x, y, width, height, f, t, pixels}},
        {"glTexImage3D", {0x806f, 0, f, width, height, depth, 0, f, t, pixels}},
        {"glTexSubImage3D", {0x806f, 0, x, y, 0, width, height, depth, f, t, pixels}},
        {"glReadPixels", {x, y, width, height, f, t, pixels}},
    };
    const auto& [name, words] = calls[kind];
    g_arrived.clear();
    guest->Call(name, words);
    for (const Arrived& call : g_arrived) {
        if (g_commands[static_cast<std::size_t>(call.command)].name == name) {
            return "";
        }
    }
    return name + " of " + std::to_string(width) + "x" + std::to_string(height) + "x" + std::to_string(depth) + " pixels of " +
           std::to_string(layout.size) + " bytes, rows aligned to " + std::to_string(alignment) + ", at " + std::to_string(x) + "," +
           std::to_string(y) + ", ending " + std::to_string(kDataEnd - pixels - length) + " bytes before the end of memory, was dropped";
}

// ---- shader sources --------------------------------------------------------------

// The driver compiles all the pieces a guest hands over, in order, whatever
// their number and whether their lengths are given.
std::string ShaderSources(prop::Random& random) {
    Clean();
    const std::uint32_t count = random.Chance(50) ? 1 + random.Below(8) : 1 + random.Below(300);
    const bool lengths = random.Chance(60);
    const std::uint32_t table = kData + 0x100;
    const std::uint32_t sizes = kData + 0x1000;
    std::uint32_t at = kData + 0x2000;
    std::string want;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::string piece;
        const std::uint32_t length = random.Below(20);
        for (std::uint32_t c = 0; c < length; ++c) {
            piece += static_cast<char>("abcxyz01 \n;"[random.Below(11)]);
        }
        guest->SetWord(table + i * 4, at);
        std::memcpy(guest->At(at), piece.c_str(), piece.size() + 1);
        const std::uint32_t style = random.Below(4);
        if (lengths && style < 2) {
            // A counted piece need not end in a zero.
            *guest->At(at + length) = 'Q';
            guest->SetWord(sizes + i * 4, length);
        } else {
            guest->SetWord(sizes + i * 4, 0u - 1 - style);
        }
        at += length + 1;
        want += piece;
    }
    g.source = "(never set)";
    guest->Call("glShaderSource", {5, count, table, lengths ? sizes : 0});
    if (g.source != want) {
        return std::to_string(count) + " pieces" + (lengths ? " with lengths" : "") + ", " + std::to_string(want.size()) +
               " bytes in all: the driver compiled " + std::to_string(g.source.size());
    }
    return "";
}

// ---- one driver after another ------------------------------------------------------

// The bridge asks a driver once what it is, so each driver gets a process.
std::string InAProcess(const std::function<std::string()>& body) {
    int pipes[2];
    if (pipe(pipes) != 0) {
        return "no pipe";
    }
    const pid_t child = fork();
    if (child == 0) {
        const std::string broke = body();
        const ssize_t wrote = write(pipes[1], broke.data(), broke.size());
        _exit(wrote == static_cast<ssize_t>(broke.size()) ? 0 : 1);
    }
    close(pipes[1]);
    std::string broke;
    char part[4096];
    for (ssize_t n = 0; (n = read(pipes[0], part, sizeof part)) > 0;) {
        broke.append(part, static_cast<std::size_t>(n));
    }
    close(pipes[0]);
    int status = 0;
    waitpid(child, &status, 0);
    return status == 0 ? broke : broke + " (the process died, status " + Hex(static_cast<std::uint64_t>(status)) + ")";
}

std::vector<std::string> Split(const std::string& list) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < list.size()) {
        const std::size_t end = std::min(list.find(' ', start), list.size());
        if (end > start) {
            out.push_back(list.substr(start, end - start));
        }
        start = end + 1;
    }
    return out;
}

constexpr const char* kFamilies[] = {
    "GL_IMG_texture_compression_pvrtc", "GL_EXT_pvrtc_sRGB", "GL_AMD_compressed_ATC_texture", "GL_ATI_texture_compression_atitc",
    "GL_EXT_texture_compression_s3tc", "GL_NV_texture_compression_s3tc", "GL_EXT_texture_compression_dxt1",
    "GL_EXT_texture_compression_s3tc_srgb", "GL_NV_sRGB_formats", "GL_OES_compressed_ETC1_RGB8_texture"};

// Every way of asking what the driver can do gives one answer, an extension is
// offered only when all its calls are served, and an answer stays where it was.
std::string DriverAnswers(prop::Random& random) {
    g.version = random.Pick<int>({20, 30, 31, 32, 32});
    static const std::vector<std::string> kNeverOffered = {"GL_EXT_buffer_storage", "GL_EXT_memory_object", "GL_EXT_memory_object_fd",
                                                           "GL_EXT_semaphore", "GL_EXT_semaphore_fd", "GL_EXT_external_buffer",
                                                           "GL_ARMBAT_not_in_the_registry"};
    std::set<std::string> list = {"GL_OES_packed_depth_stencil"};
    for (const Extension& extension : g_extensions) {
        if (random.Chance(30)) {
            list.insert(extension.name);
        }
    }
    for (const std::string& name : kNeverOffered) {
        if (random.Chance(50)) {
            list.insert(name);
        }
    }
    g.extensions.clear();
    for (const std::string& name : list) {
        g.extensions += name + " ";
    }
    const std::uint32_t formats = random.Chance(20) ? 0 : random.Below(60);
    for (std::uint32_t i = 0; i < formats; ++i) {
        g.compressed.push_back(static_cast<int>(0x9000 + random.Below(0x1000)));
    }
    struct Pointer {
        std::uint32_t address;
        std::string text;
        int client;
    };
    std::map<std::pair<int, std::uint32_t>, Pointer> kept;  // by context kind and name
    const std::uint32_t out = kData + 0x800;
    for (int step = 0; step < 12; ++step) {
        g.client = random.Pick<int>({1, 2, 3});
        const bool es1 = g.client == 1;
        const std::string context = "ES " + std::to_string(es1 ? 1 : 2) + " context: ";
        for (const std::uint32_t name : {0x1f02u, 0x1f03u, 0x1f00u}) {
            const std::uint32_t address = guest->Call("glGetString", {name});
            kept.try_emplace({es1 ? 1 : 2, name}, Pointer{address, guest->Text(address), g.client});
        }
        for (const auto& [key, pointer] : kept) {
            if (guest->Text(pointer.address) != pointer.text) {
                return context + "the string " + Hex(key.second) + " an ES " + std::to_string(key.first) + " context was given turned into " +
                       guest->Text(pointer.address).substr(0, 60);
            }
        }
        const std::string version = kept.at({es1 ? 1 : 2, 0x1f02}).text;
        const std::vector<std::string> offered = Split(kept.at({es1 ? 1 : 2, 0x1f03}).text);
        for (const std::string& name : offered) {
            const auto extension = std::find_if(g_extensions.begin(), g_extensions.end(), [&](const Extension& one) { return one.name == name; });
            const bool etc1 = name == "GL_OES_compressed_ETC1_RGB8_texture" && !es1 && g.version >= 30;
            if (list.count(name) == 0 && !etc1) {
                return context + "offers " + name + ", which the driver does not have";
            }
            if (extension == g_extensions.end() || std::count(kNeverOffered.begin(), kNeverOffered.end(), name) != 0) {
                return context + "offers " + name;
            }
            for (const std::string& command : es1 ? extension->es1_commands : extension->es2_commands) {
                if (!guest->Has(command)) {
                    return context + "offers " + name + " without " + command;
                }
            }
        }
        if (std::count(offered.begin(), offered.end(), "GL_OES_packed_depth_stencil") == 0) {
            return context + "hides GL_OES_packed_depth_stencil";
        }
        // The number of formats, then the list, in every type there is.
        const std::vector<std::string> getters = guest->Has("glGetInteger64v")
                                                     ? std::vector<std::string>{"glGetIntegerv", "glGetFloatv", "glGetBooleanv", "glGetInteger64v"}
                                                     : std::vector<std::string>{"glGetIntegerv", "glGetFloatv", "glGetBooleanv"};
        const auto value = [&](const std::string& getter, std::uint32_t name) -> double {
            std::memset(guest->At(out), 0x77, 8);
            guest->Call(getter, {name, out});
            if (getter == "glGetFloatv") {
                float real = 0;
                std::memcpy(&real, guest->At(out), 4);
                return real;
            }
            std::int64_t wide = 0;
            std::memcpy(&wide, guest->At(out), 8);
            return static_cast<double>(getter == "glGetBooleanv" ? *guest->At(out) : getter == "glGetInteger64v" ? wide : static_cast<std::int32_t>(wide));
        };
        if (!es1) {
            const auto digit = static_cast<std::size_t>(std::strlen("OpenGL ES "));
            const int major = version[digit] - '0';
            const int minor = version[digit + 2] - '0';
            if (version.rfind("OpenGL ES ", 0) != 0 || major < 2 || major > 3) {
                return context + "GL_VERSION is " + version;
            }
            const std::string language = guest->Text(guest->Call("glGetString", {0x8b8c}));
            if (language.find(major == 3 ? "ES 3." + std::to_string(minor) + "0" : "ES 1.00") == std::string::npos) {
                return context + "GL_VERSION is " + version + " and the shading language " + language;
            }
            for (const std::string& getter : getters) {
                const bool truth = getter == "glGetBooleanv";
                const auto same = [truth](double got, double want) { return truth ? (got != 0) == (want != 0) : got == want; };
                if (!same(value(getter, 0x821b), major) || !same(value(getter, 0x821c), minor)) {
                    return context + getter + " does not say " + version;
                }
                if (const double count = value(getter, 0x821d); !same(count, static_cast<double>(offered.size()))) {
                    return context + getter + " counts " + std::to_string(count) + " extensions, the list has " + std::to_string(offered.size());
                }
            }
            for (std::uint32_t i = 0; i <= offered.size(); ++i) {
                const std::string name = guest->Text(guest->Call("glGetStringi", {0x1f03, i}));
                if (name != (i < offered.size() ? offered[i] : "(null)")) {
                    return context + "extension " + std::to_string(i) + " is " + name;
                }
            }
            if (guest->Call("glGetError", {}) != 0x0501) {
                return context + "no error for an extension past the last";
            }
        } else if (version != "OpenGL ES-CM 1.1") {
            return context + "GL_VERSION is " + version;
        }
        const std::string getter = random.Pick(getters);
        const auto count = static_cast<std::uint32_t>(value("glGetIntegerv", 0x86a2));
        const std::uint32_t size = getter == "glGetBooleanv" ? 1 : getter == "glGetInteger64v" ? 8 : 4;
        // A table just long enough, and the end of memory right behind it.
        const std::uint32_t table = kDataEnd - count * size;
        if (count < formats) {
            return context + std::to_string(count) + " compressed formats, the driver has " + std::to_string(formats);
        }
        if (count != 0) {
            std::memset(guest->At(table) - 8, 0x55, count * size + 8);
            guest->Call(getter, {0x86a3, table});
            for (std::uint32_t i = 0; i < count; ++i) {
                double got = 0;
                std::int64_t wide = 0;
                float real = 0;
                std::memcpy(size == 4 && getter == "glGetFloatv" ? static_cast<void*>(&real) : &wide, guest->At(table + i * size), size);
                got = getter == "glGetFloatv" ? static_cast<double>(real) : static_cast<double>(wide);
                const double want = i < formats ? g.compressed[i] : 0;
                if (size != 1 && (i < formats ? got != want : got < 0x8000 || got > 0x9fff)) {
                    return context + getter + " gives compressed format " + std::to_string(i) + " of " + std::to_string(count) + " as " + Hex(static_cast<std::uint64_t>(got));
                }
            }
            for (int i = 1; i <= 8; ++i) {
                if (guest->At(table)[-i] != 0x55) {
                    return context + getter + " wrote in front of the list";
                }
            }
        }
        if (const std::uint32_t error = guest->Call("glGetError", {}); error != 0) {
            return context + "GL error " + Hex(error) + " after questions alone";
        }
    }
    return "";
}

// A compressed texture the driver takes goes up as it is; one it lacks goes up
// as the texels it stands for, read by the driver's own pixel storage rules.
// Either way the guest's pixel storage, bound buffer and error are untouched.
std::string CompressedTextures(prop::Random& random) {
    g.version = random.Pick<int>({20, 30, 32});
    g.client = random.Pick<int>({1, 2, 3});
    const bool es3 = g.client != 1 && g.version >= 30;
    std::set<std::string> list;
    for (const char* const family : kFamilies) {
        if (random.Chance(35)) {
            list.insert(family);
            g.extensions += std::string(family) + " ";
        }
    }
    g.extensions += "GL_OES_texture_npot";
    const auto has = [&list](const char* name) { return list.count(name) != 0; };
    const auto taken = [&](unsigned int gl) {
        const bool s3tc = has("GL_EXT_texture_compression_s3tc") || has("GL_NV_texture_compression_s3tc");
        switch (gl) {
            case 0x8c00: case 0x8c01: case 0x8c02: case 0x8c03: return has("GL_IMG_texture_compression_pvrtc");
            case 0x8a54: case 0x8a55: case 0x8a56: case 0x8a57: return has("GL_EXT_pvrtc_sRGB");
            case 0x8c92: case 0x8c93: case 0x87ee: return has("GL_AMD_compressed_ATC_texture") || has("GL_ATI_texture_compression_atitc");
            case 0x83f0: case 0x83f1: return s3tc || has("GL_EXT_texture_compression_dxt1");
            case 0x83f2: case 0x83f3: return s3tc;
            case 0x8d64: return has("GL_OES_compressed_ETC1_RGB8_texture");
            default: return has("GL_EXT_texture_compression_s3tc_srgb") || has("GL_NV_sRGB_formats");
        }
    };
    g.keep_uploads = true;
    for (int step = 0; step < 12; ++step) {
        const std::uint32_t pick = random.Below(std::size(armbat::kCompressedFormats) + 2);
        const bool etc1 = pick >= std::size(armbat::kCompressedFormats);
        const armbat::CompressedFormat* const format = etc1 ? nullptr : &armbat::kCompressedFormats[pick];
        const std::uint32_t gl = etc1 ? 0x8d64 : format->gl;
        const std::uint32_t kind = es3 && !etc1 ? random.Below(4) : random.Below(2);
        const std::uint32_t width = 4u << random.Below(4);
        const std::uint32_t height = 4u << random.Below(4);
        const std::uint32_t depth = kind >= 2 ? 1 + random.Below(3) : 1;
        const std::uint32_t slice = etc1 ? width * height / 2 : static_cast<std::uint32_t>(armbat::CompressedImageSize(format->codec, width, height));
        const bool bad = random.Chance(15);
        const std::uint32_t size = slice * depth + (bad ? 1 : 0);
        std::vector<std::uint8_t> bytes(size);
        for (std::uint8_t& byte : bytes) {
            byte = static_cast<std::uint8_t>(random.Next());
        }
        // The guest's own pixel storage, some of it from ES 3.
        std::map<std::uint32_t, std::uint32_t> store = {{0x0cf5, 1u << random.Below(4)}};
        if (es3) {
            for (const std::uint32_t name : {0x0cf2u, 0x0cf3u, 0x0cf4u, 0x806du, 0x806eu}) {
                store[name] = random.Chance(40) ? 1 + random.Below(40) : 0;
            }
        }
        for (const auto& [name, number] : store) {
            guest->Call("glPixelStorei", {name, number});
        }
        std::uint32_t data = kData + 0x1000;
        const bool from_buffer = es3 && random.Chance(40);
        const std::uint32_t buffer = from_buffer ? 1 + random.Below(3) : 0;
        guest->Call("glBindBuffer", {0x88ec, buffer});
        g.error = 0;
        if (from_buffer) {
            const std::uint32_t offset = 4 * random.Below(8);
            g.buffers[buffer].bytes.assign(offset, 0);
            g.buffers[buffer].bytes.insert(g.buffers[buffer].bytes.end(), bytes.begin(), bytes.end());
            data = offset;
        } else {
            std::memcpy(guest->At(data), bytes.data(), bytes.size());
        }
        g.uploads.clear();
        const std::vector<std::pair<std::string, std::vector<std::uint32_t>>> calls = {
            {"glCompressedTexImage2D", {0x0de1, 0, gl, width, height, 0, size, data}},
            {"glCompressedTexSubImage2D", {0x0de1, 0, 8, 4, width, height, gl, size, data}},
            {"glCompressedTexImage3D", {0x8c1a, 0, gl, width, height, depth, 0, size, data}},
            {"glCompressedTexSubImage3D", {0x8c1a, 0, 8, 4, 0, width, height, depth, gl, size, data}},
        };
        guest->Call(calls[kind].first, calls[kind].second);
        const std::string what = "ES " + std::to_string(g.client == 1 ? 11 : g.version) + " driver with " + g.extensions + ": " + calls[kind].first +
                                 " of " + (etc1 ? "ETC1" : format->name) + " " + std::to_string(width) + "x" + std::to_string(height) + "x" +
                                 std::to_string(depth) + (from_buffer ? " from a buffer" : "") + (bad ? ", a byte too many" : "") + ": ";
        const bool as_is = etc1 || taken(gl);
        const std::uint32_t error = guest->Call("glGetError", {});
        if (error != (bad && !as_is ? 0x0501u : 0u)) {
            return what + "GL error " + Hex(error);
        }
        if (bad && !as_is) {
            if (!g.uploads.empty()) {
                return what + "went up";
            }
        } else if (g.uploads.size() != 1) {
            return what + std::to_string(g.uploads.size()) + " uploads";
        } else if (as_is) {
            const std::uint32_t sent = etc1 && !taken(gl) && es3 ? 0x9274 : gl;
            if (g.uploads[0].format != sent || g.uploads[0].bytes != bytes) {
                return what + "went up as " + Hex(g.uploads[0].format) + ", or with other bytes";
            }
        } else {
            std::vector<std::uint8_t> texels(static_cast<std::size_t>(width) * height * 4 * depth);
            for (std::uint32_t z = 0; z < depth; ++z) {
                armbat::DecodeCompressedImage(*format, bytes.data() + z * slice, width, height, texels.data() + static_cast<std::size_t>(z) * width * height * 4);
            }
            if (g.uploads[0].bytes != texels) {
                return what + "the driver read other texels";
            }
        }
        for (const auto& [name, number] : store) {
            if (g.store[name] != static_cast<int>(number)) {
                return what + "left pixel storage " + Hex(name) + " at " + std::to_string(g.store[name]) + ", not " + std::to_string(number);
            }
        }
        if (g.bound[0x88ec] != buffer || (from_buffer && g.buffers[buffer].view != nullptr)) {
            return what + "left the unpack buffer unbound or mapped";
        }
    }
    return "";
}

// ---- Unreal Engine 3 data files ----------------------------------------------------

struct TextureKind {
    const char* ending;
    std::vector<std::string> names;  // any of these in GL_EXTENSIONS
};

// In the order the engine tries them (appGetAndroidTextureFormatName).
const std::vector<TextureKind> kKinds = {
    {"_DXT", {"GL_EXT_texture_compression_s3tc"}},
    {"_ATITC", {"GL_ATI_texture_compression_atitc", "GL_AMD_compressed_ATC_texture"}},
    {"_PVRTC", {"GL_IMG_texture_compression_pvrtc"}},
    {"_ETC", {"GL_OES_compressed_ETC1_RGB8_texture"}},
};

// A data file as the engine's packer writes it, with the textures of `kinds`.
std::string DataFile(prop::Random& random, const std::set<std::size_t>& kinds) {
    std::vector<std::string> names;
    for (const std::size_t kind : kinds) {
        for (const char* const what : {"Textures", "Lighting", "CharTextures"}) {
            if (what[0] == 'T' || random.Chance(50)) {
                names.push_back("..\\UDKGame\\CookedAndroid\\" + std::string(what) + kKinds[kind].ending + ".tfc");
            }
        }
    }
    const std::uint32_t others = random.Below(40);
    for (std::uint32_t i = 0; i < others; ++i) {
        names.push_back(random.Pick<std::string>({"..\\Engine\\Stats\\Chart", "..\\UDKGame\\CookedAndroid\\Map_DXT", "a_ATITC.tfc.",
                                                  std::string(1 + random.Below(300), 'x')}) +
                        std::to_string(i) + ".xxx");
    }
    for (std::size_t i = names.size(); i > 1; --i) {
        std::swap(names[i - 1], names[random.Below(static_cast<std::uint32_t>(i))]);
    }
    std::string file = "UE3AndroidOBB";
    const auto word = [&file](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            file += static_cast<char>(value >> shift);
        }
    };
    word(static_cast<std::uint32_t>(names.size()));
    for (const std::string& name : names) {
        word(static_cast<std::uint32_t>(name.size() + 1));
        file += name + '\0';
        word(random.Word());
        word(random.Word());
        word(random.Word());
    }
    return file;
}

std::string Extensions() {
    std::string text;
    const std::uint32_t string = guest->Call("glGetString", {0x1f03});
    return string == 0 ? text : guest->Text(string);
}

// The engine opens the first kind of textures GL_EXTENSIONS names and dies when
// its data has another. Whatever the GPU, that is a kind the data has. No other
// game's list changes, and a broken data file is no other game's list either.
std::string EngineFindsItsTextures(prop::Random& random) {
    const std::string folder = "/tmp/tb32-prop-ue3-" + std::to_string(getpid());
    std::filesystem::create_directories(folder);
    std::set<std::size_t> kinds;
    const std::uint32_t files = 1 + random.Below(2);
    const std::uint32_t spoilt = random.Below(8);  // 0: cut short, 1: another engine's file, 2: not named .obb
    for (std::uint32_t i = 0; i < files; ++i) {
        std::set<std::size_t> own = {random.Below(4)};
        if (random.Chance(20)) {
            own.insert(random.Below(4));
        }
        std::string data = DataFile(random, own);
        if (spoilt == 0) {
            data.resize(random.Below(static_cast<std::uint32_t>(data.size())));
        } else if (spoilt == 1) {
            data[random.Below(13)] ^= 1;
        } else {
            data += "the files themselves";
        }
        std::ofstream(folder + (i == 0 ? "/main.1.game" : "/patch.2.game") + (spoilt == 2 ? ".tmp" : ".obb"), std::ios::binary) << data;
        if (spoilt > 2) {
            kinds.insert(own.begin(), own.end());
        }
    }
    g.version = random.Pick<int>({30, 31, 32});
    g.client = random.Pick<int>({2, 3});
    g.extensions = "GL_OES_texture_npot ";
    for (const char* const family : kFamilies) {
        // Drivers with NVIDIA's S3TC name or ATI's ATC name have the common one too.
        if (random.Chance(50) && std::string(family) != "GL_NV_texture_compression_s3tc" &&
            std::string(family) != "GL_ATI_texture_compression_atitc") {
            g.extensions += std::string(family) + " ";
        }
    }
    const std::string context = "a driver with " + g.extensions + "and data with";
    if (kinds.empty()) {
        // What the same driver gives without any data file.
        const std::string without = InAProcess([] { return Extensions(); });
        armbat::SetGameDataFolder(folder);
        const std::string with = Extensions();
        std::filesystem::remove_all(folder);
        return with == without ? "" : context + "out a readable list: \"" + with + "\" instead of \"" + without + "\"";
    }
    armbat::SetGameDataFolder(folder);
    const std::vector<std::string> offered = Split(Extensions());
    std::filesystem::remove_all(folder);
    std::string has;
    for (const std::size_t kind : kinds) {
        has += kKinds[kind].ending;
    }
    for (std::size_t kind = 0; kind < kKinds.size(); ++kind) {
        for (const std::string& name : kKinds[kind].names) {
            if (std::count(offered.begin(), offered.end(), name) != 0) {
                return kinds.count(kind) != 0 ? "" : context + has + ": the engine opens Textures" + kKinds[kind].ending + ".tfc";
            }
        }
    }
    return context + has + ": the engine finds no kind at all";
}

}  // namespace

int main() {
#if !defined(__x86_64__)
    std::printf("SKIP the driver stands on the x86-64 calling convention\n");
    return 0;
#endif
    ReadRegistry();
    if (g_commands.size() < 500 || g_commands.size() > kEntries) {
        std::printf("FAIL %zu commands read from gl.xml\n", g_commands.size());
        return 1;
    }
    AddModels();
    guest = new Guest();
#if !HAS_ES3_CORE
    std::printf("SKIP the ES 3 core calls: no GLES headers\n");
#endif
    guest->Call("glHint", {0, 0});  // the translator starts here, not in every process
    prop::Check("what the driver can do has one answer", 60, [](prop::Random& random) {
        return InAProcess([&random] { return DriverAnswers(random); });
    });
    prop::Check("compressed textures go up as they are or decoded", 200, [](prop::Random& random) {
        return InAProcess([&random] { return CompressedTextures(random); });
    });
    prop::Check("an Unreal Engine 3 game finds the textures its data has", 600, [](prop::Random& random) {
        return InAProcess([&random] { return EngineFindsItsTextures(random); });
    });
    for (const char* const family : kFamilies) {
        g.extensions += std::string(family) + " ";
    }
    for (std::size_t i = 0; i < g_commands.size(); ++i) {
        if (!HasOwnRules(g_commands[i]) && guest->Has(g_commands[i].name)) {
            g_plain.push_back(static_cast<int>(i));
        }
    }
    // An old engine takes these without asking for an extension first, and a
    // missing one was a jump to nowhere.
    prop::Check("every core call and every ES 1 call is served", 1, [](prop::Random&) {
        std::string missing;
        for (const Command& one : g_commands) {
            const bool wanted = HAS_ES3_CORE ? one.core || one.es1_only : one.es1_only;
            missing += wanted && !guest->Has(one.name) ? one.name + " " : "";
        }
        return missing.empty() ? "" : "not served: " + missing;
    });
    std::printf("%zu of %zu commands take plain arguments\n", g_plain.size(), g_commands.size());
    prop::Check("a call arrives with the guest's arguments", 4000, AnyCall);
    prop::Check("buffers and vertex arrays follow the driver", 1500, BuffersAndArrays);
    prop::Check("glGetError hides no error", 500, Errors);
    prop::Check("an image in mapped memory is not dropped", 1500, ImagesReach);
    prop::Check("all pieces of a shader are compiled", 500, ShaderSources);
    return prop::Finish();
}

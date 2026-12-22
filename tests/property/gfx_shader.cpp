// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The repair of old ES 1.00 shaders (runtime/src/hle/shader_repair.h): the test
// writes a shader it knows piece by piece, with the two mistakes in it or not,
// and with any spacing, comments and line ends. Only the mistakes may change,
// and the values taken out are the ones that were written. Then those values
// are set on a program (uniform_initialisers.h) through a driver of this file
// that keeps the GL rules: no error, and the same program current after.
#include "property.h"

#include <cctype>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "shader_repair.h"

namespace {

// ---- a shader in pieces ---------------------------------------------------------

struct Type {
    const char* name;
    unsigned int gl;
    char base;  // f, i, b; s for a sampler
    int count;
    int diagonal;  // step between the numbers one scalar fills
};
const std::vector<Type> kTypes = {
    {"float", 0x1406, 'f', 1, 1}, {"vec2", 0x8b50, 'f', 2, 1},  {"vec3", 0x8b51, 'f', 3, 1},
    {"vec4", 0x8b52, 'f', 4, 1},  {"int", 0x1404, 'i', 1, 1},   {"ivec2", 0x8b53, 'i', 2, 1},
    {"ivec3", 0x8b54, 'i', 3, 1}, {"ivec4", 0x8b55, 'i', 4, 1}, {"bool", 0x8b56, 'b', 1, 1},
    {"bvec2", 0x8b57, 'b', 2, 1}, {"bvec3", 0x8b58, 'b', 3, 1}, {"bvec4", 0x8b59, 'b', 4, 1},
    {"mat2", 0x8b5a, 'f', 4, 3},  {"mat3", 0x8b5b, 'f', 9, 4},  {"mat4", 0x8b5c, 'f', 16, 5}};
const Type kSampler = {"sampler2D", 0x8b5e, 's', 1, 1};

using Words = std::vector<std::string>;

struct Constant {
    Words words;
    std::vector<double> value;
};

void Append(Words& to, const Words& more) { to.insert(to.end(), more.begin(), more.end()); }

// A whole number of quarters, so every spelling means exactly it.
Constant Number(prop::Random& random, char base) {
    const std::uint32_t n = random.Chance(70) ? random.Below(9) : random.Below(100000);
    char text[32];
    if (base == 'i') {
        static const char* const kForms[] = {"%u", "0x%x", "0X%X", "0%o"};
        std::snprintf(text, sizeof text, kForms[random.Chance(60) ? 0 : random.Below(4)], n);
        return {{text}, {static_cast<double>(n)}};
    }
    const double value = n / 4.0;
    switch (random.Below(4)) {
        case 0: std::snprintf(text, sizeof text, "%.2f", value); break;
        case 1: std::snprintf(text, sizeof text, "%ue-2", n * 25); break;
        case 2: std::snprintf(text, sizeof text, "%.3fE+1", value / 10); break;
        default: std::snprintf(text, sizeof text, "%.2ff", value); break;
    }
    std::string word = text;
    if (word[0] == '0' && word.size() > 1 && word[1] == '.' && random.Chance(50)) {
        word.erase(0, 1);  // .5
    }
    if (word.size() > 3 && word.substr(word.size() - 3) == ".00" && random.Chance(50)) {
        word.resize(word.size() - 2);  // 2.
    }
    return {{word}, {value}};
}

double Turned(double value, char base) {
    if (base == 'i') {
        return static_cast<double>(static_cast<std::int64_t>(value));  // towards zero
    }
    return base == 'b' ? (value != 0 ? 1.0 : 0.0) : value;
}

// A constant of `type`, by what ESSL says its spelling means.
Constant Expression(prop::Random& random, const Type& type, int depth) {
    const std::uint32_t kind = random.Below(10);
    if (kind == 0 && depth < 4) {
        Constant inner = Expression(random, type, depth + 1);
        inner.words.insert(inner.words.begin(), "(");
        inner.words.push_back(")");
        return inner;
    }
    if (kind == 1 && depth < 4 && type.base != 'b') {
        Constant inner = Expression(random, type, depth + 1);
        // `- -1`, never `--1`.
        inner.words.insert(inner.words.begin(), "-");
        for (double& value : inner.value) {
            value = -value;
        }
        return inner;
    }
    if (type.count == 1 && (kind < 7 || depth >= 3)) {
        if (type.base == 'b') {
            const bool on = random.Chance(50);
            return {{on ? "true" : "false"}, {on ? 1.0 : 0.0}};
        }
        return Number(random, type.base);
    }
    Constant out;
    out.words = {type.name, "("};
    std::vector<double> given;
    const bool one_scalar = random.Chance(30) && type.count > 1;
    do {
        // Any scalar or vector; the last one may have more than is needed.
        const bool scalar = one_scalar || depth >= 3;
        const Type& argument = scalar ? kTypes[random.Below(3) * 4] : kTypes[random.Below(12)];
        if (!given.empty()) {
            out.words.push_back(",");
        }
        const Constant part = Expression(random, argument, depth + 1);
        Append(out.words, part.words);
        given.insert(given.end(), part.value.begin(), part.value.end());
    } while (!one_scalar && given.size() < static_cast<std::size_t>(type.count));
    out.words.push_back(")");
    const bool fill = given.size() == 1 && type.count > 1;
    for (int i = 0; i < type.count; ++i) {
        const double value = !fill ? given[static_cast<std::size_t>(i)] : i % type.diagonal == 0 ? given[0] : 0.0;
        out.value.push_back(Turned(value, type.base));
    }
    return out;
}

// One declaration of a name: whether it had a start value, and which.
struct Seen {
    bool initialised = false;
    bool constant = false;
    const Type* type = nullptr;
    std::vector<double> value;
};

struct Shader {
    std::string text;
    Words want;       // the repaired shader, word by word
    bool mistake = false;
    bool es3 = false;
    std::vector<std::string> names;  // in the order they were declared
    std::map<std::string, std::vector<Seen>> uniforms;
};

// White space or a comment between two words. `line` stays on the line.
std::string Gap(prop::Random& random, bool line, const std::string& newline) {
    switch (random.Below(line ? 5 : 8)) {
        case 0: return "\t";
        case 1: return "  ";
        case 2: return " /* = 2.0; uniform { */ ";
        case 5: return newline;
        case 6: return " // uniform float gone = 1.0;" + newline;
        case 7: return " /* one" + newline + " two */ ";
        default: return " ";
    }
}

class Writer {
public:
    explicit Writer(prop::Random& random) : random_(random), newline_(random.Chance(30) ? "\r\n" : "\n") {}

    Shader Write() {
        const std::uint32_t version = random_.Below(6);
        if (version < 2) {
            Directive({"#version", version == 0 ? "100" : "300 es"}, false);
            out_.es3 = version == 1;
        }
        const std::uint32_t pieces = 1 + random_.Below(8);
        for (std::uint32_t i = 0; i < pieces; ++i) {
            switch (random_.Below(8)) {
                case 0:
                case 1: Extension(); break;
                case 2: Branch(); break;
                case 3: Statement({"precision", "mediump", "float", ";"}); break;
                case 4: Statement({"varying", "vec4", "uniformity", ";"}); break;
                default: Uniform(); break;
            }
        }
        Statement({"void", "main", "(", ")", "{", "float", "uniform_x", "=", "1.0", ";", "gl_FragColor", "=", "vec4",
                   "(", "uniform_x", ")", ";", "}"});
        // The moved directives go on top, under the version.
        Words want;
        const std::size_t top = !out_.want.empty() && out_.want[0].rfind("#version", 0) == 0 ? 1 : 0;
        want.assign(out_.want.begin(), out_.want.begin() + static_cast<std::ptrdiff_t>(top));
        Append(want, moved_);
        want.insert(want.end(), out_.want.begin() + static_cast<std::ptrdiff_t>(top), out_.want.end());
        out_.want = want;
        return out_;
    }

private:
    void Put(const Words& words, bool line) {
        for (const std::string& word : words) {
            // Names and numbers need a gap between them, and so do two signs.
            const char last = out_.text.empty() ? '\n' : out_.text.back();
            const auto name = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '.'; };
            if (random_.Chance(40) || (name(last) && name(word[0])) || (last == '-' && word[0] == '-')) {
                out_.text += Gap(random_, line, newline_);
            }
            out_.text += word;
        }
    }

    void Statement(const Words& words) {
        Put(words, false);
        out_.text += newline_;
        Append(out_.want, words);
        tokens_ = true;
    }

    // A directive on a line of its own. `lifted`: not wanted where it stands.
    void Directive(const Words& words, bool lifted) {
        std::string want;
        for (const std::string& word : words) {
            want += (want.empty() ? "" : " ") + word;
        }
        out_.text += random_.Chance(30) ? "  " : "";
        for (std::size_t i = 0; i < words.size(); ++i) {
            if (i > 0) {
                out_.text += i == 2 && random_.Chance(10) ? " \\" + newline_ + " " : random_.Chance(20) ? "\t " : " ";
            }
            out_.text += words[i];
        }
        switch (random_.Below(8)) {
            case 0: out_.text += " // enable" + newline_; break;
            case 1: out_.text += " /* require */ " + newline_; break;
            case 2: out_.text += " /* one" + newline_ + "two */" + newline_; break;
            default: out_.text += newline_; break;
        }
        (lifted ? moved_ : out_.want).push_back(want);
    }

    void Extension() {
        const std::string name = random_.Chance(50) ? "GL_OES_standard_derivatives" : "GL_EXT_shader_texture_lod";
        const std::string does = random_.Pick<std::string>({"enable", "warn", "disable", "require"});
        // At the top it is unguarded, where only `require` is an error.
        const bool late = tokens_ && (depth_ == 0 || does != "require") && !out_.es3;
        out_.mistake = out_.mistake || late;
        Directive({"#extension", name, ":", does}, late);
    }

    void Branch() {
        const std::string name = "shared" + std::to_string(random_.Below(2));
        const Type& type = random_.Pick(kTypes);
        const Constant first = Expression(random_, type, 0);
        const Constant second = random_.Chance(50) ? first : Expression(random_, type, 0);
        Directive({"#ifdef", "GL_ES"}, false);
        ++depth_;
        Declare({type.name}, type, name, &first, true);
        if (random_.Chance(50)) {
            Extension();
        }
        Directive({"#else"}, false);
        Declare({type.name}, type, name, random_.Chance(80) ? &second : nullptr, true);
        Directive({"#endif"}, false);
        --depth_;
    }

    // `uniform <head> <name> = <value>;`, and what becomes of it.
    void Declare(const Words& head, const Type& type, const std::string& name, const Constant* value, bool constant) {
        Words written = {"uniform"};
        Append(written, head);
        Words wanted = written;
        Declarator(type, name, value, constant, written, wanted);
        written.push_back(";");
        wanted.push_back(";");
        Finish(written, wanted);
    }

    void Declarator(const Type& type, const std::string& name, const Constant* value, bool constant, Words& written,
                    Words& wanted) {
        written.push_back(name);
        wanted.push_back(name);
        if (value != nullptr) {
            written.push_back("=");
            Append(written, value->words);
            if (out_.es3) {
                wanted.push_back("=");
                Append(wanted, value->words);
            }
            out_.mistake = out_.mistake || !out_.es3;
        }
        if (out_.uniforms.count(name) == 0) {
            out_.names.push_back(name);
        }
        out_.uniforms[name].push_back({value != nullptr, constant, &type, value != nullptr ? value->value : std::vector<double>{}});
    }

    void Finish(const Words& written, const Words& wanted) {
        Put(written, false);
        out_.text += newline_;
        Append(out_.want, wanted);
        tokens_ = true;
    }

    void Uniform() {
        const Type& type = random_.Chance(10) ? kSampler : random_.Pick(kTypes);
        Words written = {"uniform"};
        if (random_.Chance(30)) {
            written.push_back(random_.Chance(50) ? "lowp" : "LOWP");
        }
        written.push_back(type.name);
        Words wanted = written;
        const std::uint32_t declarators = 1 + random_.Below(3);
        for (std::uint32_t i = 0; i < declarators; ++i) {
            if (i > 0) {
                written.push_back(",");
                wanted.push_back(",");
            }
            const std::string name = (random_.Chance(20) ? "uniform_" : "u") + std::to_string(next_++);
            Constant value;
            bool constant = true;
            const std::uint32_t kind = random_.Below(8);
            if (kind < 2 || type.base == 's') {
                Declarator(type, name, nullptr, false, written, wanted);
                continue;
            }
            if (kind == 2) {
                // Not a constant the bridge can work out, or not of this type.
                constant = false;
                value.words = random_.Pick<Words>({{"HALF"}, {"1.0", "/", "2.0"}, {"sin", "(", "1.0", ")"},
                                                   {"vec2", "(", "1.0", ",", "2.0", ",", "3.0", ")"}, {"2147483648"}});
            } else if (kind == 3 && type.gl == 0x1406) {
                value = Expression(random_, kTypes[4], 0);  // uniform float a = 1;
            } else {
                value = Expression(random_, type, 0);
            }
            Declarator(type, name, &value, constant, written, wanted);
        }
        written.push_back(";");
        wanted.push_back(";");
        Finish(written, wanted);
    }

    prop::Random& random_;
    std::string newline_;
    Shader out_;
    Words moved_;
    bool tokens_ = false;
    int depth_ = 0;
    int next_ = 0;
};

// A shader as a compiler reads it: comments are a space, a directive is one
// word up to its line's end, the rest is words.
Words Read(const std::string& text) {
    std::string plain;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 2, "//") == 0) {
            while (i < text.size() && text[i] != '\n') {
                ++i;
            }
            plain += '\n';
        } else if (text.compare(i, 2, "/*") == 0) {
            const std::size_t end = text.find("*/", i + 2);
            plain += ' ';
            i = end == std::string::npos ? text.size() : end + 1;
        } else if (text.compare(i, 2, "\\\n") == 0) {
            i += 1;
        } else if (text.compare(i, 3, "\\\r\n") == 0) {
            i += 2;
        } else {
            plain += text[i];
        }
    }
    Words words;
    bool fresh = true;  // nothing on this line yet
    for (std::size_t i = 0; i < plain.size();) {
        const char c = plain[i];
        if (c == '\n') {
            fresh = true;
            ++i;
        } else if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            ++i;
        } else if (c == '#' && fresh) {
            std::string line;
            for (; i < plain.size() && plain[i] != '\n'; ++i) {
                if (std::isspace(static_cast<unsigned char>(plain[i])) == 0) {
                    line += plain[i];
                } else if (line.back() != ' ') {
                    line += ' ';
                }
            }
            if (line.back() == ' ') {
                line.pop_back();
            }
            words.push_back(line);
        } else {
            fresh = false;
            const bool digit = std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.';
            std::size_t end = i + 1;
            const auto part = [&](char d) {
                return std::isalnum(static_cast<unsigned char>(d)) != 0 || d == '_' || d == '.' ||
                       (digit && (d == '-' || d == '+') && (plain[end - 1] == 'e' || plain[end - 1] == 'E'));
            };
            if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '.') {
                while (end < plain.size() && part(plain[end])) {
                    ++end;
                }
            }
            words.push_back(plain.substr(i, end - i));
            i = end;
        }
    }
    return words;
}

std::string Joined(const Words& words) {
    std::string out;
    for (const std::string& word : words) {
        out += word + (word[0] == '#' ? "\n" : " ");
    }
    return out;
}

std::string Values(const std::vector<double>& values) {
    std::string out;
    for (const double value : values) {
        char text[32];
        std::snprintf(text, sizeof text, " %g", value + 0.0);  // -0 is 0
        out += text;
    }
    return out;
}

std::string RepairsOnlyTheMistakes(prop::Random& random) {
    const Shader shader = Writer(random).Write();
    std::string text = shader.text;
    const armbat::ShaderRepair repair = armbat::RepairShaderSource(text);
    if (!shader.mistake) {
        return !repair.changed && text == shader.text ? "" : "changed a shader without a mistake:\n" + shader.text;
    }
    if (!repair.changed || Read(text) != shader.want) {
        return "of\n" + shader.text + "\nit made\n" + text + "\nwhich reads\n" + Joined(Read(text)) + "\nnot\n" +
               Joined(shader.want);
    }
    std::string again = text;
    if (armbat::RepairShaderSource(again).changed) {
        return "repairs its own work again:\n" + text;
    }
    // One value for a name, and only where every declaration of it agrees.
    std::size_t at = 0;
    for (const std::string& name : shader.names) {
        const std::vector<Seen>& all = shader.uniforms.at(name);
        bool any = false;
        bool agree = true;
        for (const Seen& seen : all) {
            any = any || seen.initialised;
            agree = agree && seen.initialised && seen.constant && seen.type == all[0].type && seen.value == all[0].value;
        }
        if (!any) {
            continue;
        }
        // The order is that of the first start value, so look the name up.
        const armbat::UniformInitialiser* got = nullptr;
        for (const armbat::UniformInitialiser& value : repair.initialisers) {
            got = value.name == name ? &value : got;
        }
        ++at;
        if (got == nullptr || (got->type != nullptr) != agree) {
            return name + (agree ? " lost its value" : " got a value") + " in\n" + shader.text;
        }
        if (agree) {
            const std::vector<double> value(got->value.begin(), got->value.begin() + got->type->Count());
            if (got->type->gl != all[0].type->gl || value != all[0].value) {
                return name + " is" + Values(value) + ", not" + Values(all[0].value) + ", in\n" + shader.text;
            }
        }
    }
    return at == repair.initialisers.size() ? "" : "a name has two values in\n" + shader.text;
}

// ---- a driver that keeps the GL rules --------------------------------------------

struct Driver {
    struct Uniform {
        std::string name;
        unsigned int type;
        int size;
        std::string stored;
    };
    int major = 2;
    int minor = 0;
    std::string version;
    unsigned int current = 0;
    bool current_deleted = false;
    bool feedback = false;
    bool paused = false;
    std::vector<Uniform> uniforms;
    std::string error;  // the first call a real driver would refuse
};
Driver g_driver;
constexpr unsigned int kProgram = 7;

void Refuse(const std::string& why) {
    if (g_driver.error.empty()) {
        g_driver.error = why;
    }
}

void Store(unsigned int program, int location, int side, char base, bool matrix, const void* values) {
    if (program != kProgram || location < 0 || location >= static_cast<int>(g_driver.uniforms.size())) {
        Refuse("a uniform set on the wrong program or place");
        return;
    }
    Driver::Uniform& uniform = g_driver.uniforms[static_cast<std::size_t>(location)];
    for (const Type& type : kTypes) {
        if (type.gl != uniform.type) {
            continue;
        }
        const bool is_matrix = type.diagonal > 1;
        const int columns = is_matrix ? type.diagonal - 1 : type.count;
        // A bool takes either kind of number.
        if (columns != side || is_matrix != matrix || (type.base != 'b' && type.base != base)) {
            Refuse(uniform.name + " set with the call of another type");
            return;
        }
        std::vector<double> numbers;
        for (int i = 0; i < type.count; ++i) {
            float real = 0;
            std::int32_t whole = 0;
            std::memcpy(base == 'f' ? static_cast<void*>(&real) : &whole, static_cast<const char*>(values) + i * 4, 4);
            numbers.push_back(base == 'f' ? static_cast<double>(real) : whole);
        }
        uniform.stored = Values(numbers);
    }
}

template <int Side, char Base>
void ProgramUniform(unsigned int program, int location, int, const void* values) {
    Store(program, location, Side, Base, false, values);
}
template <int Side, char Base>
void SetUniform(int location, int, const void* values) {
    Store(g_driver.current, location, Side, Base, false, values);
}
template <int Side>
void ProgramMatrix(unsigned int program, int location, int, unsigned char, const float* values) {
    Store(program, location, Side, 'f', true, values);
}
template <int Side>
void SetMatrix(int location, int, unsigned char, const float* values) {
    Store(g_driver.current, location, Side, 'f', true, values);
}
void GetProgram(unsigned int program, unsigned int pname, int* out) {
    switch (pname) {
        case 0x8b80: *out = program == g_driver.current && g_driver.current_deleted ? 1 : 0; break;
        case 0x8b82: *out = 1; break;
        case 0x8b86: *out = static_cast<int>(g_driver.uniforms.size()); break;
        case 0x8b87: *out = 32; break;
        default: Refuse("glGetProgramiv of an unknown name");
    }
}
void GetActiveUniform(unsigned int, unsigned int index, int size, int* length, int* count, unsigned int* type,
                      char* name) {
    const Driver::Uniform& uniform = g_driver.uniforms[index];
    *length = std::snprintf(name, static_cast<std::size_t>(size), "%s%s", uniform.name.c_str(), uniform.size > 1 ? "[0]" : "");
    *count = uniform.size;
    *type = uniform.type;
}
int GetUniformLocation(unsigned int, const char* name) {
    for (std::size_t i = 0; i < g_driver.uniforms.size(); ++i) {
        if (g_driver.uniforms[i].name == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}
const unsigned char* GetString(unsigned int) { return reinterpret_cast<const unsigned char*>(g_driver.version.c_str()); }
void GetInteger(unsigned int pname, int* out) {
    if (pname == 0x8b8d) {
        *out = static_cast<int>(g_driver.current);
    } else if (pname == 0x8e24 && g_driver.major == 3) {
        *out = g_driver.feedback ? 1 : 0;
    } else if (pname == 0x8e23 && g_driver.major == 3) {
        *out = g_driver.paused ? 1 : 0;
    } else {
        Refuse("glGetIntegerv of a name this version does not have");
    }
}
void UseProgram(unsigned int program) {
    if (g_driver.feedback && !g_driver.paused) {
        Refuse("glUseProgram while transform feedback runs");
    }
    if (program != g_driver.current && g_driver.current_deleted) {
        Refuse("the current program was flagged for deletion and is gone");
        g_driver.current_deleted = false;
    }
    g_driver.current = program;
}

void* Symbol(const char* name) {
    static const std::map<std::string, void*> table = [] {
        std::map<std::string, void*> all = {
            {"glGetProgramiv", reinterpret_cast<void*>(&GetProgram)},
            {"glGetActiveUniform", reinterpret_cast<void*>(&GetActiveUniform)},
            {"glGetUniformLocation", reinterpret_cast<void*>(&GetUniformLocation)},
            {"glGetString", reinterpret_cast<void*>(&GetString)},
            {"glGetIntegerv", reinterpret_cast<void*>(&GetInteger)},
            {"glUseProgram", reinterpret_cast<void*>(&UseProgram)},
        };
        const auto side = [&all]<int Side>() {
            const std::string n = std::to_string(Side);
            all["glProgramUniform" + n + "fv"] = reinterpret_cast<void*>(&ProgramUniform<Side, 'f'>);
            all["glProgramUniform" + n + "iv"] = reinterpret_cast<void*>(&ProgramUniform<Side, 'i'>);
            all["glUniform" + n + "fv"] = reinterpret_cast<void*>(&SetUniform<Side, 'f'>);
            all["glUniform" + n + "iv"] = reinterpret_cast<void*>(&SetUniform<Side, 'i'>);
            if (Side > 1) {
                all["glProgramUniformMatrix" + n + "fv"] = reinterpret_cast<void*>(&ProgramMatrix<Side>);
                all["glUniformMatrix" + n + "fv"] = reinterpret_cast<void*>(&SetMatrix<Side>);
            }
        };
        side.operator()<1>();
        side.operator()<2>();
        side.operator()<3>();
        side.operator()<4>();
        return all;
    }();
    const auto found = table.find(name);
    const bool direct = g_driver.major * 10 + g_driver.minor >= 31;
    if (found == table.end() || (!direct && found->first.rfind("glProgramUniform", 0) == 0)) {
        return nullptr;
    }
    return found->second;
}

// Every value of a uniform the driver kept is on it after the link, and the
// guest can not tell: no GL error, and its program is current as before.
std::string SetsTheStartValues(prop::Random& random) {
    std::vector<armbat::UniformInitialiser> values;
    g_driver = Driver{};
    std::string source;
    std::map<std::string, std::string> want;
    const std::uint32_t uniforms = 1 + random.Below(5);
    for (std::uint32_t i = 0; i < uniforms; ++i) {
        const std::string name = "u" + std::to_string(i);
        const Type& type = random.Pick(kTypes);
        const Constant value = Expression(random, type, 1);
        source += std::string("uniform ") + type.name + " " + name + " = " + Joined(value.words) + ";\n";
        // The driver drops a uniform nothing reads. A second shader of the
        // program may have one of that name and another type.
        const std::uint32_t kept = random.Below(6);
        if (kept == 0) {
            continue;
        }
        Driver::Uniform uniform{name, type.gl, 1, ""};
        if (kept == 1) {
            uniform.type = type.gl == 0x1406 ? 0x8b52 : 0x1406;
        } else if (kept == 2) {
            uniform.size = 3;
        } else {
            want[name] = Values(value.value);
        }
        g_driver.uniforms.insert(g_driver.uniforms.begin() + random.Below(static_cast<std::uint32_t>(g_driver.uniforms.size()) + 1), uniform);
    }
    std::string repaired = source;
    values = armbat::RepairShaderSource(repaired).initialisers;
    g_driver.major = random.Chance(25) ? 2 : 3;
    g_driver.minor = g_driver.major == 2 ? 0 : static_cast<int>(random.Below(3));
    g_driver.version = "OpenGL ES " + std::to_string(g_driver.major) + "." + std::to_string(g_driver.minor) + " V@0615.0";
    g_driver.current = random.Pick<unsigned int>({0, 3, 3, kProgram});
    g_driver.current_deleted = g_driver.current == 3 && random.Chance(25);
    g_driver.feedback = g_driver.major == 3 && random.Chance(30);
    g_driver.paused = g_driver.feedback && random.Chance(50);
    const bool pinned = g_driver.major * 10 + g_driver.minor < 31 && g_driver.current != kProgram && !want.empty() &&
                        (g_driver.current_deleted || (g_driver.feedback && !g_driver.paused));
    const unsigned int before = g_driver.current;
    int set = 0;
    const auto result = armbat::SetUniformInitialisers(kProgram, values, Symbol, set);
    const std::string what = g_driver.version + ", program " + std::to_string(before) + " current" +
                             (g_driver.feedback ? ", feedback" : "") + (g_driver.paused ? " paused" : "") + "\n" + source;
    if (!g_driver.error.empty()) {
        return g_driver.error + ": " + what;
    }
    if (g_driver.current != before) {
        return "program " + std::to_string(g_driver.current) + " left current: " + what;
    }
    if (pinned != (result == armbat::UniformInitialiserResult::kProgramPinned)) {
        return std::string(pinned ? "switched" : "refused to switch") + " the program: " + what;
    }
    for (const Driver::Uniform& uniform : g_driver.uniforms) {
        const auto found = want.find(uniform.name);
        const std::string expected = found == want.end() || pinned ? "" : found->second;
        if (uniform.stored != expected) {
            return uniform.name + " holds" + uniform.stored + ", not" + expected + ": " + what;
        }
    }
    return "";
}

}  // namespace

int main() {
    prop::Check("only a shader's mistakes change", 4000, RepairsOnlyTheMistakes);
    prop::Check("start values reach the program unseen", 6000, SetsTheStartValues);
    return prop::Finish();
}

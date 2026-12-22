// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The start values RepairShaderSource (shader_repair.h) takes out of ES 1.00
// shaders: the constant behind `uniform lowp float alphaFade = 1.0;`, and
// setting it on the linked program, where a compiler that took the line would
// have put it.
//
// Header-only. GL is reached only through the symbol lookup the caller passes,
// so tests/runtime/shader_repair_test.cpp builds it with a driver of its own.
#pragma once

#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace armbat {

struct UniformType {
    const char* name;
    unsigned int gl;  // what glGetActiveUniform calls it
    char base;        // 'f', 'i' or 'b'
    int side;         // components of a vector, columns of a matrix
    bool matrix;

    int Count() const { return matrix ? side * side : side; }
};

inline constexpr UniformType kUniformTypes[] = {
    {"float", 0x1406, 'f', 1, false}, {"vec2", 0x8b50, 'f', 2, false},
    {"vec3", 0x8b51, 'f', 3, false},  {"vec4", 0x8b52, 'f', 4, false},
    {"int", 0x1404, 'i', 1, false},   {"ivec2", 0x8b53, 'i', 2, false},
    {"ivec3", 0x8b54, 'i', 3, false}, {"ivec4", 0x8b55, 'i', 4, false},
    {"bool", 0x8b56, 'b', 1, false},  {"bvec2", 0x8b57, 'b', 2, false},
    {"bvec3", 0x8b58, 'b', 3, false}, {"bvec4", 0x8b59, 'b', 4, false},
    {"mat2", 0x8b5a, 'f', 2, true},   {"mat3", 0x8b5b, 'f', 3, true},
    {"mat4", 0x8b5c, 'f', 4, true},
};

inline const UniformType* FindUniformType(std::string_view name) {
    for (const UniformType& type : kUniformTypes) {
        if (name == type.name) {
            return &type;
        }
    }
    return nullptr;
}

struct UniformInitialiser {
    std::string name;
    const UniformType* type = nullptr;  // null: the value could not be worked out
    std::array<double, 16> value{};     // Count() of them, a matrix by columns

    bool SameValue(const UniformInitialiser& other) const {
        return type == other.type && value == other.value;
    }
};

namespace shader_repair {

struct Constant {
    const UniformType* type = nullptr;
    std::array<double, 16> value{};
};

// Reads one constant expression off the front of `text`: a literal, a
// constructor of constants, a sign or brackets around either. Names, operators
// and function calls are not constants here.
class ConstantReader {
public:
    explicit ConstantReader(std::string_view text) : text_(text) {}

    // The whole text as one constant.
    bool Read(Constant& out) { return Value(out, 0) && Peek() == '\0'; }

private:
    static constexpr int kDeepest = 16;

    // The next character that is not white space; 0 at the end.
    char Peek() {
        while (!text_.empty() && std::isspace(static_cast<unsigned char>(text_.front())) != 0) {
            text_.remove_prefix(1);
        }
        return text_.empty() ? '\0' : text_.front();
    }

    bool Take(char c) {
        if (Peek() != c) {
            return false;
        }
        text_.remove_prefix(1);
        return true;
    }

    bool Value(Constant& out, int depth) {
        if (depth > kDeepest) {
            return false;
        }
        const char c = Peek();
        if (c == '-' || c == '+') {
            text_.remove_prefix(1);
            if (!Value(out, depth + 1) || out.type->base == 'b') {
                return false;
            }
            for (int i = 0; c == '-' && i < out.type->Count(); ++i) {
                double& value = out.value[static_cast<std::size_t>(i)];
                value = out.type->base == 'i' ? 0.0 - value : -value;
            }
            return true;
        }
        if (Take('(')) {
            return Value(out, depth + 1) && Take(')');
        }
        std::size_t length = 0;
        while (length < text_.size() &&
               (std::isalnum(static_cast<unsigned char>(text_[length])) != 0 ||
                text_[length] == '_' || text_[length] == '.' ||
                // The sign of an exponent.
                ((text_[length] == '-' || text_[length] == '+') && length > 0 &&
                 (text_[length - 1] == 'e' || text_[length - 1] == 'E') &&
                 (std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.')))) {
            ++length;
        }
        const std::string word(text_.substr(0, length));
        text_.remove_prefix(length);
        if (std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.') {
            return Number(word, out);
        }
        if (word == "true" || word == "false") {
            out.type = FindUniformType("bool");
            out.value[0] = word == "true" ? 1.0 : 0.0;
            return true;
        }
        const UniformType* type = FindUniformType(word);
        return type != nullptr && Take('(') && Constructor(*type, out, depth);
    }

    static bool Number(const std::string& word, Constant& out) {
        const bool hex = word.size() > 1 && (word[1] == 'x' || word[1] == 'X');
        const bool real = !hex && word.find_first_of(".eEfF") != std::string::npos;
        char* end = nullptr;
        if (real) {
            out.value[0] = std::strtod(word.c_str(), &end);
            if (end != word.c_str() && (*end == 'f' || *end == 'F')) {
                ++end;  // not ESSL 1.00, and taken by the same compilers
            }
        } else {
            out.value[0] = static_cast<double>(std::strtoull(word.c_str(), &end, 0));
        }
        out.type = FindUniformType(real ? "float" : "int");
        const double largest = real ? double{std::numeric_limits<float>::max()}
                                    : double{std::numeric_limits<std::int32_t>::max()};
        return end != word.c_str() && *end == '\0' && out.value[0] <= largest;
    }

    // The arguments and the closing bracket of `type(`.
    bool Constructor(const UniformType& type, Constant& out, int depth) {
        const int count = type.Count();
        Constant result;
        result.type = &type;
        int filled = 0;
        int arguments = 0;
        do {
            Constant argument;
            if (filled >= count || !Value(argument, depth + 1) ||
                (type.matrix && argument.type->matrix)) {
                return false;  // one argument too many, or a matrix from a matrix
            }
            const int given = argument.type->Count();
            ++arguments;
            if (arguments == 1 && given == 1 && count > 1 && Peek() == ')') {
                // One scalar fills a vector, and the diagonal of a matrix.
                for (int i = 0; i < count; i += type.matrix ? type.side + 1 : 1) {
                    if (!Convert(argument.value[0], type.base,
                                 result.value[static_cast<std::size_t>(i)])) {
                        return false;
                    }
                }
                filled = count;
                break;
            }
            for (int i = 0; i < given && filled < count; ++i, ++filled) {
                if (!Convert(argument.value[static_cast<std::size_t>(i)], type.base,
                             result.value[static_cast<std::size_t>(filled)])) {
                    return false;
                }
            }
        } while (Take(','));
        if (filled != count || !Take(')')) {
            return false;
        }
        out = result;
        return true;
    }

    static bool Convert(double from, char base, double& to) {
        to = base == 'i' ? std::trunc(from) : base == 'b' ? (from != 0.0 ? 1.0 : 0.0) : from;
        return base != 'i' || (to >= std::numeric_limits<std::int32_t>::min() &&
                               to <= std::numeric_limits<std::int32_t>::max());
    }

    std::string_view text_;
};

}  // namespace shader_repair

// The initialiser `text` of a uniform `name` of type `type_name`; its type stays
// null when `text` is not a constant of that type.
inline UniformInitialiser ReadUniformInitialiser(std::string_view name, std::string_view type_name,
                                                 bool array, std::string_view text) {
    UniformInitialiser out;
    out.name = std::string(name);
    const UniformType* type = array ? nullptr : FindUniformType(type_name);
    shader_repair::Constant constant;
    if (type == nullptr || !shader_repair::ConstantReader(text).Read(constant)) {
        return out;
    }
    // `uniform float a = 1;` is one more thing those compilers took.
    const bool widened = type->gl == 0x1406 && constant.type->gl == 0x1404;
    if (constant.type == type || widened) {
        out.type = type;
        out.value = constant.value;
    }
    return out;
}

// Adds the values of one more shader of a program. A name that is there already
// keeps its value; the names whose values differ go into `conflicts`.
inline void MergeUniformInitialisers(const std::vector<UniformInitialiser>& from,
                                     std::vector<UniformInitialiser>& into,
                                     std::vector<std::string>& conflicts) {
    for (const UniformInitialiser& value : from) {
        const UniformInitialiser* known = nullptr;
        for (const UniformInitialiser& other : into) {
            if (other.name == value.name) {
                known = &other;
                break;
            }
        }
        if (known == nullptr) {
            into.push_back(value);
        } else if (!known->SameValue(value)) {
            conflicts.push_back(value.name);
        }
    }
}

enum class UniformInitialiserResult {
    kSet,
    kNotLinked,
    // Before ES 3.1 a value is set through the current program, and that one
    // could not be given back: it is flagged for deletion, or transform
    // feedback is running on it.
    kProgramPinned,
};

// Sets `values` on `program` right after its link. Only calls that can not fail
// are made, so the guest's glGetError and its current program are as before.
// `symbol(name)` finds a GL function. `set` counts the uniforms written.
template <typename Symbol>
UniformInitialiserResult SetUniformInitialisers(unsigned int program,
                                                const std::vector<UniformInitialiser>& values,
                                                Symbol symbol, int& set) {
    set = 0;
    const auto program_int = reinterpret_cast<void (*)(unsigned int, unsigned int, int*)>(
        symbol("glGetProgramiv"));
    const auto active_uniform =
        reinterpret_cast<void (*)(unsigned int, unsigned int, int, int*, int*, unsigned int*,
                                  char*)>(symbol("glGetActiveUniform"));
    const auto location_of =
        reinterpret_cast<int (*)(unsigned int, const char*)>(symbol("glGetUniformLocation"));
    const auto get_string =
        reinterpret_cast<const unsigned char* (*)(unsigned int)>(symbol("glGetString"));
    const auto get_int = reinterpret_cast<void (*)(unsigned int, int*)>(symbol("glGetIntegerv"));
    const auto use_program = reinterpret_cast<void (*)(unsigned int)>(symbol("glUseProgram"));
    int linked = 0;
    program_int(program, 0x8b82, &linked);  // GL_LINK_STATUS
    if (linked == 0) {
        return UniformInitialiserResult::kNotLinked;
    }
    struct Write {
        const UniformInitialiser* value;
        int location;
    };
    std::vector<Write> writes;
    int active = 0;
    int longest = 0;
    program_int(program, 0x8b86, &active);   // GL_ACTIVE_UNIFORMS
    program_int(program, 0x8b87, &longest);  // GL_ACTIVE_UNIFORM_MAX_LENGTH
    std::string name(static_cast<std::size_t>(longest > 0 ? longest : 0) + 1, '\0');
    for (int i = 0; i < active; ++i) {
        int length = 0;
        int size = 0;
        unsigned int type = 0;
        active_uniform(program, static_cast<unsigned int>(i), static_cast<int>(name.size()),
                       &length, &size, &type, name.data());
        for (const UniformInitialiser& value : values) {
            if (value.type != nullptr && value.type->gl == type && size == 1 &&
                value.name == name.c_str()) {
                const int location = location_of(program, name.c_str());
                if (location >= 0) {
                    writes.push_back({&value, location});
                }
                break;
            }
        }
    }
    if (writes.empty()) {
        return UniformInitialiserResult::kSet;
    }
    int major = 2;
    int minor = 0;
    if (const auto* version = reinterpret_cast<const char*>(get_string(0x1f02));  // GL_VERSION
        version != nullptr && std::strncmp(version, "OpenGL ES ", 10) == 0) {
        major = std::atoi(version + 10);
        const char* dot = std::strchr(version + 10, '.');
        minor = dot != nullptr ? std::atoi(dot + 1) : 0;
    }
    const bool direct = major > 3 || (major == 3 && minor >= 1);
    int current = 0;
    if (!direct) {
        get_int(0x8b8d, &current);  // GL_CURRENT_PROGRAM
        if (static_cast<unsigned int>(current) != program) {
            int pinned = 0;
            if (current != 0) {
                program_int(static_cast<unsigned int>(current), 0x8b80, &pinned);  // GL_DELETE_STATUS
            }
            if (pinned == 0 && major == 3) {
                int paused = 0;
                get_int(0x8e24, &pinned);  // GL_TRANSFORM_FEEDBACK_ACTIVE
                get_int(0x8e23, &paused);  // GL_TRANSFORM_FEEDBACK_PAUSED
                pinned = pinned != 0 && paused == 0 ? 1 : 0;
            }
            if (pinned != 0) {
                return UniformInitialiserResult::kProgramPinned;
            }
            use_program(program);
        }
    }
    for (const Write& write : writes) {
        const UniformType& type = *write.value->type;
        const bool real = type.base == 'f';
        float reals[16];
        int integers[4];
        for (int i = 0; i < type.Count(); ++i) {
            const double value = write.value->value[static_cast<std::size_t>(i)];
            if (real) {
                reals[i] = static_cast<float>(value);
            } else {
                integers[i] = static_cast<int>(value);
            }
        }
        const std::string function = std::string(direct ? "glProgramUniform" : "glUniform") +
                                     (type.matrix ? "Matrix" : "") + std::to_string(type.side) +
                                     (real ? "fv" : "iv");
        void* const store = symbol(function.c_str());
        if (type.matrix && direct) {
            reinterpret_cast<void (*)(unsigned int, int, int, unsigned char, const float*)>(store)(
                program, write.location, 1, 0, reals);
        } else if (type.matrix) {
            reinterpret_cast<void (*)(int, int, unsigned char, const float*)>(store)(
                write.location, 1, 0, reals);
        } else if (direct) {
            reinterpret_cast<void (*)(unsigned int, int, int, const void*)>(store)(
                program, write.location, 1, real ? static_cast<const void*>(reals) : integers);
        } else {
            reinterpret_cast<void (*)(int, int, const void*)>(store)(
                write.location, 1, real ? static_cast<const void*>(reals) : integers);
        }
        ++set;
    }
    if (!direct && static_cast<unsigned int>(current) != program) {
        use_program(static_cast<unsigned int>(current));
    }
    return UniformInitialiserResult::kSet;
}

}  // namespace armbat

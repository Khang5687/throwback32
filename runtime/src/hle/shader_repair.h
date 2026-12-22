// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Two mistakes in ES 1.00 shaders that GPU compilers of the time let through
// and today's refuse, which leaves the game without that shader:
//
//   * `uniform lowp float alphaFade = 1.0;` -- ESSL has no uniform initialisers
//     ("'uniform' : cannot initialize this type of qualifier"). The value comes
//     out of the source and is handed back, for the caller to set on the
//     program after its link (uniform_initialisers.h).
//   * `#extension` after the first declaration ("Extension directives must
//     occur before any non-preprocessor tokens"). The directive moves to the top.
//
// Header-only and free of GL, so tests/runtime/shader_repair_test.cpp builds it
// alone.
#pragma once

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "uniform_initialisers.h"

namespace armbat {

namespace shader_repair {

inline bool IsWord(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

inline void Blank(std::string& text, std::size_t begin, std::size_t end) {
    for (std::size_t i = begin; i < end; ++i) {
        if (text[i] != '\n' && text[i] != '\r') {
            text[i] = ' ';
        }
    }
}

// The source with its comments blanked, so offsets and lines stay.
inline std::string WithoutComments(const std::string& source) {
    std::string code = source;
    for (std::size_t i = 0; i + 1 < code.size(); ++i) {
        if (code[i] != '/' || (code[i + 1] != '/' && code[i + 1] != '*')) {
            continue;
        }
        const bool line = code[i + 1] == '/';
        std::size_t end = line ? code.find('\n', i) : code.find("*/", i + 2);
        end = end == std::string::npos ? code.size() : end + (line ? 0 : 2);
        Blank(code, i, end);
        i = end - 1;
    }
    return code;
}

// One declarator of a `uniform` statement, as text.
struct UniformDeclarator {
    std::string_view name;
    std::string_view type;
    std::string_view value;  // behind the `=`
    bool array = false;
    bool initialised = false;
};

// The word at or after `at` in `line`.
inline std::string_view Word(std::string_view line, std::size_t at) {
    while (at < line.size() && !IsWord(line[at])) {
        ++at;
    }
    std::size_t end = at;
    while (end < line.size() && IsWord(line[end])) {
        ++end;
    }
    return line.substr(at, end - at);
}

// The last word of `line`.
inline std::string_view LastWord(std::string_view line) {
    std::size_t end = line.size();
    while (end > 0 && !IsWord(line[end - 1])) {
        --end;
    }
    std::size_t begin = end;
    while (begin > 0 && IsWord(line[begin - 1])) {
        --begin;
    }
    return line.substr(begin, end - begin);
}

// Which branch of an #if the driver takes is not known here. A name declared
// more than once has a value only when all its declarations agree on it.
inline std::vector<UniformInitialiser> ReadDeclarators(
    const std::vector<UniformDeclarator>& declarators) {
    std::vector<UniformInitialiser> out;
    for (std::size_t i = 0; i < declarators.size(); ++i) {
        const UniformDeclarator& first = declarators[i];
        bool earlier = false;
        for (const UniformInitialiser& done : out) {
            earlier = earlier || done.name == first.name;
        }
        if (!first.initialised || earlier) {
            continue;
        }
        UniformInitialiser value =
            ReadUniformInitialiser(first.name, first.type, first.array, first.value);
        for (std::size_t j = 0; j < declarators.size() && value.type != nullptr; ++j) {
            const UniformDeclarator& other = declarators[j];
            if (j != i && other.name == first.name &&
                (!other.initialised ||
                 !value.SameValue(ReadUniformInitialiser(other.name, other.type, other.array,
                                                         other.value)))) {
                value.type = nullptr;
            }
        }
        out.push_back(std::move(value));
    }
    return out;
}

}  // namespace shader_repair

struct ShaderRepair {
    bool changed = false;
    // The initialisers taken out, one per name; `type` is null for one whose
    // value is not a plain constant.
    std::vector<UniformInitialiser> initialisers;
};

// Repairs `source` in place. Not changed, and nothing touched, when it has
// neither mistake or is not ES 1.00.
inline ShaderRepair RepairShaderSource(std::string& source) {
    using namespace shader_repair;
    ShaderRepair repair;
    // Cheap way out for nearly every shader.
    const std::size_t first_uniform = source.find("uniform");
    const bool maybe_uniform =
        first_uniform != std::string::npos && source.find('=', first_uniform) != std::string::npos;
    if (!maybe_uniform && source.find("#extension") == std::string::npos) {
        return repair;
    }
    std::string code = WithoutComments(source);
    std::string moved;
    std::size_t top = 0;  // where moved directives go: after #version
    bool tokens = false;
    int depth = 0;
    // Line by line: directives are read here and blanked out of `code`, which
    // leaves the declarations for the pass below.
    for (std::size_t begin = 0; begin < code.size();) {
        std::size_t end = code.find('\n', begin);
        end = end == std::string::npos ? code.size() : end;
        const std::size_t hash = code.find_first_not_of(" \t\r", begin);
        if (hash < end && code[hash] == '#') {
            // A directive runs on over a trailing backslash.
            while (end < code.size() && end > begin &&
                   (code[end - 1] == '\\' ||
                    (code[end - 1] == '\r' && end > begin + 1 && code[end - 2] == '\\'))) {
                const std::size_t next = code.find('\n', end + 1);
                end = next == std::string::npos ? code.size() : next;
            }
            const std::string line = code.substr(hash, end - hash);
            const std::string_view name = Word(line, 1);
            if (name == "version") {
                if (Word(line, line.find("version") + 7) != "100") {
                    return repair;  // ES 3 compilers never took either
                }
                // Right behind the directive: a comment there may go on past
                // this line.
                top = hash + line.find_last_not_of(" \t\r\n") + 1;
            } else if (name == "if" || name == "ifdef" || name == "ifndef") {
                ++depth;
            } else if (name == "endif") {
                --depth;
            } else if (name == "extension" && tokens &&
                       (depth == 0 || line.find("require") == std::string::npos)) {
                // Unguarded by its #if at the top: enabling an extension the
                // driver lacks is only a warning there, requiring it is not.
                moved += line.substr(0, line.find_last_not_of(" \t\r") + 1) + "\n";
                // Its comments stay: one may go on past this line.
                for (std::size_t i = hash; i < end; ++i) {
                    if (code[i] != ' ') {
                        Blank(source, i, i + 1);
                    }
                }
                repair.changed = true;
            }
            Blank(code, hash, end);
        } else if (hash < end) {
            tokens = true;
        }
        begin = end + 1;
    }
    std::vector<UniformDeclarator> declarators;
    bool initialised = false;
    for (std::size_t at = code.find("uniform"); at != std::string::npos;
         at = code.find("uniform", at + 7)) {
        if ((at > 0 && IsWord(code[at - 1])) || (at + 7 < code.size() && IsWord(code[at + 7]))) {
            continue;
        }
        const std::size_t end = code.find_first_of(";{}", at);
        if (end == std::string::npos || code[end] != ';') {
            continue;
        }
        const std::string_view text(code);
        // Each declarator runs up to its comma or the end. The type is the word
        // in front of the first name; what stands before it is the precision,
        // often as a macro of the engine's.
        std::string_view type;
        std::size_t begin = at + 7;
        std::size_t equals = std::string::npos;
        int brackets = 0;
        for (std::size_t i = begin; i <= end; ++i) {
            const char c = code[i];
            if (c == '(' || c == '[') {
                ++brackets;
            } else if (c == ')' || c == ']') {
                --brackets;
            } else if (c == '=' && equals == std::string::npos) {
                equals = i;
            } else if (c == ';' || (c == ',' && brackets == 0)) {
                const std::string_view head =
                    text.substr(begin, (equals != std::string::npos ? equals : i) - begin);
                const std::size_t bracket = head.find('[');
                UniformDeclarator declarator;
                declarator.name = LastWord(head.substr(0, bracket));
                if (begin == at + 7) {
                    type = LastWord(head.substr(
                        0, static_cast<std::size_t>(declarator.name.data() - head.data())));
                }
                declarator.type = type;
                declarator.array = bracket != std::string_view::npos;
                if (equals != std::string::npos) {
                    declarator.initialised = true;
                    declarator.value = text.substr(equals + 1, i - equals - 1);
                    Blank(source, equals, i);
                    initialised = true;
                }
                declarators.push_back(declarator);
                begin = i + 1;
                equals = std::string::npos;
            }
        }
    }
    if (initialised) {
        repair.changed = true;
        repair.initialisers = ReadDeclarators(declarators);
    }
    if (!moved.empty()) {
        if (top > 0) {
            moved.pop_back();
            moved.insert(0, "\n");
        }
        source.insert(top, moved);
    }
    return repair;
}

}  // namespace armbat

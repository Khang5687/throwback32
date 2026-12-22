// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-shader-repair-test`
//
// The two repairs of old ES 1.00 shaders (runtime/src/hle/shader_repair.h),
// on the shaders that needed them (a Gameloft particle shader and one of
// King's), and on correct shaders, which must come through untouched. Then the
// uniform start values taken out of them (uniform_initialisers.h): what is
// read, how two shaders of a program combine, and how the values are set, on a
// small driver of this file that counts every GL error a call would raise.
//
// Needs no guest, GL or runtime, so it also builds alone on the host:
//   g++ -std=c++20 -O2 -I runtime/src/hle tests/runtime/shader_repair_test.cpp
//
// Exit status 0 when every check passed.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "shader_repair.h"

namespace {

int failures = 0;

void Check(const char* name, const std::string& source, const std::string& expected) {
    std::string text = source;
    const bool changed = armbat::RepairShaderSource(text).changed;
    if (text == expected && changed == (source != expected)) {
        std::printf("PASS %s\n", name);
        return;
    }
    std::printf("FAIL %s: changed=%d\n--- got\n%s\n--- expected\n%s\n", name, changed ? 1 : 0,
                text.c_str(), expected.c_str());
    ++failures;
}

void Same(const char* name, const std::string& source) {
    Check(name, source, source);
}

void CheckText(const char* name, const std::string& got, const std::string& expected) {
    if (got == expected) {
        std::printf("PASS %s\n", name);
        return;
    }
    std::printf("FAIL %s\n--- got\n%s\n--- expected\n%s\n", name, got.c_str(), expected.c_str());
    ++failures;
}

// "alphaFade float 1; tint vec4 1 0 0 1; lost ?"
std::string Text(const std::vector<armbat::UniformInitialiser>& values) {
    std::string out;
    for (const armbat::UniformInitialiser& value : values) {
        out += (out.empty() ? "" : "; ") + value.name;
        if (value.type == nullptr) {
            out += " ?";
            continue;
        }
        out += std::string(" ") + value.type->name;
        for (int i = 0; i < value.type->Count(); ++i) {
            char number[32];
            std::snprintf(number, sizeof(number), " %g",
                          value.value[static_cast<std::size_t>(i)]);
            out += number;
        }
    }
    return out;
}

std::vector<armbat::UniformInitialiser> Read(std::string source) {
    return armbat::RepairShaderSource(source).initialisers;
}

void Values(const char* name, const std::string& source, const std::string& expected) {
    CheckText(name, Text(Read(source)), expected);
}

// A driver with one linked program, 7, and what the calls did to it.
struct Driver {
    struct Uniform {
        std::string name;
        unsigned int type;
        int size;
    };
    const char* version = "OpenGL ES 3.2 test";
    int linked = 1;
    unsigned int current = 0;
    int current_deleted = 0;
    int feedback = 0;
    std::vector<Uniform> uniforms;
    std::string calls;
    int errors = 0;
};
Driver driver;

void Store(unsigned int program, int location, int side, bool real, bool matrix,
           const void* values) {
    if (program != 7 || location < 0) {
        ++driver.errors;
        return;
    }
    const Driver::Uniform& uniform = driver.uniforms[static_cast<std::size_t>(location)];
    const armbat::UniformType* type = nullptr;
    for (const armbat::UniformType& candidate : armbat::kUniformTypes) {
        type = candidate.gl == uniform.type ? &candidate : type;
    }
    if (type == nullptr || type->side != side || type->matrix != matrix ||
        (type->base == 'f') != real) {
        ++driver.errors;
        return;
    }
    driver.calls += " " + uniform.name + "=";
    for (int i = 0; i < type->Count(); ++i) {
        float number = 0.0f;
        int integer = 0;
        std::memcpy(real ? static_cast<void*>(&number) : &integer,
                    static_cast<const char*>(values) + i * 4, 4);
        char text[32];
        std::snprintf(text, sizeof(text), i == 0 ? "%g" : ",%g",
                      real ? static_cast<double>(number) : integer);
        driver.calls += text;
    }
}

template <int Side, bool Real>
void ProgramUniform(unsigned int program, int location, int, const void* values) {
    Store(program, location, Side, Real, false, values);
}
template <int Side, bool Real>
void Uniform(int location, int, const void* values) {
    Store(driver.current, location, Side, Real, false, values);
}
template <int Side>
void ProgramMatrix(unsigned int program, int location, int, unsigned char, const float* values) {
    Store(program, location, Side, true, true, values);
}
template <int Side>
void Matrix(int location, int, unsigned char, const float* values) {
    Store(driver.current, location, Side, true, true, values);
}

void GetProgram(unsigned int program, unsigned int pname, int* out) {
    switch (pname) {
        case 0x8b80: *out = program == driver.current ? driver.current_deleted : 0; break;
        case 0x8b82: *out = driver.linked; break;
        case 0x8b86: *out = static_cast<int>(driver.uniforms.size()); break;
        case 0x8b87: *out = 32; break;
        default: ++driver.errors;
    }
}
void GetActiveUniform(unsigned int, unsigned int index, int size, int* length, int* count,
                      unsigned int* type, char* name) {
    const Driver::Uniform& uniform = driver.uniforms[index];
    *length = std::snprintf(name, static_cast<std::size_t>(size), "%s", uniform.name.c_str());
    *count = uniform.size;
    *type = uniform.type;
}
int GetUniformLocation(unsigned int, const char* name) {
    for (std::size_t i = 0; i < driver.uniforms.size(); ++i) {
        if (driver.uniforms[i].name == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}
const unsigned char* GetString(unsigned int) {
    return reinterpret_cast<const unsigned char*>(driver.version);
}
void GetInteger(unsigned int pname, int* out) {
    const bool es3 = std::strncmp(driver.version, "OpenGL ES 3", 11) == 0;
    if (pname == 0x8b8d) {
        *out = static_cast<int>(driver.current);
    } else if (pname == 0x8e24 && es3) {
        *out = driver.feedback;
    } else if (pname == 0x8e23 && es3) {
        *out = 0;
    } else {
        ++driver.errors;
    }
}
void UseProgram(unsigned int program) {
    if (driver.feedback != 0) {
        ++driver.errors;
    }
    driver.current = program;
    driver.calls += " use" + std::to_string(program);
}

void* Symbol(const char* name) {
    static const std::map<std::string, void*> table = {
        {"glGetProgramiv", reinterpret_cast<void*>(&GetProgram)},
        {"glGetActiveUniform", reinterpret_cast<void*>(&GetActiveUniform)},
        {"glGetUniformLocation", reinterpret_cast<void*>(&GetUniformLocation)},
        {"glGetString", reinterpret_cast<void*>(&GetString)},
        {"glGetIntegerv", reinterpret_cast<void*>(&GetInteger)},
        {"glUseProgram", reinterpret_cast<void*>(&UseProgram)},
        {"glProgramUniform1fv", reinterpret_cast<void*>(&ProgramUniform<1, true>)},
        {"glProgramUniform1iv", reinterpret_cast<void*>(&ProgramUniform<1, false>)},
        {"glProgramUniform3iv", reinterpret_cast<void*>(&ProgramUniform<3, false>)},
        {"glProgramUniform4fv", reinterpret_cast<void*>(&ProgramUniform<4, true>)},
        {"glProgramUniformMatrix2fv", reinterpret_cast<void*>(&ProgramMatrix<2>)},
        {"glUniform1fv", reinterpret_cast<void*>(&Uniform<1, true>)},
        {"glUniform1iv", reinterpret_cast<void*>(&Uniform<1, false>)},
        {"glUniform3iv", reinterpret_cast<void*>(&Uniform<3, false>)},
        {"glUniform4fv", reinterpret_cast<void*>(&Uniform<4, true>)},
        {"glUniformMatrix2fv", reinterpret_cast<void*>(&Matrix<2>)},
    };
    const auto found = table.find(name);
    return found != table.end() ? found->second : nullptr;
}

// Sets the start values of a fixed shader on `on` and compares what was called.
void Set(const char* name, const Driver& on, const std::string& expected) {
    static const std::vector<armbat::UniformInitialiser> values =
        Read("uniform float fade = 0.5; uniform vec4 tint = vec4(1.0); uniform bool lit = true;"
             "uniform ivec3 n = ivec3(1, -2, 3); uniform mat2 turn = mat2(1.0, 2.0, 3.0, 4.0);"
             "uniform float unused = 9.0; uniform float other = 8.0;");
    driver = on;
    int set = 0;
    const auto result = armbat::SetUniformInitialisers(7, values, Symbol, set);
    CheckText(name,
              std::to_string(set) + (result == armbat::UniformInitialiserResult::kSet ? " set:"
                                     : result == armbat::UniformInitialiserResult::kNotLinked
                                         ? " not linked:"
                                         : " pinned:") +
                  driver.calls + " errors=" + std::to_string(driver.errors),
              expected);
}

}  // namespace

int main() {
    Check("uniform initialiser",
          "#ifdef ALPHA_FADE\n\tuniform lowp float alphaFade = 1.0;\n#endif\nvoid main() {}\n",
          "#ifdef ALPHA_FADE\n\tuniform lowp float alphaFade      ;\n#endif\nvoid main() {}\n");
    Check("two declarators and a constructor",
          "uniform vec2 a = vec2(1.0, 2.0), b;\nuniform float c = 3.0;",
          "uniform vec2 a                 , b;\nuniform float c      ;");
    Check("extension after a declaration",
          "precision lowp float;\n#extension GL_OES_standard_derivatives : enable\nvoid main() {}\n",
          "#extension GL_OES_standard_derivatives : enable\nprecision lowp float;\n"
          "                                               \nvoid main() {}\n");
    Check("extension moves under the version",
          "#version 100\nprecision lowp float;\n  #extension GL_A : enable\r\nvoid main() {}",
          "#version 100\n#extension GL_A : enable\nprecision lowp float;\n"
          "                          \r\nvoid main() {}");
    Check("guarded enable moves",
          "float a;\n#ifdef GL_A\n#extension GL_A : enable\n#endif\n",
          "#extension GL_A : enable\nfloat a;\n#ifdef GL_A\n                        \n#endif\n");
    Same("guarded require stays", "float a;\n#ifdef GL_A\n#extension GL_A : require\n#endif\n");
    Same("extension first",
         "// float a;\n/* b\n c */\n#ifdef GL_A\n#extension GL_A : enable\n#endif\nfloat a;\n");
    Same("uniforms used in expressions",
         "uniform vec4 tint;\nuniform float w[4];\nvoid main() { float uniformity = tint.x; "
         "gl_FragColor = tint * uniformity; }\n");
    Same("initialiser in a comment", "uniform float a; // uniform float a = 1.0;\nvoid main() {}\n");
    Same("ES 3.00 is left alone",
         "#version 300 es\nfloat a;\n#extension GL_A : enable\nuniform float b = 1.0;\n");
    Same("empty", "");

    Values("value of the particle shader",
           "#ifdef ALPHA_FADE\n\tuniform lowp float alphaFade = 1.0;\n#endif\nvoid main() {}\n",
           "alphaFade float 1");
    Values("scalars",
           "uniform float a = -.5e-1, b = 2., c = 1, d = 1.5f; uniform int e = -3, f = 0x10;"
           "uniform bool g = true, h = false;",
           "a float -0.05; b float 2; c float 1; d float 1.5; e int -3; f int 16; g bool 1; "
           "h bool 0");
    Values("vector constructors",
           "uniform highp vec4 a = vec4(vec2(1.0, 2), 3.0, true), b = vec4(0.5);"
           "uniform vec3 c = -vec3(1.0, 2.0, 3.0); uniform ivec2 d = ivec2(1.9, -1.9);"
           "uniform vec2 e = vec2(vec4(1.0, 2.0, 3.0, 4.0)); uniform bvec2 f = bvec2(0, 2);",
           "a vec4 1 2 3 1; b vec4 0.5 0.5 0.5 0.5; c vec3 -1 -2 -3; d ivec2 1 -1; e vec2 1 2; "
           "f bvec2 0 1");
    Values("matrix constructors",
           "uniform mat2 a = mat2(1.0, 2.0, 3.0, 4.0), b = mat2(vec2(1.0, 2.0), vec2(3.0, 4.0));"
           "uniform mat3 c = mat3(2.0);",
           "a mat2 1 2 3 4; b mat2 1 2 3 4; c mat3 2 0 0 0 2 0 0 0 2");
    Values("comments and line ends",
           "uniform /* was mediump */ float a // speed\n = /* 2.0 */ 3.0 // = 4.0;\n , b\n= 5.0;",
           "a float 3; b float 5");
    Values("precision behind a macro",
           "#define LOWP lowp\nuniform LOWP vec2 a = vec2(1.0, 2.0);", "a vec2 1 2");
    Values("arrays are not worked out",
           "uniform float a[2] = float[2](1.0, 2.0), b = 1.0; uniform vec4 c[3];", "a ?; b float 1");
    Values("not plain constants",
           "#define ONE 1.0\nconst float k = 2.0;\nuniform float a = ONE, b = k, c = 1.0 / 2.0,"
           " d = sin(1.0), e = 1.0 1.0; uniform sampler2D f = 0;",
           "a ?; b ?; c ?; d ?; e ?; f ?");
    Values("constants of the wrong shape",
           "uniform int a = 1.0; uniform vec4 b = 1.0; uniform vec3 c = vec3(1.0, 2.0);"
           "uniform vec2 d = vec2(1.0, 2.0, 3.0); uniform vec2 e = vec3(1.0);"
           "uniform mat2 f = mat2(mat2(1.0)); uniform int g = 2147483648; uniform vec2 h = vec2();"
           "uniform bool i = -true; uniform float j = 1e99;",
           "a ?; b ?; c ?; d ?; e ?; f ?; g ?; h ?; i ?; j ?");
    Values("deep brackets end", "uniform float a = " + std::string(100000, '(') + ";", "a ?");
    Values("branches that agree",
           "#ifdef A\nuniform lowp float a = 1.0;\n#else\nuniform highp float a = 1.0;\n#endif\n",
           "a float 1");
    Values("branches that differ",
           "#ifdef A\nuniform float a = 1.0;\nuniform float b = 1.0;\n#else\n"
           "uniform float a = 2.0;\nuniform float b;\n#endif\n",
           "a ?; b ?");

    {
        std::vector<armbat::UniformInitialiser> merged;
        std::vector<std::string> conflicts;
        armbat::MergeUniformInitialisers(Read("uniform float a = 1.0, b = 2.0;"), merged, conflicts);
        armbat::MergeUniformInitialisers(Read("uniform float a = 1.0, b = 3.0, c = 4.0;"), merged,
                                         conflicts);
        CheckText("two shaders of a program",
                  Text(merged) + " | " + (conflicts.size() == 1 ? conflicts[0] : "wrong count"),
                  "a float 1; b float 2; c float 4 | b");
    }

    // `other` is an array in this program and `unused` was optimised out.
    Driver es32;
    es32.current = 3;
    es32.uniforms = {{"fade", 0x1406, 1},  {"tint", 0x8b52, 1}, {"lit", 0x8b56, 1},
                     {"other", 0x1406, 2}, {"n", 0x8b54, 1},    {"turn", 0x8b5a, 1}};
    const std::string stored = " fade=0.5 tint=1,1,1,1 lit=1 n=1,-2,3 turn=1,2,3,4";
    Set("ES 3.2 leaves the current program", es32, "5 set:" + stored + " errors=0");
    Driver es2 = es32;
    es2.version = "OpenGL ES 2.0 test";
    Set("ES 2 gives the program back", es2, "5 set: use7" + stored + " use3 errors=0");
    es2.current = 0;
    Set("ES 2 with no program", es2, "5 set: use7" + stored + " use0 errors=0");
    es2.current = 7;
    Set("ES 2 relink of the current program", es2, "5 set:" + stored + " errors=0");
    es2.current = 3;
    es2.current_deleted = 1;
    Set("a deleted current program stays", es2, "0 pinned: errors=0");
    Driver es30 = es32;
    es30.version = "OpenGL ES 3.0 test";
    Set("ES 3.0 gives the program back", es30, "5 set: use7" + stored + " use3 errors=0");
    es30.feedback = 1;
    Set("transform feedback stays", es30, "0 pinned: errors=0");
    es32.linked = 0;
    Set("failed link", es32, "0 not linked: errors=0");
    es32.linked = 1;
    es32.uniforms = {{"tex", 0x8b5e, 1}};
    Set("no such uniform active", es32, "0 set: errors=0");
    std::printf("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}

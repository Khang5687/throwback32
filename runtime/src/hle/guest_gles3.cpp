// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The ES 3.0, 3.1 and 3.2 core calls guest_gles.cpp has no hand-written
// handler for. Their arguments are plain values or guest pointers the driver
// reads or writes in place, so one forwarder per prototype serves them: the
// arena is ordinary host memory, a guest address only needs the arena check.
// Calls whose pointer is a buffer offset, a sync handle, a guest function or
// an array of guest pointers are handled by hand, here or in guest_gles.cpp.
//
// The prototypes come from the NDK's <GLES3/gl32.h>, so the host call has the
// exact host signature. Extension entry points are generated from gl.xml
// (guest_gles_ext.cpp) and registered after these, only where no handler here
// has the name. The guest is armeabi-v7a soft-float: floats arrive as bits in
// core registers, and integers wider than a register never occur by value in
// this list.
//
// The same forwarder serves the ES 1.1 core calls guest_gles.cpp has no
// handler for, the ES 1 OES calls engines import or look up (from
// libGLESv1_CM, <GLES/gl.h> and <GLES/glext.h>), and the OES names of the
// program-binary calls. GLfixed is a 32-bit integer, passed as one.

#include <GLES3/gl32.h>
// The ES 1.1 core and the ES 1 OES calls below, with the same forwarder.
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <GLES/gl.h>
#include <GLES/glext.h>
#include <dlfcn.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "armbat/a32_machine.h"
#include "armbat/hle.h"
#include "armbat/log.h"
#include "gles_ext.h"

namespace armbat {
namespace {

void* CoreSymbol(const char* name) {
    static void* library = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    void* symbol = library != nullptr ? ::dlsym(library, name) : nullptr;
    if (symbol != nullptr) {
        return symbol;
    }
    using GetProcAddress = void* (*)(const char*);
    static const auto get_proc_address = [] {
        void* egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
        return egl != nullptr ? reinterpret_cast<GetProcAddress>(::dlsym(egl, "eglGetProcAddress"))
                              : nullptr;
    }();
    return get_proc_address != nullptr ? get_proc_address(name) : nullptr;
}

// The fixed-function (ES 1.x) calls live in libGLESv1_CM.so; its OES extension
// calls may only come from eglGetProcAddress.
void* Es1Symbol(const char* name) {
    static void* library = dlopen("libGLESv1_CM.so", RTLD_NOW | RTLD_LOCAL);
    void* symbol = library != nullptr ? ::dlsym(library, name) : nullptr;
    if (symbol != nullptr) {
        return symbol;
    }
    using GetProcAddress = void* (*)(const char*);
    static const auto get_proc_address = [] {
        void* egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
        return egl != nullptr ? reinterpret_cast<GetProcAddress>(::dlsym(egl, "eglGetProcAddress"))
                              : nullptr;
    }();
    return get_proc_address != nullptr ? get_proc_address(name) : nullptr;
}

// Logs once per function: a call skipped for a bad guest pointer, or one the
// driver does not have.
void ReportOnce(const char* name, const char* what, HleCall& call) {
    static std::mutex mutex;
    static std::set<std::string> seen;
    const std::lock_guard lock(mutex);
    if (seen.insert(std::string(name) + what).second) {
        ARMBAT_LOG_WARN("Armbat", "gles: %s %s (lr=0x%08x)", name, what,
                        call.Machine().Reg(14));
    }
}

template <typename T>
bool Convert(HleCall& call, std::size_t index, T* out) {
    const std::uint32_t raw = call.Arg(index);
    if constexpr (std::is_pointer_v<T>) {
        if (raw == 0) {
            *out = nullptr;
            return true;
        }
        // The start of the range is checked; the driver touches what the
        // other arguments size, which a guest that is not broken has mapped.
        std::byte* bytes = call.Mapped(raw, 1);
        *out = reinterpret_cast<T>(bytes);
        return bytes != nullptr;
    } else if constexpr (std::is_floating_point_v<T>) {
        float value = 0.0f;
        std::memcpy(&value, &raw, sizeof(value));
        *out = static_cast<T>(value);
        return true;
    } else if constexpr (std::is_signed_v<T> && sizeof(T) <= sizeof(std::int32_t)) {
        *out = static_cast<T>(static_cast<std::int32_t>(raw));
        return true;
    } else {
        // GLenum, GLuint, GLbitfield, GLboolean, and GLintptr / GLsizeiptr,
        // which are byte offsets and sizes the 32-bit guest cannot make negative.
        *out = static_cast<T>(raw);
        return true;
    }
}

template <typename Signature, void* (*Resolve)(const char*) = CoreSymbol>
struct Forwarder;

template <typename R, typename... A, void* (*Resolve)(const char*)>
struct Forwarder<R(A...), Resolve> {
    using Function = R (*)(A...);

    static void Add(HleRegistry& registry, const char* name) {
        // Resolved per name, never in a function-local static: every function
        // with the same prototype shares this instantiation. Resolving twice on
        // a race is harmless; the answer is the same.
        auto cache = std::make_shared<std::atomic<Function>>(nullptr);
        registry.Add(name, [name, cache](HleCall& call) {
            Function function = cache->load(std::memory_order_acquire);
            if (function == nullptr) {
                function = reinterpret_cast<Function>(Resolve(name));
                cache->store(function, std::memory_order_release);
            }
            Invoke(call, name, function, std::index_sequence_for<A...>{});
        });
    }

    template <std::size_t... I>
    static void Invoke(HleCall& call, const char* name, Function function,
                       std::index_sequence<I...>) {
        if (function == nullptr) {
            ReportOnce(name, "is not in the host driver", call);
            call.Return(0);
            return;
        }
        std::tuple<std::remove_cv_t<A>...> args;
        const bool ok = (Convert(call, I, &std::get<I>(args)) && ...);
        if (!ok) {
            ReportOnce(name, "got an unmapped guest pointer; call skipped", call);
            call.Return(0);
            return;
        }
        if constexpr (std::is_void_v<R>) {
            function(std::get<I>(args)...);
        } else {
            call.Return(static_cast<std::uint32_t>(function(std::get<I>(args)...)));
        }
    }
};

// An array of guest string pointers, as host pointers. False when the array or
// one of its strings is not mapped.
bool GuestStrings(HleCall& call, std::uint32_t address, int count,
                  std::vector<const char*>* out) {
    if (count < 0) {
        return false;
    }
    out->clear();
    for (int i = 0; i < count; ++i) {
        std::uint32_t pointer = 0;
        if (!call.CopyIn(address + static_cast<std::uint32_t>(i) * 4u, &pointer,
                         sizeof(pointer))) {
            return false;
        }
        std::byte* text = call.Mapped(pointer, 1);
        if (text == nullptr) {
            return false;
        }
        out->push_back(reinterpret_cast<const char*>(text));
    }
    return true;
}

}  // namespace

void RegisterGlesCoreForwarders(HleRegistry& registry) {
    registry.Add("glGetUniformIndices", [](HleCall& call) {
        static const auto function = reinterpret_cast<decltype(&glGetUniformIndices)>(
            CoreSymbol("glGetUniformIndices"));
        const int count = static_cast<int>(call.Arg(1));
        std::vector<const char*> names;
        std::byte* indices =
            count > 0 ? call.Mapped(call.Arg(3), static_cast<std::size_t>(count) * 4u) : nullptr;
        if (function == nullptr || count <= 0 || indices == nullptr ||
            !GuestStrings(call, call.Arg(2), count, &names)) {
            ReportOnce("glGetUniformIndices", "skipped: bad count or guest pointer", call);
            return;
        }
        function(call.Arg(0), count, names.data(), reinterpret_cast<GLuint*>(indices));
    });
    registry.Add("glCreateShaderProgramv", [](HleCall& call) {
        static const auto function = reinterpret_cast<decltype(&glCreateShaderProgramv)>(
            CoreSymbol("glCreateShaderProgramv"));
        const int count = static_cast<int>(call.Arg(1));
        std::vector<const char*> sources;
        if (function == nullptr || !GuestStrings(call, call.Arg(2), count, &sources)) {
            ReportOnce("glCreateShaderProgramv", "skipped: bad count or guest pointer", call);
            call.Return(0);
            return;
        }
        call.Return(function(call.Arg(0), count, sources.data()));
    });
    // The callback is guest code the driver cannot call. Taking the call and
    // never reporting is what a context without debug output does.
    for (const char* name : {"glDebugMessageCallback", "glDebugMessageCallbackKHR"}) {
        registry.Add(name, [name](HleCall& call) {
            if (call.Arg(0) != 0) {
                ReportOnce(name, "callback is guest code; debug messages are not delivered",
                           call);
            }
        });
    }
    // The pointers glGetPointerv answers for debug output (callback and its
    // argument) are the ones the guest set, and glDebugMessageCallback keeps
    // none. Throwback32: the ES 1 array pointers come from the driver, which
    // holds what the guest passed: an arena address (rebased to the guest's) or
    // an offset into the bound buffer.
    for (const char* name : {"glGetPointerv", "glGetPointervKHR"}) {
        registry.Add(name, [&registry](HleCall& call) {
            static const auto function =
                reinterpret_cast<void (*)(unsigned int, void**)>(CoreSymbol("glGetPointerv"));
            std::uint32_t value = 0;
            const unsigned int pname = call.Arg(0);
            if (pname != 0x8244 && pname != 0x8245 && function != nullptr) {
                void* host = nullptr;
                function(pname, &host);
                const auto pointer = reinterpret_cast<std::uintptr_t>(host);
                const auto base = reinterpret_cast<std::uintptr_t>(registry.Arena().Base());
                if (pointer >= base && pointer - base < registry.Arena().Size()) {
                    value = static_cast<std::uint32_t>(pointer - base);
                } else if (pointer <= 0xffffffffu) {
                    value = static_cast<std::uint32_t>(pointer);
                }
            }
            if (call.Arg(1) != 0) {
                call.CopyOut(call.Arg(1), &value, sizeof(value));
            }
        });
    }

    Forwarder<decltype(glBindSampler)>::Add(registry, "glBindSampler");
    Forwarder<decltype(glCopyBufferSubData)>::Add(registry, "glCopyBufferSubData");
    Forwarder<decltype(glDeleteSamplers)>::Add(registry, "glDeleteSamplers");
    Forwarder<decltype(glGenSamplers)>::Add(registry, "glGenSamplers");
    Forwarder<decltype(glGetActiveUniformBlockName)>::Add(registry, "glGetActiveUniformBlockName");
    Forwarder<decltype(glGetActiveUniformBlockiv)>::Add(registry, "glGetActiveUniformBlockiv");
    Forwarder<decltype(glGetActiveUniformsiv)>::Add(registry, "glGetActiveUniformsiv");
    Forwarder<decltype(glGetBufferParameteri64v)>::Add(registry, "glGetBufferParameteri64v");
    Forwarder<decltype(glGetFragDataLocation)>::Add(registry, "glGetFragDataLocation");
    Forwarder<decltype(glGetInteger64i_v)>::Add(registry, "glGetInteger64i_v");
    // The version and extension count glGetIntegerv answers (GlesOverrideValue
    // in guest_gles.cpp), then the driver for the rest.
    registry.Add("glGetInteger64v", [&registry](HleCall& call) {
        static const auto function =
            reinterpret_cast<void (*)(GLenum, GLint64*)>(CoreSymbol("glGetInteger64v"));
        std::int64_t value = 0;
        if (GlesOverrideValue(registry, call.Arg(0), &value)) {
            call.CopyOut(call.Arg(1), &value, sizeof(value));
            return;
        }
        auto* out = reinterpret_cast<GLint64*>(call.Mapped(call.Arg(1), sizeof(GLint64)));
        if (function == nullptr || out == nullptr) {
            ReportOnce("glGetInteger64v", "got an unmapped guest pointer; call skipped", call);
            return;
        }
        function(call.Arg(0), out);
    });
    Forwarder<decltype(glGetIntegeri_v)>::Add(registry, "glGetIntegeri_v");
    Forwarder<decltype(glGetProgramBinary)>::Add(registry, "glGetProgramBinary");
    Forwarder<decltype(glGetQueryiv)>::Add(registry, "glGetQueryiv");
    Forwarder<decltype(glGetSamplerParameterfv)>::Add(registry, "glGetSamplerParameterfv");
    Forwarder<decltype(glGetSamplerParameteriv)>::Add(registry, "glGetSamplerParameteriv");
    Forwarder<decltype(glGetUniformBlockIndex)>::Add(registry, "glGetUniformBlockIndex");
    Forwarder<decltype(glGetUniformuiv)>::Add(registry, "glGetUniformuiv");
    Forwarder<decltype(glGetVertexAttribIiv)>::Add(registry, "glGetVertexAttribIiv");
    Forwarder<decltype(glGetVertexAttribIuiv)>::Add(registry, "glGetVertexAttribIuiv");
    Forwarder<decltype(glIsQuery)>::Add(registry, "glIsQuery");
    Forwarder<decltype(glIsSampler)>::Add(registry, "glIsSampler");
    Forwarder<decltype(glIsTransformFeedback)>::Add(registry, "glIsTransformFeedback");
    Forwarder<decltype(glPauseTransformFeedback)>::Add(registry, "glPauseTransformFeedback");
    Forwarder<decltype(glProgramBinary)>::Add(registry, "glProgramBinary");
    Forwarder<decltype(glProgramParameteri)>::Add(registry, "glProgramParameteri");
    Forwarder<decltype(glResumeTransformFeedback)>::Add(registry, "glResumeTransformFeedback");
    Forwarder<decltype(glSamplerParameterf)>::Add(registry, "glSamplerParameterf");
    Forwarder<decltype(glSamplerParameterfv)>::Add(registry, "glSamplerParameterfv");
    Forwarder<decltype(glSamplerParameteri)>::Add(registry, "glSamplerParameteri");
    Forwarder<decltype(glSamplerParameteriv)>::Add(registry, "glSamplerParameteriv");
    Forwarder<decltype(glUniform1ui)>::Add(registry, "glUniform1ui");
    Forwarder<decltype(glUniform1uiv)>::Add(registry, "glUniform1uiv");
    Forwarder<decltype(glUniform2ui)>::Add(registry, "glUniform2ui");
    Forwarder<decltype(glUniform2uiv)>::Add(registry, "glUniform2uiv");
    Forwarder<decltype(glUniform3ui)>::Add(registry, "glUniform3ui");
    Forwarder<decltype(glUniform3uiv)>::Add(registry, "glUniform3uiv");
    Forwarder<decltype(glUniform4ui)>::Add(registry, "glUniform4ui");
    Forwarder<decltype(glUniform4uiv)>::Add(registry, "glUniform4uiv");
    Forwarder<decltype(glUniformBlockBinding)>::Add(registry, "glUniformBlockBinding");
    Forwarder<decltype(glUniformMatrix2x3fv)>::Add(registry, "glUniformMatrix2x3fv");
    Forwarder<decltype(glUniformMatrix2x4fv)>::Add(registry, "glUniformMatrix2x4fv");
    Forwarder<decltype(glUniformMatrix3x2fv)>::Add(registry, "glUniformMatrix3x2fv");
    Forwarder<decltype(glUniformMatrix3x4fv)>::Add(registry, "glUniformMatrix3x4fv");
    Forwarder<decltype(glUniformMatrix4x2fv)>::Add(registry, "glUniformMatrix4x2fv");
    Forwarder<decltype(glUniformMatrix4x3fv)>::Add(registry, "glUniformMatrix4x3fv");
    Forwarder<decltype(glVertexAttribI4i)>::Add(registry, "glVertexAttribI4i");
    Forwarder<decltype(glVertexAttribI4iv)>::Add(registry, "glVertexAttribI4iv");
    Forwarder<decltype(glVertexAttribI4ui)>::Add(registry, "glVertexAttribI4ui");
    Forwarder<decltype(glVertexAttribI4uiv)>::Add(registry, "glVertexAttribI4uiv");
    Forwarder<decltype(glActiveShaderProgram)>::Add(registry, "glActiveShaderProgram");
    Forwarder<decltype(glBindImageTexture)>::Add(registry, "glBindImageTexture");
    Forwarder<decltype(glBindProgramPipeline)>::Add(registry, "glBindProgramPipeline");
    Forwarder<decltype(glBindVertexBuffer)>::Add(registry, "glBindVertexBuffer");
    Forwarder<decltype(glDeleteProgramPipelines)>::Add(registry, "glDeleteProgramPipelines");
    Forwarder<decltype(glDispatchCompute)>::Add(registry, "glDispatchCompute");
    Forwarder<decltype(glDispatchComputeIndirect)>::Add(registry, "glDispatchComputeIndirect");
    Forwarder<decltype(glFramebufferParameteri)>::Add(registry, "glFramebufferParameteri");
    Forwarder<decltype(glGenProgramPipelines)>::Add(registry, "glGenProgramPipelines");
    Forwarder<decltype(glGetBooleani_v)>::Add(registry, "glGetBooleani_v");
    Forwarder<decltype(glGetFramebufferParameteriv)>::Add(registry, "glGetFramebufferParameteriv");
    Forwarder<decltype(glGetMultisamplefv)>::Add(registry, "glGetMultisamplefv");
    Forwarder<decltype(glGetProgramInterfaceiv)>::Add(registry, "glGetProgramInterfaceiv");
    Forwarder<decltype(glGetProgramPipelineInfoLog)>::Add(registry, "glGetProgramPipelineInfoLog");
    Forwarder<decltype(glGetProgramPipelineiv)>::Add(registry, "glGetProgramPipelineiv");
    Forwarder<decltype(glGetProgramResourceIndex)>::Add(registry, "glGetProgramResourceIndex");
    Forwarder<decltype(glGetProgramResourceLocation)>::Add(registry, "glGetProgramResourceLocation");
    Forwarder<decltype(glGetProgramResourceName)>::Add(registry, "glGetProgramResourceName");
    Forwarder<decltype(glGetProgramResourceiv)>::Add(registry, "glGetProgramResourceiv");
    Forwarder<decltype(glGetTexLevelParameterfv)>::Add(registry, "glGetTexLevelParameterfv");
    Forwarder<decltype(glGetTexLevelParameteriv)>::Add(registry, "glGetTexLevelParameteriv");
    Forwarder<decltype(glIsProgramPipeline)>::Add(registry, "glIsProgramPipeline");
    Forwarder<decltype(glMemoryBarrier)>::Add(registry, "glMemoryBarrier");
    Forwarder<decltype(glMemoryBarrierByRegion)>::Add(registry, "glMemoryBarrierByRegion");
    Forwarder<decltype(glProgramUniform1f)>::Add(registry, "glProgramUniform1f");
    Forwarder<decltype(glProgramUniform1fv)>::Add(registry, "glProgramUniform1fv");
    Forwarder<decltype(glProgramUniform1i)>::Add(registry, "glProgramUniform1i");
    Forwarder<decltype(glProgramUniform1iv)>::Add(registry, "glProgramUniform1iv");
    Forwarder<decltype(glProgramUniform1ui)>::Add(registry, "glProgramUniform1ui");
    Forwarder<decltype(glProgramUniform1uiv)>::Add(registry, "glProgramUniform1uiv");
    Forwarder<decltype(glProgramUniform2f)>::Add(registry, "glProgramUniform2f");
    Forwarder<decltype(glProgramUniform2fv)>::Add(registry, "glProgramUniform2fv");
    Forwarder<decltype(glProgramUniform2i)>::Add(registry, "glProgramUniform2i");
    Forwarder<decltype(glProgramUniform2iv)>::Add(registry, "glProgramUniform2iv");
    Forwarder<decltype(glProgramUniform2ui)>::Add(registry, "glProgramUniform2ui");
    Forwarder<decltype(glProgramUniform2uiv)>::Add(registry, "glProgramUniform2uiv");
    Forwarder<decltype(glProgramUniform3f)>::Add(registry, "glProgramUniform3f");
    Forwarder<decltype(glProgramUniform3fv)>::Add(registry, "glProgramUniform3fv");
    Forwarder<decltype(glProgramUniform3i)>::Add(registry, "glProgramUniform3i");
    Forwarder<decltype(glProgramUniform3iv)>::Add(registry, "glProgramUniform3iv");
    Forwarder<decltype(glProgramUniform3ui)>::Add(registry, "glProgramUniform3ui");
    Forwarder<decltype(glProgramUniform3uiv)>::Add(registry, "glProgramUniform3uiv");
    Forwarder<decltype(glProgramUniform4f)>::Add(registry, "glProgramUniform4f");
    Forwarder<decltype(glProgramUniform4fv)>::Add(registry, "glProgramUniform4fv");
    Forwarder<decltype(glProgramUniform4i)>::Add(registry, "glProgramUniform4i");
    Forwarder<decltype(glProgramUniform4iv)>::Add(registry, "glProgramUniform4iv");
    Forwarder<decltype(glProgramUniform4ui)>::Add(registry, "glProgramUniform4ui");
    Forwarder<decltype(glProgramUniform4uiv)>::Add(registry, "glProgramUniform4uiv");
    Forwarder<decltype(glProgramUniformMatrix2fv)>::Add(registry, "glProgramUniformMatrix2fv");
    Forwarder<decltype(glProgramUniformMatrix2x3fv)>::Add(registry, "glProgramUniformMatrix2x3fv");
    Forwarder<decltype(glProgramUniformMatrix2x4fv)>::Add(registry, "glProgramUniformMatrix2x4fv");
    Forwarder<decltype(glProgramUniformMatrix3fv)>::Add(registry, "glProgramUniformMatrix3fv");
    Forwarder<decltype(glProgramUniformMatrix3x2fv)>::Add(registry, "glProgramUniformMatrix3x2fv");
    Forwarder<decltype(glProgramUniformMatrix3x4fv)>::Add(registry, "glProgramUniformMatrix3x4fv");
    Forwarder<decltype(glProgramUniformMatrix4fv)>::Add(registry, "glProgramUniformMatrix4fv");
    Forwarder<decltype(glProgramUniformMatrix4x2fv)>::Add(registry, "glProgramUniformMatrix4x2fv");
    Forwarder<decltype(glProgramUniformMatrix4x3fv)>::Add(registry, "glProgramUniformMatrix4x3fv");
    Forwarder<decltype(glSampleMaski)>::Add(registry, "glSampleMaski");
    Forwarder<decltype(glTexStorage2DMultisample)>::Add(registry, "glTexStorage2DMultisample");
    Forwarder<decltype(glUseProgramStages)>::Add(registry, "glUseProgramStages");
    Forwarder<decltype(glValidateProgramPipeline)>::Add(registry, "glValidateProgramPipeline");
    Forwarder<decltype(glVertexAttribBinding)>::Add(registry, "glVertexAttribBinding");
    Forwarder<decltype(glVertexAttribFormat)>::Add(registry, "glVertexAttribFormat");
    Forwarder<decltype(glVertexAttribIFormat)>::Add(registry, "glVertexAttribIFormat");
    Forwarder<decltype(glVertexBindingDivisor)>::Add(registry, "glVertexBindingDivisor");
    Forwarder<decltype(glBlendBarrier)>::Add(registry, "glBlendBarrier");
    Forwarder<decltype(glBlendEquationSeparatei)>::Add(registry, "glBlendEquationSeparatei");
    Forwarder<decltype(glBlendEquationi)>::Add(registry, "glBlendEquationi");
    Forwarder<decltype(glBlendFuncSeparatei)>::Add(registry, "glBlendFuncSeparatei");
    Forwarder<decltype(glBlendFunci)>::Add(registry, "glBlendFunci");
    Forwarder<decltype(glColorMaski)>::Add(registry, "glColorMaski");
    Forwarder<decltype(glCopyImageSubData)>::Add(registry, "glCopyImageSubData");
    Forwarder<decltype(glDebugMessageControl)>::Add(registry, "glDebugMessageControl");
    Forwarder<decltype(glDebugMessageInsert)>::Add(registry, "glDebugMessageInsert");
    Forwarder<decltype(glDisablei)>::Add(registry, "glDisablei");
    Forwarder<decltype(glEnablei)>::Add(registry, "glEnablei");
    Forwarder<decltype(glFramebufferTexture)>::Add(registry, "glFramebufferTexture");
    Forwarder<decltype(glGetDebugMessageLog)>::Add(registry, "glGetDebugMessageLog");
    Forwarder<decltype(glGetGraphicsResetStatus)>::Add(registry, "glGetGraphicsResetStatus");
    Forwarder<decltype(glGetObjectLabel)>::Add(registry, "glGetObjectLabel");
    Forwarder<decltype(glGetSamplerParameterIiv)>::Add(registry, "glGetSamplerParameterIiv");
    Forwarder<decltype(glGetSamplerParameterIuiv)>::Add(registry, "glGetSamplerParameterIuiv");
    Forwarder<decltype(glGetTexParameterIiv)>::Add(registry, "glGetTexParameterIiv");
    Forwarder<decltype(glGetTexParameterIuiv)>::Add(registry, "glGetTexParameterIuiv");
    Forwarder<decltype(glGetnUniformfv)>::Add(registry, "glGetnUniformfv");
    Forwarder<decltype(glGetnUniformiv)>::Add(registry, "glGetnUniformiv");
    Forwarder<decltype(glGetnUniformuiv)>::Add(registry, "glGetnUniformuiv");
    Forwarder<decltype(glIsEnabledi)>::Add(registry, "glIsEnabledi");
    Forwarder<decltype(glMinSampleShading)>::Add(registry, "glMinSampleShading");
    Forwarder<decltype(glObjectLabel)>::Add(registry, "glObjectLabel");
    Forwarder<decltype(glPatchParameteri)>::Add(registry, "glPatchParameteri");
    Forwarder<decltype(glPopDebugGroup)>::Add(registry, "glPopDebugGroup");
    Forwarder<decltype(glPrimitiveBoundingBox)>::Add(registry, "glPrimitiveBoundingBox");
    Forwarder<decltype(glPushDebugGroup)>::Add(registry, "glPushDebugGroup");
    Forwarder<decltype(glSamplerParameterIiv)>::Add(registry, "glSamplerParameterIiv");
    Forwarder<decltype(glSamplerParameterIuiv)>::Add(registry, "glSamplerParameterIuiv");
    Forwarder<decltype(glTexBuffer)>::Add(registry, "glTexBuffer");
    Forwarder<decltype(glTexBufferRange)>::Add(registry, "glTexBufferRange");
    Forwarder<decltype(glTexParameterIiv)>::Add(registry, "glTexParameterIiv");
    Forwarder<decltype(glTexParameterIuiv)>::Add(registry, "glTexParameterIuiv");
    Forwarder<decltype(glTexStorage3DMultisample)>::Add(registry, "glTexStorage3DMultisample");

    // Throwback32: the OES names of the ES 3.0 program-binary calls, which ES 2
    // engines import (Halfbrick's), from the same driver.
    Forwarder<decltype(glGetProgramBinary)>::Add(registry, "glGetProgramBinaryOES");
    Forwarder<decltype(glProgramBinary)>::Add(registry, "glProgramBinaryOES");

    // Throwback32: the rest of the ES 1.1 core (queries and fixed-point forms
    // that guest_gles.cpp has no handler for) and the ES 1 OES calls engines
    // import or look up, all forwarded to libGLESv1_CM.
    Forwarder<decltype(glClearColorx), Es1Symbol>::Add(registry, "glClearColorx");
    Forwarder<decltype(glGetClipPlanef), Es1Symbol>::Add(registry, "glGetClipPlanef");
    Forwarder<decltype(glGetClipPlanex), Es1Symbol>::Add(registry, "glGetClipPlanex");
    Forwarder<decltype(glGetFixedv), Es1Symbol>::Add(registry, "glGetFixedv");
    Forwarder<decltype(glGetLightfv), Es1Symbol>::Add(registry, "glGetLightfv");
    Forwarder<decltype(glGetLightxv), Es1Symbol>::Add(registry, "glGetLightxv");
    Forwarder<decltype(glGetMaterialfv), Es1Symbol>::Add(registry, "glGetMaterialfv");
    Forwarder<decltype(glGetMaterialxv), Es1Symbol>::Add(registry, "glGetMaterialxv");
    Forwarder<decltype(glGetTexEnvfv), Es1Symbol>::Add(registry, "glGetTexEnvfv");
    Forwarder<decltype(glGetTexEnviv), Es1Symbol>::Add(registry, "glGetTexEnviv");
    Forwarder<decltype(glGetTexEnvxv), Es1Symbol>::Add(registry, "glGetTexEnvxv");
    Forwarder<decltype(glGetTexParameterxv), Es1Symbol>::Add(registry, "glGetTexParameterxv");
    Forwarder<decltype(glLineWidthx), Es1Symbol>::Add(registry, "glLineWidthx");
    Forwarder<decltype(glLogicOp), Es1Symbol>::Add(registry, "glLogicOp");
    Forwarder<decltype(glMultiTexCoord4f), Es1Symbol>::Add(registry, "glMultiTexCoord4f");
    Forwarder<decltype(glMultiTexCoord4x), Es1Symbol>::Add(registry, "glMultiTexCoord4x");
    Forwarder<decltype(glPointParameterx), Es1Symbol>::Add(registry, "glPointParameterx");
    Forwarder<decltype(glPointParameterxv), Es1Symbol>::Add(registry, "glPointParameterxv");
    Forwarder<decltype(glPointSizex), Es1Symbol>::Add(registry, "glPointSizex");
    Forwarder<decltype(glPolygonOffsetx), Es1Symbol>::Add(registry, "glPolygonOffsetx");
    Forwarder<decltype(glSampleCoveragex), Es1Symbol>::Add(registry, "glSampleCoveragex");
    Forwarder<decltype(glTexEnviv), Es1Symbol>::Add(registry, "glTexEnviv");
    Forwarder<decltype(glTexParameterx), Es1Symbol>::Add(registry, "glTexParameterx");
    Forwarder<decltype(glTexParameterxv), Es1Symbol>::Add(registry, "glTexParameterxv");
    Forwarder<decltype(glGenerateMipmapOES), Es1Symbol>::Add(registry, "glGenerateMipmapOES");
    Forwarder<decltype(glBlendEquationOES), Es1Symbol>::Add(registry, "glBlendEquationOES");
    Forwarder<decltype(glBlendEquationSeparateOES), Es1Symbol>::Add(registry,
                                             "glBlendEquationSeparateOES");
    Forwarder<decltype(glBlendFuncSeparateOES), Es1Symbol>::Add(registry, "glBlendFuncSeparateOES");
    Forwarder<decltype(glDrawTexsOES), Es1Symbol>::Add(registry, "glDrawTexsOES");
    Forwarder<decltype(glDrawTexiOES), Es1Symbol>::Add(registry, "glDrawTexiOES");
    Forwarder<decltype(glDrawTexxOES), Es1Symbol>::Add(registry, "glDrawTexxOES");
    Forwarder<decltype(glDrawTexfOES), Es1Symbol>::Add(registry, "glDrawTexfOES");
    Forwarder<decltype(glDrawTexsvOES), Es1Symbol>::Add(registry, "glDrawTexsvOES");
    Forwarder<decltype(glDrawTexivOES), Es1Symbol>::Add(registry, "glDrawTexivOES");
    Forwarder<decltype(glDrawTexxvOES), Es1Symbol>::Add(registry, "glDrawTexxvOES");
    Forwarder<decltype(glDrawTexfvOES), Es1Symbol>::Add(registry, "glDrawTexfvOES");
    Forwarder<decltype(glTexGenfOES), Es1Symbol>::Add(registry, "glTexGenfOES");
    Forwarder<decltype(glTexGenfvOES), Es1Symbol>::Add(registry, "glTexGenfvOES");
    Forwarder<decltype(glTexGeniOES), Es1Symbol>::Add(registry, "glTexGeniOES");
    Forwarder<decltype(glTexGenivOES), Es1Symbol>::Add(registry, "glTexGenivOES");
    Forwarder<decltype(glTexGenxOES), Es1Symbol>::Add(registry, "glTexGenxOES");
    Forwarder<decltype(glTexGenxvOES), Es1Symbol>::Add(registry, "glTexGenxvOES");
    Forwarder<decltype(glGetTexGenfvOES), Es1Symbol>::Add(registry, "glGetTexGenfvOES");
    Forwarder<decltype(glGetTexGenivOES), Es1Symbol>::Add(registry, "glGetTexGenivOES");
    Forwarder<decltype(glGetTexGenxvOES), Es1Symbol>::Add(registry, "glGetTexGenxvOES");
    Forwarder<decltype(glQueryMatrixxOES), Es1Symbol>::Add(registry, "glQueryMatrixxOES");
}

}  // namespace armbat

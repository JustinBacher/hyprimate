#pragma once

// Tracy instrumentation is present only in explicitly enabled development builds.
// Include as "shared/Trace.hpp"; disabled macros do not evaluate their arguments.
#include <condition_variable>  // IWYU pragma: keep

#if defined(HYPRIMATE_TRACY_ENABLED) && HYPRIMATE_TRACY_ENABLED

#include <cstring>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <tracy/Tracy.hpp>

// EGL/egl.h declares eglGetProcAddress when it is reachable; declare the entry
// point itself otherwise so GPU-zone translation units never depend on EGL
// include paths. __has_include and a later #include <EGL/egl.h> in the same
// translation unit use the same search path, so the two forms never mix.
#if defined(__has_include)
#if __has_include(<EGL/egl.h>)
#include <EGL/egl.h>
#else
extern "C" void *eglGetProcAddress(const char *procname);
#endif
#else
extern "C" void *eglGetProcAddress(const char *procname);
#endif

namespace hyprimate::trace {
    inline void *resolve_gl_entry(const char *name) noexcept {
        // EGL returns __eglMustCastToProperFunctionPointerType; cast through void *.
        return reinterpret_cast<void *>(eglGetProcAddress(name));
    }

    // GPU timestamps require GL_EXT_disjoint_timer_query. Tracy's GLES GPU path
    // calls the extension entry points by name; the Khronos headers only declare
    // them under GL_GLEXT_PROTOTYPES, so neither static prototypes nor static
    // library linkage may be assumed. Availability is checked against the live
    // context and the entry points are resolved through EGL at runtime.
    inline bool gpu_extension_available() noexcept {
        static thread_local const bool available = [] {
            const auto *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
            return extensions != nullptr &&
                   std::strstr(extensions, "GL_EXT_disjoint_timer_query") != nullptr &&
                   resolve_gl_entry("glQueryCounterEXT") != nullptr &&
                   resolve_gl_entry("glGetQueryObjectivEXT") != nullptr &&
                   resolve_gl_entry("glGetQueryObjectui64vEXT") != nullptr;
        }();
        return available;
    }

    inline bool &gpu_context_state() noexcept {
        static thread_local bool created = false;
        return created;
    }
}  // namespace hyprimate::trace

// Internal-linkage trampolines for the exact names TracyOpenGL.hpp calls after
// mapping gl* to gl*EXT. They dispatch through the runtime-resolved entry
// points and must be declared before TracyOpenGL.hpp is included.
[[maybe_unused]] static void glGetQueryObjectivEXT(GLuint id, GLenum pname, GLint *params) {
    using Fn = void (*)(GLuint, GLenum, GLint *);
    static Fn entry =
        reinterpret_cast<Fn>(hyprimate::trace::resolve_gl_entry("glGetQueryObjectivEXT"));
    if (entry != nullptr) entry(id, pname, params);
}

[[maybe_unused]] static void glGetQueryObjectui64vEXT(GLuint id, GLenum pname, GLuint64 *params) {
    using Fn = void (*)(GLuint, GLenum, GLuint64 *);
    static Fn entry =
        reinterpret_cast<Fn>(hyprimate::trace::resolve_gl_entry("glGetQueryObjectui64vEXT"));
    if (entry != nullptr) entry(id, pname, params);
}

[[maybe_unused]] static void glQueryCounterEXT(GLuint id, GLenum target) {
    using Fn = void (*)(GLuint, GLenum);
    static Fn entry = reinterpret_cast<Fn>(hyprimate::trace::resolve_gl_entry("glQueryCounterEXT"));
    if (entry != nullptr) entry(id, target);
}

#include <tracy/TracyOpenGL.hpp>

namespace hyprimate::trace {
    inline void set_thread_name(const char *name) noexcept {
        tracy::SetThreadName(name);
    }

    inline void ensure_gpu_context() noexcept {
        bool &created = gpu_context_state();
        if (created || !gpu_extension_available()) return;
        created = true;
        TracyGpuContext;
        static constexpr char name[] = "Hyprimate compositor";
        TracyGpuContextName(name, sizeof(name) - 1);
    }

    inline bool gpu_zone_active() noexcept {
        return gpu_context_state() && gpu_extension_available();
    }
}  // namespace hyprimate::trace

#define HYPRIMATE_TRACE_ZONE(name) ZoneScopedN(name)
#define HYPRIMATE_TRACE_FRAME_MARK(name) FrameMarkNamed(name)
#define HYPRIMATE_TRACE_LOCKABLE(type, variable, name) TracyLockableN(type, variable, name)
// tracy::Lockable is BasicLockable only: std::condition_variable rejects it,
// so Tracy builds pair the lockable with condition_variable_any.
#define HYPRIMATE_TRACE_CONDITION_VARIABLE(variable) std::condition_variable_any variable
// The GPU zone scope stays compiled in; its active flag keeps every GL query
// off unless the timestamp extension resolved at runtime. The source location
// lives in static storage because Tracy dereferences it from the server side.
#define HYPRIMATE_TRACE_GPU_ZONE(name)                                     \
    static constexpr tracy::SourceLocationData hyprimate_gpu_zone_source_{ \
        name, __func__, __FILE__, static_cast<uint32_t>(__LINE__), 0};     \
    ::tracy::GpuCtxScope hyprimate_gpu_zone_ {                             \
        &hyprimate_gpu_zone_source_, ::hyprimate::trace::gpu_zone_active() \
    }
#define HYPRIMATE_TRACE_GPU_FRAME_BEGIN(current)                          \
    do {                                                                  \
        if ((current) && ::hyprimate::trace::gpu_extension_available()) { \
            ::hyprimate::trace::ensure_gpu_context();                     \
            TracyGpuCollect;                                              \
        }                                                                 \
    } while (false)

#else

// Tracing macros need caller-scope declarations and zero-cost disabled builds.
// NOLINTBEGIN(cppcoreguidelines-macro-usage)

#define HYPRIMATE_TRACE_ZONE(name) ((void)0)
#define HYPRIMATE_TRACE_FRAME_MARK(name) ((void)0)
#define HYPRIMATE_TRACE_LOCKABLE(type, variable, name) type variable
#define HYPRIMATE_TRACE_CONDITION_VARIABLE(variable) std::condition_variable variable
#define HYPRIMATE_TRACE_GPU_ZONE(name) ((void)0)
#define HYPRIMATE_TRACE_GPU_FRAME_BEGIN(current) ((void)0)

// NOLINTEND(cppcoreguidelines-macro-usage)

namespace hyprimate::trace {
    inline void set_thread_name(const char * /*unused*/) noexcept {
    }
    inline void ensure_gpu_context() noexcept {
    }
    inline bool gpu_extension_available() noexcept {
        return false;
    }
    inline bool gpu_zone_active() noexcept {
        return false;
    }
}  // namespace hyprimate::trace

#endif

#pragma once

#include <array>
#include <string>
#include <string_view>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "gl/EglContext.hpp"

namespace hyprimate::gl {
    // GL_SAMPLE_MASK is ES 3.1+ and absent from the strict ES 3.0 header.
    inline constexpr GLenum SAMPLE_MASK = 0x8E51;

    // Injected procedure resolver, compatible with eglGetProcAddress.
    // A null return means the entry point is unavailable (fail-closed).
    using ProcResolver = void *(*)(const char *);

    inline void *default_proc_address(const char *name) {
        return reinterpret_cast<void *>(eglGetProcAddress(name));
    }

    // Presence of the per-draw-buffer indexed entry points, by path.
    struct SIndexedCaps {
        bool core = false;  // ES 3.2 core names ("glEnablei", ...)
        bool ext = false;  // GL_EXT_draw_buffers_indexed advertised
        bool oes = false;  // GL_OES_draw_buffers_indexed advertised
        [[nodiscard]] bool any() const noexcept {
            return core || ext || oes;
        }
        bool operator==(const SIndexedCaps &) const noexcept = default;
    };

    struct SViewportCaps {
        bool oes = false;  // GL_OES_viewport_array advertised
        bool nv = false;  // GL_NV_viewport_array advertised
        [[nodiscard]] bool any() const noexcept {
            return oes || nv;
        }
    };

    // Per-draw-buffer indexed blend/color-mask entry points. One table is
    // shared by raw GL, the shader runtime, and compute raster.
    struct SIndexedEntryPoints {
        using Enable = void(GL_APIENTRYP)(GLenum, GLuint);
        using IsEnabled = GLboolean(GL_APIENTRYP)(GLenum, GLuint);
        using Mask = void(GL_APIENTRYP)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
        using Equation = void(GL_APIENTRYP)(GLuint, GLenum, GLenum);
        using EquationSingle = void(GL_APIENTRYP)(GLuint, GLenum);
        using Factors = void(GL_APIENTRYP)(GLuint, GLenum, GLenum, GLenum, GLenum);
        Enable enable_slot = nullptr, disable_slot = nullptr;
        IsEnabled enabled_slot = nullptr;
        Mask mask_slot = nullptr;
        Equation equation_slot = nullptr;
        EquationSingle equation_single = nullptr;
        Factors factors_slot = nullptr;

        [[nodiscard]] bool valid() const noexcept {
            return enable_slot != nullptr && disable_slot != nullptr && enabled_slot != nullptr &&
                   mask_slot != nullptr && equation_slot != nullptr && equation_single != nullptr &&
                   factors_slot != nullptr;
        }
        // The mask and blend enables a raster state guard requires; blend
        // equation and factor slots are best effort and may stay null.
        [[nodiscard]] bool state_valid() const noexcept {
            return enable_slot != nullptr && disable_slot != nullptr && enabled_slot != nullptr &&
                   mask_slot != nullptr;
        }
        void clear() noexcept {
            *this = SIndexedEntryPoints{};
        }
    };

    using ColorMask = std::array<GLboolean, 4>;
    inline constexpr ColorMask FULL_COLOR_MASK{GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

    inline ColorMask read_color_mask() {
        ColorMask mask{};
        glGetBooleanv(GL_COLOR_WRITEMASK, mask.data());
        return mask;
    }

    inline ColorMask read_color_mask(GLuint slot) {
        std::array<GLint, 4> bits{};
        glGetIntegeri_v(GL_COLOR_WRITEMASK, slot, bits.data());
        return {bits[0] != 0, bits[1] != 0, bits[2] != 0, bits[3] != 0};
    }

    inline void write_color_mask(const ColorMask &mask) {
        glColorMask(mask[0], mask[1], mask[2], mask[3]);
    }

    inline void write_color_mask(
        SIndexedEntryPoints::Mask indexed, GLuint slot, const ColorMask &mask) {
        indexed(slot, mask[0], mask[1], mask[2], mask[3]);
    }

    // Per-draw-buffer indexed viewport/scissor/depth entry points.
    struct SViewportEntryPoints {
        using GetFloatIndexed = void(GL_APIENTRYP)(GLenum, GLuint, GLfloat *);
        using GetIntegerIndexed = void(GL_APIENTRYP)(GLenum, GLuint, GLint *);
        using ViewportIndexed = void(GL_APIENTRYP)(GLuint, const GLfloat *);
        using ScissorIndexed = void(GL_APIENTRYP)(GLuint, GLint, GLint, GLsizei, GLsizei);
        using DepthRangeIndexed = void(GL_APIENTRYP)(GLuint, GLfloat, GLfloat);
        GetFloatIndexed get_float_indexed = nullptr;
        GetIntegerIndexed get_integer_indexed = nullptr;
        ViewportIndexed viewport_indexed = nullptr;
        ScissorIndexed scissor_indexed = nullptr;
        DepthRangeIndexed depth_range_indexed = nullptr;
        SIndexedEntryPoints::Enable scissor_enable = nullptr, scissor_disable = nullptr;
        SIndexedEntryPoints::IsEnabled scissor_enabled = nullptr;

        [[nodiscard]] bool valid() const noexcept {
            return get_float_indexed != nullptr && get_integer_indexed != nullptr &&
                   viewport_indexed != nullptr && scissor_indexed != nullptr &&
                   depth_range_indexed != nullptr && scissor_enable != nullptr &&
                   scissor_disable != nullptr && scissor_enabled != nullptr;
        }
        // Indexed viewport get/set plus the scissor enables a raster state
        // guard requires; integer, scissor and depth slots may stay null.
        [[nodiscard]] bool state_valid() const noexcept {
            return get_float_indexed != nullptr && viewport_indexed != nullptr &&
                   scissor_enable != nullptr && scissor_disable != nullptr &&
                   scissor_enabled != nullptr;
        }
        void clear() noexcept {
            *this = SViewportEntryPoints{};
        }
    };

    // Load one suffix path; true only when the required slots resolved. With
    // `require_all` false only the mask and blend enables are required and
    // the remaining slots stay best effort.
    template <typename Resolve>
    bool load_indexed(
        SIndexedEntryPoints &table, Resolve resolve, const char *suffix, bool require_all = true) {
        if (resolve == nullptr) {
            return false;
        }
        const auto proc = [&](const char *name) {
            return resolve((std::string(name) + suffix).c_str());
        };
        table.enable_slot = reinterpret_cast<SIndexedEntryPoints::Enable>(proc("glEnablei"));
        table.disable_slot = reinterpret_cast<SIndexedEntryPoints::Enable>(proc("glDisablei"));
        table.enabled_slot = reinterpret_cast<SIndexedEntryPoints::IsEnabled>(proc("glIsEnabledi"));
        table.mask_slot = reinterpret_cast<SIndexedEntryPoints::Mask>(proc("glColorMaski"));
        table.equation_slot =
            reinterpret_cast<SIndexedEntryPoints::Equation>(proc("glBlendEquationSeparatei"));
        table.equation_single =
            reinterpret_cast<SIndexedEntryPoints::EquationSingle>(proc("glBlendEquationi"));
        table.factors_slot =
            reinterpret_cast<SIndexedEntryPoints::Factors>(proc("glBlendFuncSeparatei"));
        return require_all ? table.valid() : table.state_valid();
    }

    // Load the viewport path. When `shared` is given, the scissor enable trio
    // is taken from the indexed table instead of resolving suffixed names.
    // With `require_all` false only the indexed viewport get/set and scissor
    // enables the raster state guard requires must resolve.
    template <typename Resolve>
    bool load_viewport(SViewportEntryPoints &table,
        Resolve resolve,
        const char *suffix,
        const SIndexedEntryPoints *shared,
        bool require_all = true) {
        if (resolve == nullptr) {
            return false;
        }
        const auto proc = [&](const char *name) {
            return resolve((std::string(name) + suffix).c_str());
        };
        table.get_float_indexed =
            reinterpret_cast<SViewportEntryPoints::GetFloatIndexed>(proc("glGetFloati_v"));
        table.get_integer_indexed = &glGetIntegeri_v;
        table.viewport_indexed =
            reinterpret_cast<SViewportEntryPoints::ViewportIndexed>(proc("glViewportIndexedfv"));
        table.scissor_indexed =
            reinterpret_cast<SViewportEntryPoints::ScissorIndexed>(proc("glScissorIndexed"));
        table.depth_range_indexed =
            reinterpret_cast<SViewportEntryPoints::DepthRangeIndexed>(proc("glDepthRangeIndexedf"));
        if (shared != nullptr) {
            table.scissor_enable = shared->enable_slot;
            table.scissor_disable = shared->disable_slot;
            table.scissor_enabled = shared->enabled_slot;
        } else {
            table.scissor_enable = reinterpret_cast<SIndexedEntryPoints::Enable>(proc("glEnablei"));
            table.scissor_disable =
                reinterpret_cast<SIndexedEntryPoints::Enable>(proc("glDisablei"));
            table.scissor_enabled =
                reinterpret_cast<SIndexedEntryPoints::IsEnabled>(proc("glIsEnabledi"));
        }
        return require_all ? table.valid() : table.state_valid();
    }

    // Resolve by precedence core, then EXT, then OES. With no capability
    // advertised the table stays empty and resolution succeeds vacuously;
    // with any capability advertised, failure to load a complete required
    // path is fail-closed (cleared table, false).
    template <typename Resolve>
    bool resolve_indexed(
        SIndexedEntryPoints &table, SIndexedCaps caps, Resolve resolve, bool require_all = true) {
        table.clear();
        if (!caps.any()) {
            return true;
        }
        if (resolve == nullptr) {
            return false;
        }
        if (caps.core && load_indexed(table, resolve, "", require_all)) {
            return true;
        }
        if (caps.ext && load_indexed(table, resolve, "EXT", require_all)) {
            return true;
        }
        if (caps.oes && load_indexed(table, resolve, "OES", require_all)) {
            return true;
        }
        table.clear();
        return false;
    }

    template <typename Resolve>
    bool resolve_viewport(SViewportEntryPoints &table,
        SViewportCaps caps,
        const SIndexedEntryPoints *shared,
        Resolve resolve,
        bool require_all = true) {
        table.clear();
        if (!caps.any()) {
            return true;
        }
        if (resolve == nullptr) {
            return false;
        }
        if (caps.oes && load_viewport(table, resolve, "OES", shared, require_all)) {
            return true;
        }
        if (caps.nv && load_viewport(table, resolve, "NV", nullptr, require_all)) {
            return true;
        }
        table.clear();
        return false;
    }

    struct SVertexArrayObjectEntryPoints {
        using Generate = void(GL_APIENTRYP)(GLsizei, GLuint *);
        using Delete = void(GL_APIENTRYP)(GLsizei, const GLuint *);
        using Bind = void(GL_APIENTRYP)(GLuint);
        using Is = GLboolean(GL_APIENTRYP)(GLuint);
        Generate generate = nullptr;
        Delete remove = nullptr;
        Bind bind = nullptr;
        Is is_vertex_array = nullptr;

        [[nodiscard]] bool valid() const noexcept {
            return generate != nullptr && remove != nullptr && bind != nullptr &&
                   is_vertex_array != nullptr;
        }
        void clear() noexcept {
            *this = SVertexArrayObjectEntryPoints{};
        }
    };

    struct SInstancedArraysEntryPoints {
        using DrawArrays = void(GL_APIENTRYP)(GLenum, GLint, GLsizei, GLsizei);
        using DrawElements = void(GL_APIENTRYP)(GLenum, GLsizei, GLenum, const void *, GLsizei);
        using VertexAttribDivisor = void(GL_APIENTRYP)(GLuint, GLuint);
        enum class Path { none, ext, angle };
        DrawArrays draw_arrays = nullptr;
        DrawElements draw_elements = nullptr;
        VertexAttribDivisor vertex_attrib_divisor = nullptr;
        Path path = Path::none;

        [[nodiscard]] bool valid() const noexcept {
            return draw_arrays != nullptr && draw_elements != nullptr &&
                   vertex_attrib_divisor != nullptr && path != Path::none;
        }
        void clear() noexcept {
            *this = SInstancedArraysEntryPoints{};
        }
    };

    struct SDrawBuffersEntryPoints {
        using DrawBuffers = void(GL_APIENTRYP)(GLsizei, const GLenum *);
        DrawBuffers draw_buffers = nullptr;

        [[nodiscard]] bool valid() const noexcept {
            return draw_buffers != nullptr;
        }
        void clear() noexcept {
            *this = SDrawBuffersEntryPoints{};
        }
    };

    template <typename Function>
    [[nodiscard]] inline Function resolve_suffixed_proc(
        ProcResolver resolve, const char *name, const char *suffix) {
        return reinterpret_cast<Function>(resolve((std::string(name) + suffix).c_str()));
    }

    inline bool load_vertex_array_object(
        SVertexArrayObjectEntryPoints &table, ProcResolver resolve) {
        if (resolve == nullptr) return false;
        table.generate = resolve_suffixed_proc<SVertexArrayObjectEntryPoints::Generate>(
            resolve, "glGenVertexArrays", "OES");
        table.remove = resolve_suffixed_proc<SVertexArrayObjectEntryPoints::Delete>(
            resolve, "glDeleteVertexArrays", "OES");
        table.bind = resolve_suffixed_proc<SVertexArrayObjectEntryPoints::Bind>(
            resolve, "glBindVertexArray", "OES");
        table.is_vertex_array = resolve_suffixed_proc<SVertexArrayObjectEntryPoints::Is>(
            resolve, "glIsVertexArray", "OES");
        return table.valid();
    }

    inline bool resolve_vertex_array_object(
        SVertexArrayObjectEntryPoints &table, bool advertised, ProcResolver resolve) {
        table.clear();
        if (!advertised) return true;
        if (load_vertex_array_object(table, resolve)) return true;
        table.clear();
        return false;
    }

    inline bool load_instanced_arrays(SInstancedArraysEntryPoints &table,
        ProcResolver resolve,
        const char *suffix,
        SInstancedArraysEntryPoints::Path path) {
        if (resolve == nullptr) return false;
        table.draw_arrays = resolve_suffixed_proc<SInstancedArraysEntryPoints::DrawArrays>(
            resolve, "glDrawArraysInstanced", suffix);
        table.draw_elements = resolve_suffixed_proc<SInstancedArraysEntryPoints::DrawElements>(
            resolve, "glDrawElementsInstanced", suffix);
        table.vertex_attrib_divisor =
            resolve_suffixed_proc<SInstancedArraysEntryPoints::VertexAttribDivisor>(
                resolve, "glVertexAttribDivisor", suffix);
        if (!table.draw_arrays || !table.draw_elements || !table.vertex_attrib_divisor)
            return false;
        table.path = path;
        return true;
    }

    inline bool resolve_instanced_arrays(SInstancedArraysEntryPoints &table,
        bool ext_advertised,
        bool angle_advertised,
        ProcResolver resolve) {
        table.clear();
        if (!ext_advertised && !angle_advertised) return true;
        if (ext_advertised &&
            load_instanced_arrays(table, resolve, "EXT", SInstancedArraysEntryPoints::Path::ext))
            return true;
        if (angle_advertised &&
            load_instanced_arrays(
                table, resolve, "ANGLE", SInstancedArraysEntryPoints::Path::angle))
            return true;
        table.clear();
        return false;
    }

    inline bool load_draw_buffers(SDrawBuffersEntryPoints &table, ProcResolver resolve) {
        if (resolve == nullptr) return false;
        table.draw_buffers = resolve_suffixed_proc<SDrawBuffersEntryPoints::DrawBuffers>(
            resolve, "glDrawBuffers", "EXT");
        return table.valid();
    }

    inline bool resolve_draw_buffers(
        SDrawBuffersEntryPoints &table, bool advertised, ProcResolver resolve) {
        table.clear();
        if (!advertised) return true;
        if (load_draw_buffers(table, resolve)) return true;
        table.clear();
        return false;
    }

    [[nodiscard]] inline bool has_extension(std::string_view extensions, std::string_view wanted) {
        std::size_t pos = 0;
        while (pos < extensions.size()) {
            const auto end = extensions.find(' ', pos);
            const auto length = end == std::string_view::npos ? extensions.size() - pos : end - pos;
            if (extensions.substr(pos, length) == wanted) {
                return true;
            }
            if (end == std::string_view::npos) {
                break;
            }
            pos = end + 1;
        }
        return false;
    }

    [[nodiscard]] inline SIndexedCaps indexed_capabilities(
        GLint major, GLint minor, std::string_view extensions) {
        SIndexedCaps caps;
        caps.core = major > 3 || (major == 3 && minor >= 2);
        caps.ext = has_extension(extensions, "GL_EXT_draw_buffers_indexed");
        caps.oes = has_extension(extensions, "GL_OES_draw_buffers_indexed");
        return caps;
    }

    struct RawGlCapabilities {
        EglContextId owner;
        SIndexedCaps indexed;
        SIndexedEntryPoints entry_points;
        GLint draw_buffers = 0;
        bool sample_mask = false;
    };

    // One snapshot for the current EGL display/context, shared by all raw scopes.
    [[nodiscard]] inline const RawGlCapabilities &current_raw_gl_capabilities() {
        static thread_local RawGlCapabilities cache;
        const EglContextId owner{eglGetCurrentDisplay(), eglGetCurrentContext()};
        if (owner == cache.owner) return cache;
        cache = {};
        cache.owner = owner;
        if (!owner.valid() || eglQueryAPI() != EGL_OPENGL_ES_API) return cache;
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        const auto *raw = glGetString(GL_EXTENSIONS);
        const std::string_view extensions = raw ? reinterpret_cast<const char *>(raw) : "";
        cache.indexed = indexed_capabilities(major, minor, extensions);
        cache.sample_mask = major > 3 || (major == 3 && minor >= 1);
        if (cache.indexed.any()) {
            glGetIntegerv(GL_MAX_DRAW_BUFFERS, &cache.draw_buffers);
            resolve_indexed(cache.entry_points, cache.indexed, &default_proc_address);
        }
        return cache;
    }
}  // namespace hyprimate::gl
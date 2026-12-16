#pragma once

// GLES 2.0 resource and draw compatibility (P3 Phase C3): capability-gated
// fallbacks for the resource and draw paths a Phase B package needs on a
// strict ES 2.0 context. Every path is fail-closed: when the required
// capability is missing the caller receives a precise decline reason and no
// GL state is touched. The GLES 3.x fast path never includes this header.

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include <GLES3/gl3.h>

#include "gl/Gles2Capabilities.hpp"

namespace hyprimate::gl {
    // GL_HALF_FLOAT_OES texel type; gl3.h carries only the ES 3.0 value.
    inline constexpr GLenum HALF_FLOAT_OES = 0x8D61;

    // Vertex arrays. The OES path binds a vertex array object through the
    // snapshot entry points; the fallback path rebinds attributes explicitly
    // per draw and owns no object state here.
    enum class Gles2VertexSourcePath : std::uint8_t { ExplicitRebinding, VertexArrayObject };

    [[nodiscard]] inline Gles2VertexSourcePath select_gles2_vertex_path(
        const Gles2Capabilities &caps) noexcept {
        return caps.vertex_array_object.available ? Gles2VertexSourcePath::VertexArrayObject
                                                  : Gles2VertexSourcePath::ExplicitRebinding;
    }

    // Generates one OES vertex array object through the snapshot entry
    // points; 0 when the path is unavailable (fail-closed, no GL call).
    [[nodiscard]] GLuint gles2_generate_vertex_array(const Gles2Capabilities &caps) noexcept;

    // Deletes one OES vertex array object through the snapshot entry points;
    // no-op when the path is unavailable.
    void gles2_delete_vertex_array(const Gles2Capabilities &caps, GLuint vertex_array) noexcept;

    // Binds `vertex_array` through the OES entry points for the scope's
    // lifetime and restores the previously bound object on exit. Inert, and
    // state-neutral, when the OES path is unavailable or `vertex_array` is 0.
    // Construct and destroy with the owning context current.
    class Gles2VertexArrayScope {
      public:
        explicit Gles2VertexArrayScope(const Gles2Capabilities &caps, GLuint vertex_array) noexcept;
        ~Gles2VertexArrayScope();
        Gles2VertexArrayScope(const Gles2VertexArrayScope &) = delete;
        Gles2VertexArrayScope &operator=(const Gles2VertexArrayScope &) = delete;
        Gles2VertexArrayScope(Gles2VertexArrayScope &&) = delete;
        Gles2VertexArrayScope &operator=(Gles2VertexArrayScope &&) = delete;

      private:
        SVertexArrayObjectEntryPoints::Bind m_bind = nullptr;
        GLint m_previous = 0;
    };

    // Instanced draws: EXT_instanced_arrays or ANGLE_instanced_arrays with
    // resolved entry points (the snapshot's `instanced_arrays` field).
    [[nodiscard]] std::expected<void, std::string> require_gles2_instancing(
        const Gles2Capabilities &caps);

    // Draws through the snapshot instanced entry points. Returns false and
    // issues no draw when the path is unavailable; callers gate admission
    // with require_gles2_instancing first.
    [[nodiscard]] bool gles2_draw_arrays_instanced(const Gles2Capabilities &caps,
        GLenum primitive,
        GLint first,
        GLsizei count,
        GLsizei instances) noexcept;
    [[nodiscard]] bool gles2_draw_elements_instanced(const Gles2Capabilities &caps,
        GLenum primitive,
        GLsizei count,
        GLenum type,
        const void *indices,
        GLsizei instances) noexcept;

    // Sets one attribute's divisor for the scope's lifetime and restores 0 on
    // exit. ES 2.0 offers no divisor query, so 0 is the only restore value
    // the runtime can rely on; the contract is that an attribute carries no
    // nonzero divisor outside an instanced pass. Inert when the path is
    // unavailable. Construct and destroy with the owning context current.
    class Gles2InstancedAttributeScope {
      public:
        Gles2InstancedAttributeScope(
            const Gles2Capabilities &caps, GLuint index, GLuint divisor) noexcept;
        ~Gles2InstancedAttributeScope();
        Gles2InstancedAttributeScope(const Gles2InstancedAttributeScope &) = delete;
        Gles2InstancedAttributeScope &operator=(const Gles2InstancedAttributeScope &) = delete;
        Gles2InstancedAttributeScope(Gles2InstancedAttributeScope &&) = delete;
        Gles2InstancedAttributeScope &operator=(Gles2InstancedAttributeScope &&) = delete;

      private:
        SInstancedArraysEntryPoints::VertexAttribDivisor m_set = nullptr;
        GLuint m_index = 0;
    };

    // Index width for one index buffer.
    enum class Gles2IndexWidth : std::uint8_t { Uint16, Uint32 };

    // Selects the index width for `indices`: 16-bit whenever every index fits
    // (the only narrowing the runtime may perform), 32-bit when
    // OES_element_index_uint is available, otherwise a decline naming the
    // overflowing index and the missing extension.
    [[nodiscard]] std::expected<Gles2IndexWidth, std::string> select_gles2_index_width(
        const Gles2Capabilities &caps, std::span<const std::uint32_t> indices);

    // Half-float textures. The snapshot tracks GL_OES_texture_half_float but
    // not the separate GL_OES_texture_half_float_linear sub-flag, so linear
    // filtering also requires the context's raw extension string.
    [[nodiscard]] std::expected<void, std::string> require_gles2_half_float_textures(
        const Gles2Capabilities &caps, std::string_view extensions, bool linear_filtering);

    // IEEE-754 binary16 round-to-nearest-even conversion, the exact values
    // GL_HALF_FLOAT_OES texels carry.
    [[nodiscard]] std::uint16_t gles2_float_to_half(float value) noexcept;
    [[nodiscard]] float gles2_half_to_float(std::uint16_t value) noexcept;

    // Uploads `rgba` (width*height*4 floats, row-major) into the currently
    // bound texture of the currently active unit as half-float texels and sets
    // its filter and wrap parameters. Touches no other state; false with a
    // precise `error` when admission fails, the size does not match, or GL
    // reports an error.
    [[nodiscard]] bool gles2_upload_half_float_texture(const Gles2Capabilities &caps,
        std::string_view extensions,
        bool linear_filtering,
        GLenum target,
        GLsizei width,
        GLsizei height,
        std::span<const float> rgba,
        std::string &error);

    // Per-texture sampling state. GLES 2.0 has no sampler objects: sampling
    // state lives on the texture object, so the runtime applies it with
    // glTexParameteri. This guard applies `state` to the texture bound to
    // `target` on the active unit and restores the values it found on exit.
    // The caller binds the texture before the scope and keeps the active
    // texture unit unchanged during it; construct and destroy with the owning
    // context current.
    struct Gles2SamplerState {
        GLint min_filter = GL_NEAREST;
        GLint mag_filter = GL_NEAREST;
        GLenum wrap_s = GL_CLAMP_TO_EDGE;
        GLenum wrap_t = GL_CLAMP_TO_EDGE;
    };

    class Gles2TextureSamplingScope {
      public:
        explicit Gles2TextureSamplingScope(GLenum target, const Gles2SamplerState &state) noexcept;
        ~Gles2TextureSamplingScope();
        Gles2TextureSamplingScope(const Gles2TextureSamplingScope &) = delete;
        Gles2TextureSamplingScope &operator=(const Gles2TextureSamplingScope &) = delete;
        Gles2TextureSamplingScope(Gles2TextureSamplingScope &&) = delete;
        Gles2TextureSamplingScope &operator=(Gles2TextureSamplingScope &&) = delete;

      private:
        GLenum m_target = GL_TEXTURE_2D;
        Gles2SamplerState m_previous{};
    };

    // Framebuffer blit and clear. Clearing needs no guard: glClearColor and
    // glClear are ES 2.0 core. Blitting has no ES 2.0 entry point and a
    // draw-based blit needs a program the runtime layer owns; no Phase B
    // package pass copies between framebuffers (diagnostic and field copies
    // stay on the ES 3.x path), so this admission declines explicitly.
    [[nodiscard]] std::expected<void, std::string> require_gles2_framebuffer_blit();
}  // namespace hyprimate::gl
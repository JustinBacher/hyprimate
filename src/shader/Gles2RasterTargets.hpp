#pragma once

// Intermediate color storage for the GLES 2.0 direct raster path: one
// render-target texture and one prechecked framebuffer per authored pass and
// split variant. A native GL_EXT_draw_buffers pass binds every attachment
// into one framebuffer; a split pass binds one attachment per variant into
// its own. The final pass writes the caller's window framebuffer and holds
// a zero lease. Every decline (format, extent, attachment count, NPOT
// repeat, driver storage precision and budget) happens before the first
// caller-visible GL mutation; the texture and framebuffer bindings create()
// touches are restored exactly on every exit path, and a partial allocation
// releases its own objects. abandon() covers context loss: after it the
// destructor never touches GL again.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <GLES3/gl3.h>

namespace hyprimate::gl {
    struct Gles2Capabilities;
}

namespace hyprimate::shader {
    struct Package;
    namespace gles_detail {
        struct Extent;
        struct Limits;
    }  // namespace gles_detail

    // One draw lease: the framebuffer a variant draws into and its extent.
    struct Gles2RasterTarget {
        GLuint framebuffer = 0;
        unsigned width = 0, height = 0;
    };

    class Gles2RasterTargets {
      public:
        Gles2RasterTargets(const Gles2RasterTargets &) = delete;
        Gles2RasterTargets &operator=(const Gles2RasterTargets &) = delete;
        Gles2RasterTargets(Gles2RasterTargets &&) noexcept;
        Gles2RasterTargets &operator=(Gles2RasterTargets &&) noexcept;

        // Deletes the textures and framebuffers. Requires the owning context
        // current; after abandon() it never touches GL.
        ~Gles2RasterTargets();

        // Allocates the intermediate render storage of a validated GLES 2.0
        // raster package. variant_counts[i] is the number of draw variants of
        // authored pass i: 1 draws natively (one texture, or a multi-attachment
        // GL_EXT_draw_buffers framebuffer), K equals the pass's output count
        // for split execution. Every authored pass is render-only; intermediate
        // outputs are single-sided package textures. The final pass writes the
        // caller's window framebuffer. All declines happen before the first GL
        // call; a failed allocation releases every object it created.
        [[nodiscard]] static std::expected<Gles2RasterTargets, std::string> create(
            const Package &package,
            const gl::Gles2Capabilities &capabilities,
            std::span<const std::uint8_t> variant_counts,
            gles_detail::Extent capture,
            const gles_detail::Limits &limits,
            std::size_t budget);

        // The render-target texture of a package texture index, 0 when the
        // index holds no intermediate storage (immutable volumes and the final
        // output belong to the caller).
        [[nodiscard]] GLuint texture(std::size_t index) const noexcept;

        [[nodiscard]] gles_detail::Extent texture_extent(std::size_t index) const;

        // The lease of one draw variant of an authored pass, in variant order.
        // Indices stay within the ranges create() validated.
        [[nodiscard]] const Gles2RasterTarget &target(std::size_t pass, std::size_t variant) const;

        // Texture storage bytes and the number of GL allocations, for the
        // instance storage accounting.
        [[nodiscard]] std::size_t bytes() const noexcept;
        [[nodiscard]] std::size_t storage_allocations() const noexcept;

        // Context loss: forgets the GL objects without releasing them.
        void abandon() noexcept;

      private:
        Gles2RasterTargets() = default;

        void release() noexcept;

        // Indexed by package texture index; 0 marks no intermediate storage.
        std::vector<GLuint> texture_names_;
        std::vector<std::pair<unsigned, unsigned>> texture_extents_;
        // Flattened (pass, variant) leases with one offset per pass.
        std::vector<Gles2RasterTarget> targets_;
        std::vector<std::size_t> pass_offsets_;
        std::size_t bytes_ = 0, allocations_ = 0;
    };
}  // namespace hyprimate::shader
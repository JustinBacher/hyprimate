#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>

#include "gl/Gles2PixelTransfer.hpp"
#include "gl/Gles2Resources.hpp"
#include "shader/Gles2RasterTargets.hpp"
#include "shader/GlesRuntimePrivate.hpp"

namespace hyprimate::shader {
    namespace {
        bool power_of_two(unsigned value) noexcept {
            return value != 0 && (value & (value - 1)) == 0;
        }

        // Restores exactly the two bindings create() mutates, on every exit
        // path. Queried before the first mutation; no pixel-store state is
        // touched beyond the shared client-transfer scope.
        class BindingScope {
          public:
            BindingScope() noexcept {
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer_);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture_);
            }
            ~BindingScope() noexcept {
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer_));
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture_));
            }
            BindingScope(const BindingScope &) = delete;
            BindingScope &operator=(const BindingScope &) = delete;

          private:
            GLint framebuffer_ = 0, texture_ = 0;
        };
    }  // namespace

    Gles2RasterTargets::Gles2RasterTargets(Gles2RasterTargets &&other) noexcept
        : texture_names_(std::move(other.texture_names_)),
          texture_extents_(std::move(other.texture_extents_)),
          targets_(std::move(other.targets_)),
          pass_offsets_(std::move(other.pass_offsets_)),
          bytes_(other.bytes_),
          allocations_(other.allocations_) {
        other.bytes_ = 0;
        other.allocations_ = 0;
    }

    Gles2RasterTargets &Gles2RasterTargets::operator=(Gles2RasterTargets &&other) noexcept {
        if (this == &other) return *this;
        release();
        texture_names_ = std::move(other.texture_names_);
        texture_extents_ = std::move(other.texture_extents_);
        targets_ = std::move(other.targets_);
        pass_offsets_ = std::move(other.pass_offsets_);
        bytes_ = other.bytes_;
        allocations_ = other.allocations_;
        other.bytes_ = 0;
        other.allocations_ = 0;
        return *this;
    }

    Gles2RasterTargets::~Gles2RasterTargets() {
        release();
    }

    void Gles2RasterTargets::release() noexcept {
        for (const auto &lease : targets_)
            if (lease.framebuffer) glDeleteFramebuffers(1, &lease.framebuffer);
        for (GLuint name : texture_names_)
            if (name) glDeleteTextures(1, &name);
        texture_names_.clear();
        texture_extents_.clear();
        targets_.clear();
        pass_offsets_.clear();
        bytes_ = 0;
        allocations_ = 0;
    }

    void Gles2RasterTargets::abandon() noexcept {
        texture_names_.clear();
        texture_extents_.clear();
        targets_.clear();
        pass_offsets_.clear();
        bytes_ = 0;
        allocations_ = 0;
    }

    GLuint Gles2RasterTargets::texture(std::size_t index) const noexcept {
        return texture_names_[index];
    }

    gles_detail::Extent Gles2RasterTargets::texture_extent(std::size_t index) const {
        const auto &extent = texture_extents_[index];
        return gles_detail::Extent{extent.first, extent.second};
    }

    const Gles2RasterTarget &Gles2RasterTargets::target(
        std::size_t pass, std::size_t variant) const {
        return targets_[pass_offsets_[pass] + variant];
    }

    std::size_t Gles2RasterTargets::bytes() const noexcept {
        return bytes_;
    }

    std::size_t Gles2RasterTargets::storage_allocations() const noexcept {
        return allocations_;
    }

    std::expected<Gles2RasterTargets, std::string> Gles2RasterTargets::create(
        const Package &package,
        const gl::Gles2Capabilities &capabilities,
        std::span<const std::uint8_t> variant_counts,
        gles_detail::Extent capture,
        const gles_detail::Limits &limits,
        std::size_t budget) {
        using gles_detail::Extent;
        const auto &passes = package.passes;
        if (passes.empty()) return std::unexpected("GLES 2.0 raster targets require a raster pass");
        if (variant_counts.size() != passes.size())
            return std::unexpected("variant counts must cover every authored pass exactly once");

        // The capability snapshot does not track GL_OES_texture_npot; the
        // live extension string is the only proof of full NPOT support.
        const auto *raw_extensions = glGetString(GL_EXTENSIONS);
        const std::string_view extensions =
            raw_extensions ? std::string_view(reinterpret_cast<const char *>(raw_extensions))
                           : std::string_view{};
        const bool npot_full = gl::has_extension(extensions, "GL_OES_texture_npot");

        struct TexturePlan {
            Extent extent{};
            unsigned bytes = 0;
            bool allocated = false;
        };
        std::vector<TexturePlan> plans(package.textures.size());
        std::size_t total_bytes = 0;

        const std::size_t final_index = passes.size() - 1;
        for (std::size_t i = 0; i < passes.size(); ++i) {
            const auto &pass = passes[i];
            if (pass.phase != Phase::Render)
                return std::unexpected(
                    pass.name + ": GLES 2.0 raster targets require render-only passes");
            const std::size_t count = variant_counts[i];
            if (count == 0)
                return std::unexpected(pass.name + ": authored pass has no raster variant");
            if (i == final_index) {
                if (pass.outputs.size() != 1 || pass.outputs.front().kind != ResourceKind::Output)
                    return std::unexpected(
                        pass.name + ": the final GLES 2.0 pass must write the final output");
                continue;
            }
            if (pass.outputs.empty())
                return std::unexpected(
                    pass.name + ": an intermediate GLES 2.0 pass must write a texture");
            const std::size_t outputs = pass.outputs.size();
            if (count != 1 && count != outputs)
                return std::unexpected(
                    pass.name + ": variant count must be 1 (native) or the output count (split)");
            if (count == 1 && outputs > 1) {
                if (!capabilities.draw_buffers.available)
                    return std::unexpected(pass.name + ": native MRT requires GL_EXT_draw_buffers");
                if (outputs > static_cast<std::size_t>(
                                  std::min<GLint>(limits.color_attachments, limits.draw_buffers)))
                    return std::unexpected(
                        pass.name + ": MRT attachments exceed the GLES 2.0 draw-buffer limits");
            }
            Extent shared{};
            for (std::size_t j = 0; j < outputs; ++j) {
                const auto &output = pass.outputs[j];
                if (output.kind != ResourceKind::Texture || output.side != Side::Single)
                    return std::unexpected(
                        pass.name +
                        ": intermediate GLES 2.0 outputs must be single-sided textures");
                auto &plan = plans[output.index];
                if (!plan.allocated) {
                    const auto &texture = package.textures[output.index];
                    plan.extent = gles_detail::texture_extent(texture.size, capture);
                    if (!plan.extent.bounded() ||
                        plan.extent.width > static_cast<unsigned>(limits.texture) ||
                        plan.extent.height > static_cast<unsigned>(limits.texture) ||
                        !limits.viewport_fits(plan.extent.width, plan.extent.height))
                        return std::unexpected(pass.name + ": texture '" + texture.name +
                                               "' extent does not fit the GLES 2.0 limits");
                    switch (texture.format) {
                        case Format::RGBA8:
                            plan.bytes = 4;
                            break;
                        case Format::RGBA16F:
                            if (!capabilities.texture_half_float.available ||
                                !capabilities.color_buffer_half_float.available)
                                return std::unexpected(
                                    pass.name +
                                    ": RGBA16F storage requires GL_OES_texture_half_float and "
                                    "GL_EXT_color_buffer_half_float");
                            if (texture.linear && !capabilities.texture_half_float_linear.available)
                                return std::unexpected(pass.name +
                                                       ": linear RGBA16F storage requires "
                                                       "GL_OES_texture_half_float_linear");
                            plan.bytes = 8;
                            break;
                        default:
                            return std::unexpected(
                                pass.name + ": texture format is not GLES 2.0 render storage");
                    }
                    if (texture.repeat &&
                        (!power_of_two(plan.extent.width) || !power_of_two(plan.extent.height)) &&
                        !npot_full)
                        return std::unexpected(
                            pass.name +
                            ": non-power-of-two GL_REPEAT storage cannot be proven on this "
                            "GLES 2.0 context");
                    plan.allocated = true;
                    total_bytes += std::size_t{plan.extent.width} * plan.extent.height * plan.bytes;
                }
                if (count == 1 && outputs > 1) {
                    if (j == 0)
                        shared = plan.extent;
                    else if (!(plan.extent == shared))
                        return std::unexpected(
                            pass.name + ": MRT attachments must share one extent");
                }
            }
        }
        if (total_bytes > budget)
            return std::unexpected("shader instance exceeds its GLES 2.0 storage budget");

        std::string error;
        Gles2RasterTargets result;
        result.texture_names_.assign(package.textures.size(), 0);
        result.texture_extents_.assign(package.textures.size(), {});
        result.pass_offsets_.assign(passes.size() + 1, 0);
        std::size_t leases = 0;
        for (const std::uint8_t count : variant_counts) leases += count;
        result.targets_.reserve(leases);

        const BindingScope bindings;
        std::vector<GLuint> created_textures, created_framebuffers;
        const auto decline =
            [&error, &created_textures, &created_framebuffers](
                std::string message) -> std::expected<Gles2RasterTargets, std::string> {
            if (!created_framebuffers.empty())
                glDeleteFramebuffers(
                    static_cast<GLsizei>(created_framebuffers.size()), created_framebuffers.data());
            if (!created_textures.empty())
                glDeleteTextures(
                    static_cast<GLsizei>(created_textures.size()), created_textures.data());
            return std::unexpected(std::move(message));
        };

        {
            // One client-transfer scope per allocation batch: an optional
            // unpack PBO would otherwise turn the null texel pointer into a
            // buffer offset, and the batch must not borrow that buffer.
            const gl::Gles2ClientPixelTransfer transfer{
                gl::current_pixel_transfer_caps(), gl::Gles2ClientPixelTransfer::Direction::Unpack};
            for (std::size_t i = 0; i < plans.size(); ++i) {
                if (!plans[i].allocated) continue;
                const auto &texture = package.textures[i];
                GLuint name = 0;
                glGenTextures(1, &name);
                glBindTexture(GL_TEXTURE_2D, name);
                glTexImage2D(GL_TEXTURE_2D,
                    0,
                    GL_RGBA,
                    static_cast<GLsizei>(plans[i].extent.width),
                    static_cast<GLsizei>(plans[i].extent.height),
                    0,
                    GL_RGBA,
                    texture.format == Format::RGBA16F ? gl::HALF_FLOAT_OES : GL_UNSIGNED_BYTE,
                    nullptr);
                const GLint filter = texture.linear ? GL_LINEAR : GL_NEAREST;
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
                const GLenum wrap = texture.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
                if (!gles_detail::gl_ok(
                        error, "allocating GLES 2.0 render target '" + texture.name + "'"))
                    return decline(error);
                created_textures.push_back(name);
                result.texture_names_[i] = name;
                result.texture_extents_[i] = {plans[i].extent.width, plans[i].extent.height};
            }
        }

        for (std::size_t i = 0; i < passes.size(); ++i) {
            result.pass_offsets_[i] = result.targets_.size();
            const auto &pass = passes[i];
            if (i == final_index) {
                // The final pass draws into the caller's window framebuffer.
                result.targets_.push_back({});
                continue;
            }
            const std::size_t count = variant_counts[i];
            const std::size_t outputs = pass.outputs.size();
            for (std::size_t j = 0; j < count; ++j) {
                GLuint framebuffer = 0;
                glGenFramebuffers(1, &framebuffer);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                const std::size_t first = count == 1 ? 0 : j;
                const std::size_t last = count == 1 ? outputs : j + 1;
                for (std::size_t a = first; a < last; ++a) {
                    // A split variant renders its one output to attachment 0;
                    // only the native MRT framebuffer fans out by output index.
                    glFramebufferTexture2D(GL_FRAMEBUFFER,
                        static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + (count == 1 ? a : 0)),
                        GL_TEXTURE_2D,
                        result.texture_names_[pass.outputs[a].index],
                        0);
                }
                if (count == 1 && outputs > 1) {
                    std::array<GLenum, MAX_TEXTURES> buffers{};
                    for (std::size_t a = 0; a < outputs; ++a)
                        buffers[a] = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + a);
                    capabilities.draw_buffers_entry_points.draw_buffers(
                        static_cast<GLsizei>(outputs), buffers.data());
                }
                if (!gles_detail::gl_ok(
                        error, "configuring the GLES 2.0 framebuffer of '" + pass.name + "'") ||
                    glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    return decline(pass.name + ": GLES 2.0 framebuffer is not complete");
                // ES2 has no per-attachment channel-bits query. Completeness
                // plus the required half-float extensions is the portable
                // storage check; ES3 GL_*_BITS queries would be invalid here
                // and undefined for mixed-format MRT.
                created_framebuffers.push_back(framebuffer);
                const auto &extent = result.texture_extents_[pass.outputs[first].index];
                result.targets_.push_back({framebuffer, extent.first, extent.second});
            }
        }
        result.pass_offsets_[passes.size()] = result.targets_.size();
        result.bytes_ = total_bytes;
        result.allocations_ = created_textures.size() + created_framebuffers.size();
        return result;
    }
}  // namespace hyprimate::shader
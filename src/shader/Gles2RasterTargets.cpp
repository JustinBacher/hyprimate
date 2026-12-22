#include <algorithm>
#include <array>
#include <limits>
#include <optional>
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

        // Restores exactly the bindings create() mutates, on every exit path.
        // Queried before the first mutation; no pixel-store state is touched
        // beyond the shared client-transfer scope.
        class BindingScope {
          public:
            BindingScope() noexcept {
                glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_framebuffer_value2);
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_texture_value2);
                glGetIntegerv(GL_RENDERBUFFER_BINDING, &m_renderbuffer_value2);
            }
            ~BindingScope() noexcept {
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_framebuffer_value2));
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(m_texture_value2));
                glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(m_renderbuffer_value2));
            }
            BindingScope(const BindingScope &) = delete;
            BindingScope &operator=(const BindingScope &) = delete;

          private:
            GLint m_framebuffer_value2 = 0, m_texture_value2 = 0, m_renderbuffer_value2 = 0;
        };
    }  // namespace

    Gles2RasterTargets::Gles2RasterTargets(Gles2RasterTargets &&other) noexcept
        : m_texture_names(std::move(other.m_texture_names)),
          m_read_side(std::move(other.m_read_side)),
          texture_extents(std::move(other.texture_extents)),
          m_targets(std::move(other.m_targets)),
          m_attachments_value2(std::move(other.m_attachments_value2)),
          pass_ping_pong_writes(std::move(other.pass_ping_pong_writes)),
          pass_offsets(std::move(other.pass_offsets)),
          depth_names(std::move(other.depth_names)),
          m_bytes_value2(other.m_bytes_value2),
          m_allocations(other.m_allocations) {
        other.m_bytes_value2 = 0;
        other.m_allocations = 0;
    }

    Gles2RasterTargets &Gles2RasterTargets::operator=(Gles2RasterTargets &&other) noexcept {
        if (this == &other) return *this;
        release();
        m_texture_names = std::move(other.m_texture_names);
        m_read_side = std::move(other.m_read_side);
        texture_extents = std::move(other.texture_extents);
        m_targets = std::move(other.m_targets);
        m_attachments_value2 = std::move(other.m_attachments_value2);
        pass_ping_pong_writes = std::move(other.pass_ping_pong_writes);
        pass_offsets = std::move(other.pass_offsets);
        depth_names = std::move(other.depth_names);
        m_bytes_value2 = other.m_bytes_value2;
        m_allocations = other.m_allocations;
        other.m_bytes_value2 = 0;
        other.m_allocations = 0;
        return *this;
    }

    Gles2RasterTargets::~Gles2RasterTargets() {
        release();
    }

    void Gles2RasterTargets::release() noexcept {
        for (const auto &lease : m_targets)
            if (lease.framebuffer) glDeleteFramebuffers(1, &lease.framebuffer);
        {
            // A named depth group is shared by several passes; delete once.
            std::vector<GLuint> unique;
            for (const GLuint name : depth_names)
                if (name && !std::ranges::contains(unique, name)) unique.push_back(name);
            if (!unique.empty())
                glDeleteRenderbuffers(static_cast<GLsizei>(unique.size()), unique.data());
        }
        for (const auto &sides : m_texture_names)
            for (const GLuint name : sides)
                if (name) glDeleteTextures(1, &name);
        abandon();
    }

    void Gles2RasterTargets::abandon() noexcept {
        m_texture_names.clear();
        m_read_side.clear();
        texture_extents.clear();
        m_targets.clear();
        m_attachments_value2.clear();
        pass_ping_pong_writes.clear();
        pass_offsets.clear();
        depth_names.clear();
        m_bytes_value2 = 0;
        m_allocations = 0;
    }

    GLuint Gles2RasterTargets::texture(Ref ref) const noexcept {
        if (ref.index >= m_texture_names.size()) return 0;
        const auto &sides = m_texture_names[ref.index];
        if (!sides[1]) return sides[0];
        const unsigned read = m_read_side[ref.index];
        return sides[ref.side == Side::Write ? read ^ 1U : read];
    }

    bool Gles2RasterTargets::owns(GLuint texture) const noexcept {
        if (!texture) return false;
        return std::ranges::any_of(m_texture_names,
            [texture](const auto &sides) { return sides[0] == texture || sides[1] == texture; });
    }

    void Gles2RasterTargets::attach(std::size_t pass, std::size_t variant) const {
        const std::size_t flat = pass_offsets[pass] + variant;
        glBindFramebuffer(GL_FRAMEBUFFER, m_targets[flat].framebuffer);
        for (const auto &[attachment, output] : m_attachments_value2[flat])
            glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, texture(output), 0);
    }

    void Gles2RasterTargets::swap_writes(std::size_t pass) noexcept {
        for (const std::size_t index : pass_ping_pong_writes[pass]) m_read_side[index] ^= 1U;
    }

    GLuint Gles2RasterTargets::output_depth(std::size_t pass) const noexcept {
        if (pass >= depth_names.size()) return 0;
        return depth_names[pass];
    }

    gles_detail::Extent Gles2RasterTargets::texture_extent(std::size_t index) const {
        const auto &extent = texture_extents[index];
        return gles_detail::Extent{extent.first, extent.second};
    }

    const Gles2RasterTarget &Gles2RasterTargets::target(
        std::size_t pass, std::size_t variant) const {
        return m_targets[pass_offsets[pass] + variant];
    }

    std::size_t Gles2RasterTargets::bytes() const noexcept {
        return m_bytes_value2;
    }

    std::size_t Gles2RasterTargets::storage_allocations() const noexcept {
        return m_allocations;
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

        const bool npotFull = capabilities.texture_npot.available;

        struct TexturePlan {
            Extent extent{};
            unsigned bytes = 0;
            bool allocated = false;
        };
        std::vector<TexturePlan> plans(package.textures.size());
        std::size_t total_bytes = 0;

        // Plans the storage of one render-target texture the first time any
        // pass references it. Returns the decline reason, if any.
        const auto planTexture = [&](const std::string &pass_name,
                                     std::size_t index) -> std::optional<std::string> {
            auto &plan = plans[index];
            if (plan.allocated) return std::nullopt;
            const auto &texture = package.textures[index];
            plan.extent = texture.first_owner_extent
                              ? capture
                              : gles_detail::texture_extent(texture.size, capture);
            if (!plan.extent.bounded() ||
                plan.extent.width > static_cast<unsigned>(limits.texture) ||
                plan.extent.height > static_cast<unsigned>(limits.texture) ||
                !limits.viewport_fits(plan.extent.width, plan.extent.height))
                return std::optional<std::string>(pass_name + ": texture '" + texture.name +
                                                  "' extent does not fit the GLES 2.0 limits");
            switch (texture.format) {
                case Format::RGBA8:
                    plan.bytes = 4;
                    break;
                case Format::R16F:
                case Format::RG16F:
                    if (!package.window_lifecycle || !texture.first_owner_extent)
                        return std::optional<std::string>(
                            pass_name + ": texture format is not GLES 2.0 render storage");
                    [[fallthrough]];
                case Format::RGBA16F:
                    if (!capabilities.texture_half_float.available ||
                        !capabilities.color_buffer_half_float.available)
                        return std::optional<std::string>(
                            pass_name +
                            ": RGBA16F storage requires GL_OES_texture_half_float and "
                            "GL_EXT_color_buffer_half_float");
                    if (texture.linear && !capabilities.texture_half_float_linear.available)
                        return std::optional<std::string>(pass_name +
                                                          ": linear RGBA16F storage requires "
                                                          "GL_OES_texture_half_float_linear");
                    plan.bytes = texture.format == Format::R16F    ? 2
                                 : texture.format == Format::RG16F ? 4
                                                                   : 8;
                    break;
                default:
                    return std::optional<std::string>(
                        pass_name + ": texture format is not GLES 2.0 render storage");
            }
            if (texture.repeat &&
                (!power_of_two(plan.extent.width) || !power_of_two(plan.extent.height)) &&
                !npotFull)
                return std::optional<std::string>(
                    pass_name +
                    ": non-power-of-two GL_REPEAT storage cannot be proven on this "
                    "GLES 2.0 context");
            plan.allocated = true;
            total_bytes += std::size_t{plan.extent.width} * plan.extent.height * plan.bytes *
                           (texture.ping_pong ? 2U : 1U);
            return std::nullopt;
        };

        const std::size_t finalIndex = passes.size() - 1;
        for (std::size_t i = 0; i < passes.size(); ++i) {
            const auto &pass = passes[i];
            if (package.window_lifecycle && i < package.window_lifecycle->raster_begin() &&
                !pass.cpu.empty() && !variant_counts[i])
                continue;
            if (pass.compute || pass.transform_feedback || !pass.cpu.empty() ||
                !pass.kernel.empty())
                return std::unexpected(
                    pass.name + ": GLES 2.0 raster targets require raster passes");
            const std::size_t count = variant_counts[i];
            if (count == 0)
                return std::unexpected(pass.name + ": authored pass has no raster variant");
            if (i == finalIndex) {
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
                if (output.kind != ResourceKind::Texture ||
                    output.side !=
                        (package.textures[output.index].ping_pong ? Side::Write : Side::Single))
                    return std::unexpected(
                        pass.name +
                        ": intermediate GLES 2.0 outputs must be textures written on their "
                        "declared side");
                if (const auto declined = planTexture(pass.name, output.index))
                    return std::unexpected(*declined);
                const auto &plan = plans[output.index];
                if (count == 1 && outputs > 1) {
                    if (j == 0)
                        shared = plan.extent;
                    else if (!(plan.extent == shared))
                        return std::unexpected(
                            pass.name + ": MRT attachments must share one extent");
                }
            }
        }
        // Textures a pass only samples still need render storage (persistent
        // state read before any write holds zeros); immutable volumes belong
        // to the program.
        for (const auto &pass : passes)
            for (const auto &binding : pass.inputs) {
                if (binding.resource.kind != ResourceKind::Texture ||
                    package.textures[binding.resource.index].image_depth)
                    continue;
                if (const auto declined = planTexture(pass.name, binding.resource.index))
                    return std::unexpected(*declined);
            }
        // Depth renderbuffer planning: one GL_DEPTH_COMPONENT16 buffer per
        // named group (shared by group name, extents must agree) or per
        // distinct extent for unnamed passes. Declines happen before any GL
        // mutation; depth bytes count as width*height*2 per unique buffer.
        struct DepthPlan {
            Extent extent{};
            bool claimed = false;
            bool allocated = false;
            bool named = false;
            std::string group;
            GLuint name = 0;
        };
        std::vector<DepthPlan> depth_plans;
        GLint max_renderbuffer = 0;
        const auto planDepth = [&](const std::string &pass_name,
                                   std::size_t pass_index,
                                   Extent extent,
                                   const std::string &group,
                                   bool named) -> std::optional<std::string> {
            if (max_renderbuffer == 0)
                max_renderbuffer = gles_detail::integer(GL_MAX_RENDERBUFFER_SIZE);
            if (max_renderbuffer <= 0 || extent.width > static_cast<unsigned>(max_renderbuffer) ||
                extent.height > static_cast<unsigned>(max_renderbuffer))
                return std::optional<std::string>(
                    pass_name + ": depth dimensions exceed the GLES renderbuffer limit");
            for (const auto &plan : depth_plans) {
                if (!plan.claimed || plan.named != named) continue;
                // Named groups share one buffer; unnamed groups share by extent.
                const bool same = named ? (plan.group == group) : (plan.extent == extent);
                if (same) {
                    if (plan.extent != extent)
                        return std::optional<std::string>(
                            "named depth attachment has incompatible color extents: " + group);
                    return std::nullopt;
                }
            }
            depth_plans.push_back(DepthPlan{extent, true, false, named, group, 0});
            return std::nullopt;
        };
        for (std::size_t i = 0; i < passes.size(); ++i) {
            const auto &pass = passes[i];
            if (pass.depth_test == DepthTest::Disabled) continue;
            const bool final = (i == finalIndex);
            Extent extent{};
            if (final) {
                extent = capture;
            } else {
                const auto &tex = package.textures[pass.outputs.front().index];
                extent = gles_detail::texture_extent(tex.size, capture);
            }
            const bool named = pass.depth_attachment.has_value();
            const std::string group = named ? pass.depth_attachment->name : std::string{};
            if (const auto declined = planDepth(pass.name, i, extent, group, named))
                return std::unexpected(*declined);
        }
        for (const auto &plan : depth_plans)
            total_bytes += std::size_t{plan.extent.width} * plan.extent.height * 2;
        if (total_bytes > budget)
            return std::unexpected("shader instance exceeds its GLES 2.0 storage budget");

        std::string error;
        Gles2RasterTargets result;
        result.m_texture_names.assign(package.textures.size(), {0, 0});
        result.m_read_side.assign(package.textures.size(), 0);
        result.texture_extents.assign(package.textures.size(), {});
        result.pass_ping_pong_writes.assign(passes.size(), {});
        result.pass_offsets.assign(passes.size() + 1, 0);
        result.depth_names.assign(passes.size(), 0);
        std::size_t leases = 0;
        for (const std::uint8_t count : variant_counts) leases += count;
        result.m_targets.reserve(leases);

        const BindingScope bindings;
        std::vector<GLuint> created_textures, created_framebuffers, created_renderbuffers;
        const auto decline =
            [&error, &created_textures, &created_framebuffers, &created_renderbuffers](
                std::string message) -> std::expected<Gles2RasterTargets, std::string> {
            if (!created_framebuffers.empty())
                glDeleteFramebuffers(
                    static_cast<GLsizei>(created_framebuffers.size()), created_framebuffers.data());
            if (!created_renderbuffers.empty())
                glDeleteRenderbuffers(static_cast<GLsizei>(created_renderbuffers.size()),
                    created_renderbuffers.data());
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
            // Persistent resources are readable before their first write, so
            // every side starts as explicit zeros rather than undefined storage.
            std::size_t largest = 0;
            for (const auto &plan : plans)
                if (plan.allocated)
                    largest = std::max(
                        largest, std::size_t{plan.extent.width} * plan.extent.height * plan.bytes);
            const std::vector<std::uint8_t> zeros(largest, 0);
            for (std::size_t i = 0; i < plans.size(); ++i) {
                if (!plans[i].allocated) continue;
                const auto &texture = package.textures[i];
                for (unsigned side = 0; side < (texture.ping_pong ? 2U : 1U); ++side) {
                    GLuint name = 0;
                    glGenTextures(1, &name);
                    glBindTexture(GL_TEXTURE_2D, name);
                    const GLenum format = texture.format == Format::R16F    ? GL_RED
                                          : texture.format == Format::RG16F ? GL_RG
                                                                            : GL_RGBA;
                    glTexImage2D(GL_TEXTURE_2D,
                        0,
                        format,
                        static_cast<GLsizei>(plans[i].extent.width),
                        static_cast<GLsizei>(plans[i].extent.height),
                        0,
                        format,
                        texture.format == Format::RGBA8 ? GL_UNSIGNED_BYTE : gl::HALF_FLOAT_OES,
                        zeros.data());
                    const GLint filter = texture.linear ? GL_LINEAR : GL_NEAREST;
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
                    const GLenum wrap = texture.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
                    if (!gles_detail::gl_ok(
                            error, "allocating GLES 2.0 render target '" + texture.name + "'")) {
                        if (name) glDeleteTextures(1, &name);
                        return decline(error);
                    }
                    created_textures.push_back(name);
                    result.m_texture_names[i][side] = name;
                }
                result.texture_extents[i] = {plans[i].extent.width, plans[i].extent.height};
            }
        }

        // Allocate the planned depth renderbuffers before any framebuffer uses them.
        {
            std::vector<std::pair<std::size_t, GLuint>> pass_depth;  // (pass index, renderbuffer)
            for (std::size_t i = 0; i < passes.size(); ++i) {
                const auto &pass = passes[i];
                if (pass.depth_test == DepthTest::Disabled) continue;
                const bool final = (i == finalIndex);
                Extent extent{};
                if (final) {
                    extent = capture;
                } else {
                    const auto &tex = package.textures[pass.outputs.front().index];
                    extent = gles_detail::texture_extent(tex.size, capture);
                }
                const bool named = pass.depth_attachment.has_value();
                const std::string group = named ? pass.depth_attachment->name : std::string{};
                // Find the matching planned depth buffer.
                std::size_t plan_index = std::numeric_limits<std::size_t>::max();
                for (std::size_t p = 0; p < depth_plans.size(); ++p) {
                    const auto &plan = depth_plans[p];
                    if (plan.named != named) continue;
                    const bool same = named ? (plan.group == group) : (plan.extent == extent);
                    if (same && plan.extent == extent) {
                        plan_index = p;
                        break;
                    }
                }
                if (plan_index == std::numeric_limits<std::size_t>::max())
                    return decline("internal: depth plan not found");
                auto &plan = depth_plans[plan_index];
                GLuint name = plan.name;
                if (!name) {
                    glGenRenderbuffers(1, &name);
                    if (!name) return decline("cannot create depth renderbuffer");
                    glBindRenderbuffer(GL_RENDERBUFFER, name);
                    glRenderbufferStorage(GL_RENDERBUFFER,
                        GL_DEPTH_COMPONENT16,
                        static_cast<GLsizei>(plan.extent.width),
                        static_cast<GLsizei>(plan.extent.height));
                    if (!gles_detail::gl_ok(error, "allocating GLES 2.0 depth renderbuffer")) {
                        glDeleteRenderbuffers(1, &name);
                        return decline(error);
                    }
                    plan.name = name;
                    plan.allocated = true;
                    created_renderbuffers.push_back(name);
                }
                pass_depth.emplace_back(i, name);
            }
            for (const auto &[passIndex, name] : pass_depth) result.depth_names[passIndex] = name;
        }

        for (std::size_t i = 0; i < passes.size(); ++i) {
            result.pass_offsets[i] = result.m_targets.size();
            const auto &pass = passes[i];
            if (i == finalIndex) {
                // The final pass draws into the caller's window framebuffer.
                result.m_targets.push_back({});
                result.m_attachments_value2.emplace_back();
                continue;
            }
            const std::size_t count = variant_counts[i];
            const std::size_t outputs = pass.outputs.size();
            for (const Ref output : pass.outputs)
                if (output.side == Side::Write &&
                    !std::ranges::contains(result.pass_ping_pong_writes[i], output.index))
                    result.pass_ping_pong_writes[i].push_back(output.index);
            for (std::size_t j = 0; j < count; ++j) {
                GLuint framebuffer = 0;
                glGenFramebuffers(1, &framebuffer);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                const std::size_t first = count == 1 ? 0 : j;
                const std::size_t last = count == 1 ? outputs : j + 1;
                std::vector<std::pair<GLenum, Ref>> attachments;
                for (std::size_t a = first; a < last; ++a) {
                    // A split variant renders its one output to attachment 0;
                    // only the native MRT framebuffer fans out by output index.
                    const auto attachment =
                        static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + (count == 1 ? a : 0));
                    glFramebufferTexture2D(GL_FRAMEBUFFER,
                        attachment,
                        GL_TEXTURE_2D,
                        result.texture(pass.outputs[a]),
                        0);
                    attachments.emplace_back(attachment, pass.outputs[a]);
                }
                if (count == 1 && outputs > 1) {
                    std::array<GLenum, MAX_TEXTURES> buffers{};
                    for (std::size_t a = 0; a < outputs; ++a)
                        buffers[a] = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + a);
                    capabilities.draw_buffers_entry_points.draw_buffers(
                        static_cast<GLsizei>(outputs), buffers.data());
                }
                if (pass.depth_test != DepthTest::Disabled) {
                    const GLuint depthRb = result.depth_names[i];
                    if (depthRb)
                        glFramebufferRenderbuffer(
                            GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb);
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
                const auto &extent = result.texture_extents[pass.outputs[first].index];
                result.m_targets.push_back({framebuffer, extent.first, extent.second});
                result.m_attachments_value2.push_back(std::move(attachments));
            }
        }
        result.pass_offsets[passes.size()] = result.m_targets.size();
        result.m_bytes_value2 = total_bytes;
        result.m_allocations =
            created_textures.size() + created_framebuffers.size() + created_renderbuffers.size();
        return result;
    }
}  // namespace hyprimate::shader
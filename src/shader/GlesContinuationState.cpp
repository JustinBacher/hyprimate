#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

#include "GlesRuntimePrivate.hpp"

namespace hyprimate::shader::gles_detail {
    Extent texture_extent(const Size &size, Extent capture) {
        if (size.width != 0) {
            return {size.width, size.height};
        }
        return {
            std::max(1U, static_cast<unsigned>(std::ceil(capture.width * double{size.scale[0]}))) +
                size.padding[0],
            std::max(1U, static_cast<unsigned>(std::ceil(capture.height * double{size.scale[1]}))) +
                size.padding[1]};
    }

    void texture_storage(GLuint &name, const Texture &texture, Extent extent) {
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexStorage2D(
            GL_TEXTURE_2D, 1, pixel_format(texture.format).internal, extent.width, extent.height);
        const GLint filter = texture.linear ? GL_LINEAR : GL_NEAREST;
        const GLint wrap = texture.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    }

    std::uint64_t mesh_vertex_requirement(
        const Mesh &mesh, std::uint64_t first, std::uint64_t count) noexcept {
        if (!count) return 0;
        if (mesh.index_stream) return mesh.count;
        if (!mesh.indices.empty()) {
            std::uint64_t highest = 0;
            const auto end = std::min<std::uint64_t>(first + count, mesh.indices.size());
            for (std::uint64_t i = first; i < end; ++i)
                highest = std::max<std::uint64_t>(
                    highest, std::uint64_t{mesh.indices[static_cast<std::size_t>(i)]} + 1);
            return highest;
        }
        return first + count;
    }

    std::uint64_t vertex_attribute_bytes(
        const Attribute &attribute, std::uint64_t vertices) noexcept {
        if (!vertices) return 0;
        constexpr std::uint64_t limit = ~std::uint64_t{0};
        const std::uint64_t component_bytes = std::uint64_t{attribute.components} * sizeof(GLfloat);
        const std::uint64_t stride =
            attribute.stride ? attribute.stride : std::max<std::uint64_t>(component_bytes, 1);
        const std::uint64_t rows = vertices - 1;
        std::uint64_t required = attribute.offset;
        const std::uint64_t span =
            stride && rows > (limit - required) / stride ? limit : rows * stride;
        required = span > limit - required ? limit : required + span;
        return component_bytes > limit - required ? limit : required + component_bytes;
    }

    void set_value(GLint location, const Value &value) {
        switch (value.type) {
            case ValueType::Float:
                glUniform1f(location, value.numbers[0]);
                break;
            case ValueType::Int:
            case ValueType::Bool:
                glUniform1i(location, value.integer);
                break;
            case ValueType::Vec2:
                glUniform2fv(location, 1, value.numbers.data());
                break;
            case ValueType::Vec3:
                glUniform3fv(location, 1, value.numbers.data());
                break;
            case ValueType::Vec4:
                glUniform4fv(location, 1, value.numbers.data());
                break;
        }
    }

    std::array<float, 4> seed_values(std::uint64_t seed) {
        std::array<float, 4> values{};
        for (auto &value : values) {
            // SplitMix64. A high 24-bit integer converts to float without rounding to 1.
            auto x = (seed += 0x9e3779b97f4a7c15ULL);
            x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
            x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
            x ^= x >> 31;
            value = static_cast<float>(x >> 40) * (1.F / 16777216.F);
        }
        return values;
    }
}  // namespace hyprimate::shader::gles_detail

namespace hyprimate::shader {
    void Instance::Impl::ContinuationState::clear_prefixes() noexcept {
        vertex_prefixes.fill(std::nullopt);
        instance_prefixes.fill(std::nullopt);
    }

    const char *Instance::Impl::ContinuationState::preflight(const ContinuationDeclaration &decl,
        const HyprimateContinuationScreenV1 &screen_in,
        const HyprimateContinuationOutputV1 &output_in,
        std::span<const ContinuationInput> inputs_in,
        std::span<const HyprimateContinuationNoticeV1> notices_in,
        std::size_t draw_capacity,
        bool have_tick,
        std::uint64_t pending_tick,
        unsigned capture_width,
        unsigned capture_height,
        std::size_t &record_count_out) const noexcept {
        if (candidate || updating || !screen_in.tick ||
            (have_tick && screen_in.tick <= pending_tick) || !std::isfinite(screen_in.elapsed_s) ||
            !std::isfinite(screen_in.delta_s) || screen_in.elapsed_s < 0 ||
            (screen.tick && screen_in.elapsed_s < screen.elapsed_s) ||
            screen_in.elapsed_s > std::numeric_limits<float>::max() || screen_in.delta_s < 0 ||
            screen_in.delta_s > 0.25 || !screen_in.width || !screen_in.height ||
            screen_in.width != capture_width || screen_in.height != capture_height ||
            screen_in.reserved[0] || screen_in.reserved[1] || draw_capacity < decl.max_draws)
            return "invalid or duplicate continuation screen tick";
        if (!std::isfinite(output_in.logical[0]) || !std::isfinite(output_in.logical[1]) ||
            !std::isfinite(output_in.logical[2]) || !std::isfinite(output_in.logical[3]) ||
            output_in.logical[2] <= 0 || output_in.logical[3] <= 0 ||
            !std::isfinite(output_in.logical[0] + output_in.logical[2]) ||
            !std::isfinite(output_in.logical[1] + output_in.logical[3]) ||
            !std::isfinite(output_in.scale) || output_in.scale <= 0 ||
            (output_in.special_scope && output_in.special_scope == output_in.regular_scope) ||
            !output_in.stream_seed ||
            (screen.tick && (output.stream_seed != output_in.stream_seed ||
                                output.regular_scope != output_in.regular_scope ||
                                output.special_scope != output_in.special_scope)))
            return "invalid continuation output facts";
        std::size_t records = 0, bytes = 0;
        const auto valid_scope = [&](std::uint32_t tag) {
            if (!tag) return !output_in.regular_scope && !output_in.special_scope;
            return tag == output_in.regular_scope || tag == output_in.special_scope;
        };
        if (notices_in.size() > notice_read.size()) return "too many continuation notices";
        for (const auto &notice : notices_in) {
            if (!notice.producer_token || !valid_scope(notice.scope_tag) ||
                notice.kind > HYPRIMATE_CONTINUATION_OWNER_DETACHED || notice.reserved ||
                !std::isfinite(notice.progress) || notice.progress < 0 || notice.progress > 1)
                return "invalid continuation notice";
        }
        for (const auto &input : inputs_in) {
            if (!input.producer_token || !valid_scope(input.scope_tag) ||
                !std::isfinite(input.progress) || input.progress < 0 || input.progress > 1 ||
                input.records.size() % decl.limits.stride)
                return "invalid continuation intake metadata";
            const auto count = input.records.size() / decl.limits.stride;
            if (count > decl.limits.tick_records - records ||
                input.records.size() > decl.limits.tick_bytes - bytes ||
                !valid_continuation_records(decl, static_cast<std::uint32_t>(count), input.records))
                return "invalid continuation intake packet";
            records += count;
            bytes += input.records.size();
        }
        if (records > 1024) return "too many continuation records";
        record_count_out = records;
        return nullptr;
    }

    bool Instance::Impl::ContinuationState::has_buffer_update(
        const ContinuationDeclaration &decl, const std::vector<Pass> &passes) const noexcept {
        if (candidate || updating) return false;
        bool update = false;
        for (std::size_t i = decl.begin; i < decl.end; ++i) {
            const auto &pass = passes[i];
            if (pass.phase == Phase::Render) continue;
            if (pass.cpu.empty() || !pass.kernel.empty() || pass.compute ||
                !std::ranges::all_of(
                    pass.outputs, [](Ref ref) { return ref.kind == ResourceKind::Buffer; }))
                return false;
            update |= pass.phase == Phase::Update;
        }
        return update;
    }

    Instance::Impl::ContinuationState::DrawPreparation
    Instance::Impl::ContinuationState::prepare_draw(unsigned draw_in,
        const ContinuationDeclaration &decl,
        const std::vector<Pass> &passes,
        bool has_borrowed_environment) noexcept {
        if (!has_unaccounted_draw(draw_in)) return {DrawPreflight::InvalidDraw, false};
        selected = draw_in;
        const auto slice =
            std::find_if(decl.slices.begin(), decl.slices.end(), [&](const auto &item) {
                return static_cast<unsigned>(item.placement) == draws[draw_in].placement;
            });
        if (slice == decl.slices.end()) return {DrawPreflight::UndeclaredPlacement, false};
        selected_has_mesh_output = std::any_of(
            passes.begin() + slice->begin, passes.begin() + slice->end, [](const Pass &item) {
                return item.mesh >= 0 && std::ranges::any_of(item.outputs, [](Ref ref) {
                    return ref.kind == ResourceKind::Output;
                });
            });
        const bool wallpaper = decl.wallpaper == ContinuationWallpaper::Original;
        if (!wallpaper && has_borrowed_environment)
            return {DrawPreflight::WallpaperNotDeclared, wallpaper};
        return {DrawPreflight::Ready, wallpaper, slice->begin, slice->end};
    }

    void Instance::Impl::ContinuationState::begin(const HyprimateContinuationScreenV1 &screen_in,
        const HyprimateContinuationOutputV1 &output_in,
        std::span<const ContinuationInput> inputs_in,
        std::span<const HyprimateContinuationNoticeV1> notices_in,
        std::size_t record_count) noexcept {
        screen = screen_in;
        output = output_in;
        inputs = inputs_in;
        records = static_cast<std::uint32_t>(record_count);
        notices = notices_in;
        record_read.fill(false);
        notice_read.fill(false);
        unread_records = record_count;
        unread_notices = notices_in.size();
        result = {};
        result_written = false;
        clear_prefixes();
        accounted.fill(false);
        updating = true;
    }

    void Instance::Impl::ContinuationState::end_borrow() noexcept {
        inputs = {};
        notices = {};
        updating = false;
    }

    void Instance::Impl::ContinuationState::publish_candidate(
        HyprimateContinuationFrameResultV1 &result_out,
        std::span<HyprimateContinuationDrawV1> draws_out) noexcept {
        candidate = true;
        result_out = result;
        std::copy_n(draws.begin(), result_out.draw_count, draws_out.begin());
    }

    bool Instance::Impl::ContinuationState::has_unaccounted_draw(
        std::uint32_t draw) const noexcept {
        return candidate && draw < result.draw_count && !accounted[draw];
    }

    bool Instance::Impl::ContinuationState::account_draw(std::uint32_t draw) noexcept {
        if (!has_unaccounted_draw(draw)) return false;
        accounted[draw] = true;
        return true;
    }

    bool Instance::Impl::ContinuationState::accept(std::uint64_t tick) noexcept {
        if (!candidate || tick != screen.tick ||
            !std::all_of(accounted.begin(), accounted.begin() + result.draw_count, [](bool value) {
                return value;
            }))
            return false;
        candidate = false;
        clear_prefixes();
        return true;
    }

    void Instance::Impl::ContinuationState::reject() noexcept {
        clear_prefixes();
    }
}  // namespace hyprimate::shader

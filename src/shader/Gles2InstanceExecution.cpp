// GLES 2.0 Instance initialization and pass-graph execution, extracted from
// GlesRuntime.cpp so ES 2.0 orchestration stays cleanly separated from ES 3.x /
// WASM / continuation / window-lifecycle execution.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include "Gles2RasterExecution.hpp"
#include "Gles2RasterTargets.hpp"
#include "GlesRuntimePrivate.hpp"
#include "GlesState.hpp"
#include "shared/ScopeExit.hpp"

namespace hyprimate::shader {
    using namespace gles_detail;

    bool Instance::initialize_gles2(Program &program,
        unsigned width,
        unsigned height,
        std::string &error,
        std::size_t ancillary_bytes,
        std::optional<unsigned> continuation) {
        const auto &prepared = *program.m_impl;
        if (continuation) return fail(error, "GLES 2.0 does not support continuation instances");
        if (!prepared.owner_context_is_current())
            return fail(error, "GLES 2.0 instance requires its prepared owner context");
        for (const auto &[name, field] : prepared.gles2_raster->bound_fields) {
            if (!field.alive())
                return fail(error, "bound field '" + name + "' is expired or released");
        }
        const Extent capture{width, height};
        if (!capture.bounded() || !prepared.limits.viewport_fits(width, height))
            return fail(error, "invalid GLES 2.0 capture dimensions");
        if (ancillary_bytes > MAX_INSTANCE_BYTES - prepared.immutable_asset_bytes)
            return fail(error, "shader instance exceeds its 128 MiB storage budget");
        const auto budget = MAX_INSTANCE_BYTES - prepared.immutable_asset_bytes - ancillary_bytes;
        const bool needs_targets = prepared.package.passes.size() > 1 ||
                                   prepared.package.passes.back().depth_test != DepthTest::Disabled;
        const bool reuse = m_impl && m_impl->owner == program.m_impl &&
                           !m_impl->transaction.faulted &&
                           (!needs_targets || m_impl->gpu.capture == capture);
        if (reuse) {
            if (m_impl->gpu.gles2_targets && m_impl->gpu.gles2_targets->bytes() > budget)
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
        } else {
            auto instance = std::make_shared<Impl>();
            instance->owner = program.m_impl;
            if (needs_targets) {
                const auto &raster = *prepared.gles2_raster;
                auto targets = Gles2RasterTargets::create(prepared.package,
                    raster.capabilities,
                    std::span{raster.variant_counts}.first(prepared.package.passes.size()),
                    capture,
                    prepared.limits,
                    budget);
                if (!targets) return fail(error, targets.error());
                instance->stats.allocated_bytes = targets->bytes();
                instance->stats.allocations = targets->storage_allocations();
                instance->gpu.gles2_targets.emplace(std::move(*targets));
            }
            m_impl = std::move(instance);
        }
        m_impl->gpu.capture = capture;
        m_impl->gpu.asset_budget_bytes = prepared.immutable_asset_bytes;
        m_impl->gpu.ancillary_bytes = ancillary_bytes;
        return true;
    }

    bool Instance::Impl::execute_gles2(
        const Source &source, const Target &target, bool live, std::string &error) {
        if (!admit_nonwindow_raster(false, error)) return false;
        return draw_gles2(source, target, live, nullptr, error);
    }

    bool Instance::Impl::draw_gles2(const Source &source,
        const Target &target,
        bool live,
        const Timing *window_frame,
        std::string &error) {
        if (!gpu.armed || !owner->owner_context_is_current())
            return fail(error, "GLES 2.0 draw requires its prepared owner context");
        for (const auto &[name, field] : owner->gles2_raster->bound_fields) {
            if (!field.alive())
                return fail(error, "bound field '" + name + "' is expired or released");
        }
        if (!window_frame && !live && !transaction.primed)
            return fail(error, "read-only shader draw requires a live initialization");
        if (!target.clips.empty() || target.private_clip || target.final_viewport ||
            target.private_output || (!window_frame && target.physical_placement))
            return fail(error,
                "clipped, mapped or leased output is outside the GLES 2.0 direct raster path");
        if (target.composite && (!owner->direct() || target.clear_before_render))
            return fail(error, "incompatible in-place shader presentation");
        const Extent extent{target.width, target.height};
        if (!extent.bounded() || !owner->limits.viewport_fits(extent.width, extent.height) ||
            target.origin_x < 0 || target.origin_y < 0 ||
            std::int64_t{target.origin_x} + extent.width > std::numeric_limits<GLint>::max() ||
            std::int64_t{target.origin_y} + extent.height > std::numeric_limits<GLint>::max() ||
            !std::ranges::all_of(target.domain, [](float value) { return std::isfinite(value); }) ||
            target.domain[2] <= 0 || target.domain[3] <= 0)
            return fail(error, "invalid borrowed shader target dimensions or domain");
        if (!target.window_rounding.valid() || !std::isfinite(target.window_rounding_power) ||
            target.window_rounding_power <= 0)
            return fail(error, "invalid native window rounding metadata");
        const GLuint destination = owner->uses_destination ? source.destination_texture : 0;
        if (!source.texture || source.texture == target.texture || !source.width ||
            !source.height || source.width > static_cast<unsigned>(owner->limits.texture) ||
            source.height > static_cast<unsigned>(owner->limits.texture) ||
            !valid_source_uv(source.uv) ||
            (owner->uses_destination && (!destination || destination == target.texture ||
                                            !valid_source_uv(source.destination_uv))) ||
            (!target.framebuffer && target.texture))
            return fail(error, "invalid or aliased borrowed shader texture/framebuffer");
        if (!gl_ok(error, "entering GLES 2.0 shader draw") ||
            !can_replace_bound_program(static_cast<GLuint>(integer(GL_CURRENT_PROGRAM)), error))
            return false;
        if (glIsTexture(source.texture) != GL_TRUE ||
            (destination && glIsTexture(destination) != GL_TRUE) ||
            (target.framebuffer && glIsFramebuffer(target.framebuffer) != GL_TRUE))
            return fail(error, "invalid borrowed shader texture/framebuffer");
        {
            const auto previous_texture = integer(GL_TEXTURE_BINDING_2D);
            const hyprimate::ScopeExit restore_texture{
                [&]() noexcept { glBindTexture(GL_TEXTURE_2D, previous_texture); }};
            glBindTexture(GL_TEXTURE_2D, source.texture);
            if (destination && destination != source.texture)
                glBindTexture(GL_TEXTURE_2D, destination);
            if (!gl_ok(error, "validating borrowed GLES 2.0 sample textures")) return false;
        }
        const auto &raster = *owner->gles2_raster;
        const auto *resources = gpu.gles2_targets ? &*gpu.gles2_targets : nullptr;
        const bool commit = live && (window_frame || !transaction.primed || transaction.pending);
        const auto &timing = window_frame ? *window_frame
                             : commit     ? transaction.pending_frame
                                          : transaction.committed_frame;
        const Frame &frame = timing.frame;
        const auto &seed = timing.seed;
        {
            const auto framebuffer = integer(GL_FRAMEBUFFER_BINDING);
            const hyprimate::ScopeExit restore_framebuffer{
                [&]() noexcept { glBindFramebuffer(GL_FRAMEBUFFER, framebuffer); }};
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                return fail(error, "incomplete borrowed GLES 2.0 framebuffer");
            if (target.framebuffer) {
                for (const auto attachment :
                    {GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT}) {
                    GLint type = 0, name = 0;
                    glGetFramebufferAttachmentParameteriv(
                        GL_FRAMEBUFFER, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
                    if (type == GL_TEXTURE)
                        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
                            attachment,
                            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                            &name);
                    const auto texture = static_cast<GLuint>(name);
                    bool owned = false;
                    if (texture) {
                        for (std::size_t i = 0; i < owner->package.textures.size(); ++i)
                            if (owner->assets[i] == texture) {
                                owned = true;
                                break;
                            }
                        if (!owned && resources && resources->owns(texture)) owned = true;
                    }
                    if ((texture &&
                            (owned || texture == source.texture || texture == destination)) ||
                        (attachment == GL_COLOR_ATTACHMENT0 && target.texture &&
                            target.texture != texture))
                        return fail(
                            error, "invalid or aliased borrowed GLES 2.0 framebuffer attachment");
                }
                if (!gl_ok(error, "validating borrowed GLES 2.0 framebuffer attachments"))
                    return false;
            }
            std::array<GLint, 4> viewport{}, scissor{};
            glGetIntegerv(GL_VIEWPORT, viewport.data());
            glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
            const bool scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
            const bool depth = glIsEnabled(GL_DEPTH_TEST);
            const bool stencil = glIsEnabled(GL_STENCIL_TEST);
            const hyprimate::ScopeExit restore_raster{[&]() noexcept {
                if (stencil) glEnable(GL_STENCIL_TEST);
                if (depth) glEnable(GL_DEPTH_TEST);
                if (!scissor_enabled) glDisable(GL_SCISSOR_TEST);
                glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
                glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            }};
            if (!scissor_enabled) glEnable(GL_SCISSOR_TEST);
            if (depth) glDisable(GL_DEPTH_TEST);
            if (stencil) glDisable(GL_STENCIL_TEST);
            const auto draw = [&](const Gles2RasterPass &pass,
                                  const Target &output,
                                  bool clear,
                                  unsigned iteration,
                                  unsigned iterations) {
                glBindFramebuffer(GL_FRAMEBUFFER, output.framebuffer);
                glViewport(output.origin_x, output.origin_y, output.width, output.height);
                glScissor(output.origin_x, output.origin_y, output.width, output.height);
                if (clear) {
                    std::array<GLfloat, 4> previous_clear{};
                    glGetFloatv(GL_COLOR_CLEAR_VALUE, previous_clear.data());
                    glClearColor(0, 0, 0, 0);
                    if (output.submitted) *output.submitted = true;
                    glClear(GL_COLOR_BUFFER_BIT);
                    glClearColor(
                        previous_clear[0], previous_clear[1], previous_clear[2], previous_clear[3]);
                }
                if (const auto drawn = pass.draw(frame,
                        source,
                        output,
                        timing.raster_values ? *timing.raster_values : owner->values,
                        resources,
                        {iteration, iterations, seed});
                    !drawn)
                    return fail(error, drawn.error());
                ++stats.draws;
                return true;
            };
            const auto &passes = owner->package.passes;
            std::array<std::size_t, MAX_PASSES> variant_base{};
            for (std::size_t i = 0, total = 0; i < passes.size(); ++i) {
                variant_base[i] = total;
                total += raster.variant_counts[i];
            }
            if (resources) {
                // Reconstruct intermediates independently of the caller's
                // presentation color mask. The final draw still respects it.
                // Initialize passes run once per instance, update passes once
                // per committed tick, render passes on every draw.
                std::array<GLboolean, 4> color_mask{};
                glGetBooleanv(GL_COLOR_WRITEMASK, color_mask.data());
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                const hyprimate::ScopeExit restore_color{[&]() noexcept {
                    glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
                }};
                const bool run_initialize = commit && !transaction.primed;
                for (std::size_t i = 0; i + 1 < passes.size(); ++i) {
                    const auto &pass = passes[i];
                    if (!pass.cpu.empty() || (pass.phase == Phase::Initialize && !run_initialize) ||
                        (pass.phase == Phase::Update && !commit))
                        continue;
                    for (unsigned iteration = 0; iteration < pass.iterations; ++iteration) {
                        for (unsigned j = 0; j < raster.variant_counts[i]; ++j) {
                            resources->attach(i, j);
                            const auto &lease = resources->target(i, j);
                            const Target intermediate{.framebuffer = lease.framebuffer,
                                .width = lease.width,
                                .height = lease.height,
                                .blur_mask = target.blur_mask,
                                .window_rounding = target.window_rounding,
                                .window_rounding_power = target.window_rounding_power};
                            if (!draw(raster.variants[variant_base[i] + j],
                                    intermediate,
                                    pass.clear,
                                    iteration,
                                    pass.iterations)) {
                                // A half-advanced persistent state cannot be replayed.
                                if (pass.phase != Phase::Render) transaction.faulted = true;
                                return false;
                            }
                        }
                        gpu.gles2_targets->swap_writes(i);
                        switch (pass.phase) {
                            case Phase::Initialize:
                                ++stats.initialize_passes;
                                break;
                            case Phase::Update:
                                ++stats.update_passes;
                                break;
                            case Phase::Render:
                                ++stats.render_passes;
                                break;
                        }
                    }
                }
                if (!gl_ok(error, "executing GLES 2.0 intermediate raster passes")) {
                    transaction.faulted = true;
                    return false;
                }
            }
            {
                // A final pass with depth_test owns a runtime depth renderbuffer
                // sized to the output extent: attach it around the draw, detach
                // after on every path. The default framebuffer cannot host it.
                // The borrowed FBO's own depth attachment must survive the
                // draw untouched: capture it before attaching, restore it after.
                struct DepthLease {
                    GLuint framebuffer = 0;
                    GLenum object_type = GL_NONE;
                    GLuint object_name = 0;
                    GLint level = 0;
                    void restore() noexcept {
                        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                        switch (object_type) {
                            case GL_RENDERBUFFER:
                                glFramebufferRenderbuffer(GL_FRAMEBUFFER,
                                    GL_DEPTH_ATTACHMENT,
                                    GL_RENDERBUFFER,
                                    object_name);
                                break;
                            case GL_TEXTURE:
                                glFramebufferTexture2D(GL_FRAMEBUFFER,
                                    GL_DEPTH_ATTACHMENT,
                                    GL_TEXTURE_2D,
                                    object_name,
                                    level);
                                break;
                            default:
                                glFramebufferRenderbuffer(
                                    GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
                                break;
                        }
                    }
                };
                struct DepthRestore {
                    DepthLease lease;
                    void operator()() noexcept {
                        lease.restore();
                    }
                };
                std::optional<hyprimate::ScopeExit<DepthRestore>> depth_lease;
                if (passes.back().depth_test != DepthTest::Disabled) {
                    if (!target.framebuffer)
                        return fail(error,
                            "depth on the default framebuffer is outside the GLES 2.0 direct "
                            "raster path");
                    if (extent != gpu.capture)
                        return fail(error,
                            "final depth pass target extent does not match initialized capture "
                            "extent");
                    const GLuint depth = resources ? resources->output_depth(passes.size() - 1) : 0;
                    if (!depth)
                        return fail(error, "final depth pass has no runtime-owned depth buffer");
                    DepthLease lease;
                    lease.framebuffer = target.framebuffer;
                    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
                    GLint param = 0;
                    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
                        GL_DEPTH_ATTACHMENT,
                        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                        &param);
                    lease.object_type = static_cast<GLenum>(param);
                    if (lease.object_type != GL_NONE) {
                        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
                            GL_DEPTH_ATTACHMENT,
                            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                            &param);
                        lease.object_name = static_cast<GLuint>(param);
                        if (lease.object_type == GL_TEXTURE) {
                            // 0x8CD2 is GL_FRAMEBUFFER_ATTACHMENT_OBJECT_LEVEL,
                            // absent from this system's ES3 header.
                            glGetFramebufferAttachmentParameteriv(
                                GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, 0x8CD2, &param);
                            lease.level = param;
                        }
                    }
                    glFramebufferRenderbuffer(
                        GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
                    depth_lease.emplace(DepthRestore{std::move(lease)});
                    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                        return fail(error,
                            "incomplete borrowed GLES 2.0 framebuffer with runtime depth buffer");
                }
                if (!draw(raster.variants[variant_base[passes.size() - 1]],
                        target,
                        !target.composite && (passes.back().clear || target.clear_before_render),
                        0,
                        1))
                    return false;
            }
            ++stats.render_passes;
        }
        if (!gl_ok(error, "restoring GLES 2.0 shader target state")) return false;
        if (commit && !window_frame) {
            transaction.committed_frame = transaction.pending_frame;
            transaction.pending = false;
            transaction.primed = true;
        }
        return true;
    }

}  // namespace hyprimate::shader

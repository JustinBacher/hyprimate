#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Gles2RasterExecution.hpp"
#include "GlesRuntimePrivate.hpp"
#include "compute/Compute.hpp"
#include "diagnostics/SmokeRasterObserver.hpp"
#include "diagnostics/WorkerReceiptMarker.hpp"
#include "shared/ScopeExit.hpp"
#include "shared/Trace.hpp"

namespace hyprimate::shader {
    using namespace gles_detail;

    namespace {

        GLint attachment(GLenum point, GLenum parameter) {
            GLint value = 0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, point, parameter, &value);
            return value;
        }

        bool valid_source_uv(const std::array<float, 4> &r) {
            // Permit float rounding at the far edge of a host-computed rect.
            constexpr float ONE = 1.000001F;
            return std::ranges::all_of(r, [](float f) { return std::isfinite(f); }) && r[0] >= 0 &&
                   r[1] >= 0 && r[2] > 0 && r[3] > 0 && r[0] + r[2] <= ONE && r[1] + r[3] <= ONE;
        }
        constexpr GLenum PRIMITIVES_GENERATED_QUERY = 0x8C87;

        bool window_rectangles_allow_compute(const Limits &limits) {
            constexpr GLenum mode = 0x8F13, count = 0x8F15;  // EXT_window_rectangles
            constexpr GLint exclusive = 0x8F11;
            return !limits.window_rectangles || (integer(mode) == exclusive && integer(count) == 0);
        }

        bool validate_depth_state(const Limits &limits, std::string &error) {
            constexpr GLenum origin = 0x935C, mode = 0x935D;  // EXT_clip_control
            constexpr GLint lower_left = 0x8CA1, negative_one_to_one = 0x935E;
            constexpr GLenum clamp = 0x864F;  // EXT_depth_clamp / NV_depth_clamp
            if (limits.clip_control &&
                (integer(origin) != lower_left || integer(mode) != negative_one_to_one))
                return fail(error, "depth package requires default EXT_clip_control state");
            if (limits.depth_clamp && glIsEnabled(clamp))
                return fail(error, "depth package cannot run with active depth clamp");
            return true;
        }

        // Depth state is confined to the draw and restored to the caller.
        struct DepthState {
            GLboolean mask = GL_TRUE;
            GLint function = integer(GL_DEPTH_FUNC);
            GLboolean current_mask = GL_TRUE;
            bool write = true;

            DepthState(DepthTest test, bool clears, bool depth_write) : write(depth_write) {
                glGetBooleanv(GL_DEPTH_WRITEMASK, &mask);
                current_mask = mask;
                glEnable(GL_DEPTH_TEST);
                glDepthFunc(test == DepthTest::Less ? GL_LESS : GL_LEQUAL);
                set_mask(clears || write);
            }
            void set_mask(bool enabled) {
                const GLboolean next = enabled ? GL_TRUE : GL_FALSE;
                if (current_mask != next) {
                    glDepthMask(next);
                    current_mask = next;
                }
            }
            void drawing() {
                set_mask(write);
            }
            ~DepthState() {
                glDepthFunc(function);
                set_mask(mask == GL_TRUE);
                glDisable(GL_DEPTH_TEST);
            }
        };

        // Never attach private depth to the host's framebuffer. This temporary
        // FBO borrows only the already-validated color texture and drops that
        // reference before returning, including on failed draws.
        struct WindowDepthLease {
            GLuint framebuffer;
            GLint previous;
            WindowDepthLease(GLuint fbo, GLuint color, GLuint depth)
                : framebuffer(fbo), previous(integer(GL_DRAW_FRAMEBUFFER_BINDING)) {
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
                glFramebufferTexture2D(
                    GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
                glFramebufferRenderbuffer(
                    GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
                constexpr GLenum slot = GL_COLOR_ATTACHMENT0;
                glDrawBuffers(1, &slot);
            }
            ~WindowDepthLease() {
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
                glFramebufferTexture2D(
                    GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previous);
            }
        };

        void frame_uniforms(const CompiledPass &gpu,
            const Timing &time,
            const Source &source,
            Extent extent,
            const std::array<float, 4> &domain,
            unsigned iter,
            unsigned iterations,
            bool blur_mask,
            const CornerRadii &window_rounding,
            float window_rounding_power) {
            const auto &u = gpu.uniforms;
            const auto &f = time.frame;
            // Skip optimized-out uniforms rather than issuing no-op driver calls.
            if (u[Progress] >= 0) glUniform1f(u[Progress], f.progress);
            if (u[Elapsed] >= 0) glUniform1f(u[Elapsed], f.elapsed);
            if (u[Delta] >= 0) glUniform1f(u[Delta], f.delta);
            if (u[Duration] >= 0) glUniform1f(u[Duration], f.duration);
            if (u[Scale] >= 0) glUniform1f(u[Scale], f.scale);
            if (u[SizeXY] >= 0) glUniform2f(u[SizeXY], f.width, f.height);
            if (u[TargetSize] >= 0)
                glUniform2f(u[TargetSize],
                    static_cast<GLfloat>(extent.width),
                    static_cast<GLfloat>(extent.height));
            if (u[Pointer] >= 0) glUniform2f(u[Pointer], f.pointer_x, f.pointer_y);
            if (u[Seed] >= 0) glUniform4fv(u[Seed], 1, time.seed.data());
            if (u[SourceUV] >= 0) glUniform4fv(u[SourceUV], 1, source.uv.data());
            if (u[Domain] >= 0) glUniform4fv(u[Domain], 1, domain.data());
            if (u[EventID] >= 0) glUniform1i(u[EventID], static_cast<GLint>(f.event));
            if (u[PointerValid] >= 0) glUniform1i(u[PointerValid], f.pointer_valid);
            if (u[Fullscreen] >= 0) glUniform1i(u[Fullscreen], f.fullscreen);
            if (u[Iteration] >= 0) glUniform1i(u[Iteration], static_cast<GLint>(iter));
            if (u[Iterations] >= 0) glUniform1i(u[Iterations], static_cast<GLint>(iterations));
            if (u[DestinationUV] >= 0)
                glUniform4fv(u[DestinationUV], 1, source.destination_uv.data());
            if (u[Geometry] >= 0) glUniform4fv(u[Geometry], 1, f.geometry.data());
            if (u[PreviousGeometry] >= 0)
                glUniform4fv(u[PreviousGeometry], 1, f.previous_geometry.data());
            if (u[Velocity] >= 0) glUniform4fv(u[Velocity], 1, f.velocity.data());
            if (u[Direction] >= 0) glUniform1f(u[Direction], f.direction);
            if (u[Held] >= 0) glUniform1i(u[Held], f.held);
            if (u[Settling] >= 0) glUniform1i(u[Settling], f.settling);
            if (u[BlurMask] >= 0) glUniform1i(u[BlurMask], blur_mask);
            if (u[WindowRounding] >= 0) glUniform1f(u[WindowRounding], window_rounding.max());
            if (u[WindowRadii] >= 0)
                glUniform4f(u[WindowRadii],
                    window_rounding.topLeft,
                    window_rounding.topRight,
                    window_rounding.bottomRight,
                    window_rounding.bottomLeft);
            if (u[WindowRoundingPower] >= 0)
                glUniform1f(u[WindowRoundingPower], window_rounding_power);
            if (u[WindowBody] >= 0) glUniform4fv(u[WindowBody], 1, f.window_body.data());
            if (u[WindowGoalBody] >= 0)
                glUniform4fv(u[WindowGoalBody], 1, f.window_goal_body.data());
            if (u[WindowCursor] >= 0) glUniform2fv(u[WindowCursor], 1, f.window_cursor.data());
            if (u[WindowCursorValid] >= 0) glUniform1i(u[WindowCursorValid], f.window_cursor_valid);
            if (u[DragVelocity] >= 0) glUniform2fv(u[DragVelocity], 1, f.drag_velocity.data());
            if (u[DragVelocityValid] >= 0) glUniform1i(u[DragVelocityValid], f.drag_velocity_valid);
            if (u[LowerSceneAvailable] >= 0)
                glUniform1i(u[LowerSceneAvailable], source.lower_scene != 0 && !blur_mask);
            if (u[LowerSceneUV] >= 0)
                glUniform4fv(u[LowerSceneUV], 1, source.lower_scene_uv.data());
            if (u[WorkspaceLiveMix] >= 0)
                glUniform2fv(u[WorkspaceLiveMix], 1, source.workspace_view_mix.data());
            if (u[WorkspaceSameWallpaper] >= 0)
                glUniform1i(u[WorkspaceSameWallpaper], source.workspace_same_wallpaper);
            if (source.workspace_scene) {
                const auto &scene = *source.workspace_scene;
                if (u[SceneProjection] >= 0)
                    glUniformMatrix4fv(u[SceneProjection], 1, GL_FALSE, scene.projection.data());
                if (u[SceneInverse] >= 0)
                    glUniformMatrix4fv(u[SceneInverse], 1, GL_FALSE, scene.inverse.data());
                if (u[SceneFrom] >= 0) glUniform4fv(u[SceneFrom], 1, scene.from.data());
                if (u[SceneTo] >= 0) glUniform4fv(u[SceneTo], 1, scene.to.data());
                if (u[SceneCamera] >= 0) glUniform4fv(u[SceneCamera], 1, scene.camera.data());
                if (u[SceneOrigin] >= 0) glUniform4fv(u[SceneOrigin], 1, scene.origin.data());
                if (u[SceneOptions] >= 0) glUniform4fv(u[SceneOptions], 1, scene.options.data());
            }
            if (source.snapshot_sampling) {
                const auto &snapshot = *source.snapshot_sampling;
                if (u[SnapshotBacking] >= 0)
                    glUniform2iv(u[SnapshotBacking], 1, snapshot.backing_size.data());
                if (u[SnapshotCropOrigin] >= 0)
                    glUniform2iv(u[SnapshotCropOrigin], 1, snapshot.crop_origin.data());
                if (u[SnapshotRect] >= 0)
                    glUniform4fv(u[SnapshotRect], 1, snapshot.presentation.data());
            } else {
                if (u[SnapshotBacking] >= 0) glUniform2i(u[SnapshotBacking], 0, 0);
                if (u[SnapshotCropOrigin] >= 0) glUniform2i(u[SnapshotCropOrigin], 0, 0);
                if (u[SnapshotRect] >= 0) glUniform4f(u[SnapshotRect], 0, 0, 0, 0);
            }
            if (!gpu.uses_environment) return;
            const auto &env = source.environment;
            if (u[OutputSize] >= 0) glUniform2fv(u[OutputSize], 1, env.output_size.data());
            if (u[OutputOrigin] >= 0) glUniform2fv(u[OutputOrigin], 1, env.output_origin.data());
            if (u[OutputRect] >= 0) glUniform4fv(u[OutputRect], 1, env.output_rect.data());
            if (u[OriginalUV] >= 0) glUniform4fv(u[OriginalUV], 1, env.original_uv.data());
            if (u[OriginalAvailable] >= 0) glUniform1i(u[OriginalAvailable], env.original != 0);
            if (u[ProcessedAvailable] >= 0) glUniform1i(u[ProcessedAvailable], env.processed != 0);
            if (u[StateAvailable] >= 0) glUniform1i(u[StateAvailable], env.state != 0);
            if (u[DisturbancesAvailable] >= 0)
                glUniform1i(u[DisturbancesAvailable], env.disturbances != 0);
            if (u[InteractionCount] >= 0)
                glUniform1i(u[InteractionCount], static_cast<GLint>(env.interactions.size()));
        }

        compute::ParameterValue parameter_value(const Parameter &parameter, const Value &value) {
            compute::ParameterValue result;
            result.lanes = parameter.initial.type == ValueType::Vec2   ? 2U
                           : parameter.initial.type == ValueType::Vec3 ? 3U
                           : parameter.initial.type == ValueType::Vec4 ? 4U
                                                                       : 1U;
            if (parameter.initial.type == ValueType::Int ||
                parameter.initial.type == ValueType::Bool) {
                std::array<std::int32_t, 4> numbers{};
                numbers[0] = value.type == ValueType::Bool ? (value.integer != 0) : value.integer;
                result.data = numbers;
            } else {
                result.data = value.numbers;
            }
            return result;
        }

        bool prepare_private_depth_target(auto &instance,
            const Target &target,
            std::uint32_t output_depth_groups,
            std::optional<Target> &depth_target,
            std::optional<WindowDepthLease> &depth_lease,
            std::string &error) {
            const auto &lease = *target.private_output;
            if (!instance.gpu.prepare_output_depth({lease.width, lease.height},
                    lease.ancillary_bytes,
                    output_depth_groups,
                    instance.storage_limit(),
                    instance.stats,
                    error))
                return false;
            depth_lease.emplace(instance.gpu.private_output_framebuffer, target.texture, 0);
            if (!gl_ok(error, "preparing private output framebuffer") ||
                glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                return fail(error, "incompatible private output color attachment");
            for (const auto &fbo : instance.gpu.framebuffers) {
                if (fbo.size.width || fbo.depth_index == MAX_PASSES ||
                    !(output_depth_groups & (std::uint32_t{1} << fbo.depth_index)))
                    continue;
                glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER,
                    GL_DEPTH_ATTACHMENT,
                    GL_RENDERBUFFER,
                    instance.gpu.depth_attachments[fbo.depth_index].name);
                if (!gl_ok(error, "validating private output depth") ||
                    glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    return fail(error, "incompatible private output color/depth attachments");
            }
            depth_target.emplace(target).framebuffer = instance.gpu.private_output_framebuffer;
            return true;
        }

        bool prepare_window_depth_target(auto &instance,
            const Target &target,
            std::optional<Target> &depth_target,
            std::optional<WindowDepthLease> &depth_lease,
            std::string &error) {
            const Extent size{target.private_output->width, target.private_output->height};
            if (!instance.gpu.prepare_window_depth(size,
                    instance.storage_limit(),
                    target.private_output->ancillary_bytes,
                    instance.stats,
                    error))
                return false;
            depth_lease.emplace(instance.gpu.window_depth.framebuffer,
                target.texture,
                instance.gpu.window_depth.renderbuffer);
            const auto status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            if (!gl_ok(error, "preparing private window output framebuffer")) return false;
            if (status != GL_FRAMEBUFFER_COMPLETE)
                return fail(error, "incompatible window output color/depth attachments");
            depth_target.emplace(target).framebuffer = instance.gpu.window_depth.framebuffer;
            return true;
        }
    }  // namespace

    bool Instance::Impl::owns_texture(GLuint name) const {
        const auto *peer = capture_parent ? capture_parent : capture_lane.get();
        return std::ranges::find(owner->assets, name) != owner->assets.end() ||
               gpu.owns_texture(name) || (peer && peer->gpu.owns_texture(name)) ||
               (owner->compute_device && owner->compute_device->owns_texture(name));
    }

    std::optional<std::uint64_t> Instance::Impl::storage_limit() const noexcept {
        auto remaining = MAX_INSTANCE_BYTES;
        const auto *peer = capture_parent ? capture_parent : capture_lane.get();
        if (!peer) return remaining;
        const auto charge = [&](const Impl &other, std::uint64_t shared_assets) {
            const auto owned = other.gpu.owned_budget_bytes(other.stats.allocated_bytes);
            const auto assets = other.gpu.asset_budget_bytes - shared_assets;
            const auto ancillary = other.gpu.ancillary_bytes;
            if (!GpuResourceStore::budget_fits(remaining, owned, assets, ancillary)) return false;
            remaining -= owned + assets + ancillary;
            return true;
        };
        // Replacing an instance of this program shares its immutable assets;
        // a private capture lane pays only for its own retained guest/storage.
        const auto shared = !capture_lane_role && capture_parent && peer->owner == owner
                                ? owner->immutable_asset_bytes
                                : 0;
        if (!charge(*peer, shared)) return std::nullopt;
        const auto *other_lane = peer->capture_lane.get();
        if (other_lane && other_lane != this && !charge(*other_lane, 0)) return std::nullopt;
        return remaining;
    }

    bool Instance::Impl::budget_fits(
        std::uint64_t owned, std::uint64_t assets, std::uint64_t ancillary) const noexcept {
        return GpuResourceStore::budget_fits(storage_limit(), owned, assets, ancillary);
    }

    bool Instance::Impl::allocate_first_owner(Extent extent, std::string &error) {
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        const auto textures = gpu.first_owner.textures;
#endif
        if (!gpu.allocate_first_owner(*owner, extent, stats, error)) return false;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        if (!capture_lane_role && smoke_live_timing_enabled()) {
            smoke_live.first_owner_extent = extent;
            smoke_live.first_owner_textures = textures;
        }
#endif
        return true;
    }
    bool Instance::Impl::validate_target(
        const Source &source, const Target &target, std::string &error) const {
        if (owner->requires_physical_placement &&
            (!target.physical_placement ||
                !std::ranges::all_of(
                    target.physical_placement->origin, [](float x) { return std::isfinite(x); }) ||
                !std::ranges::all_of(
                    target.physical_placement->source, [](float x) { return std::isfinite(x); }) ||
                target.physical_placement->source[2] <= 0 ||
                target.physical_placement->source[3] <= 0))
            return fail(
                error, "physical window coordinates require a finite positive target placement");

        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            return fail(error, "borrowed output framebuffer is incomplete");
        }

        if (target.framebuffer == 0) {
            return true;
        }
        const auto type = attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
        if (type == GL_NONE) {
            return fail(error, "borrowed output is missing color attachment zero");
        }
        const auto color = type == GL_TEXTURE ? static_cast<GLuint>(attachment(GL_COLOR_ATTACHMENT0,
                                                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME))
                                              : 0;
        const auto &env = source.environment;
        const auto aliases_environment = [&](GLuint name) {
            return owner->package.environment.used() &&
                   (name == env.original || name == env.processed || name == env.state ||
                       name == env.disturbances);
        };
        const auto aliases_workspace = [&](GLuint name) {
            if (!name) return false;
            if (std::ranges::find(source.workspace_views, name) != source.workspace_views.end())
                return true;
            if (!source.workspace_scene) return false;
            for (const auto items :
                {source.workspace_scene->previews, source.workspace_scene->foreground})
                for (const auto &item : items)
                    if (std::ranges::find(item.textures, name) != item.textures.end()) return true;
            return false;
        };
        if ((target.texture != 0 && target.texture != color) ||
            (color && color == source.texture) ||
            (color && (color == source.destination_texture || color == source.lower_scene)) ||
            (color != 0 &&
                (owns_texture(color) || aliases_environment(color) || aliases_workspace(color)))) {
            return fail(error,
                "borrowed framebuffer color attachment aliases an input or disagrees with its "
                "texture");
        }
        // Even disabled slots can alias sampled inputs or compute-owned storage.
        const bool samples_attachments =
            owner->samples_borrowed_target || owner->workspace_view_mask != 0;
        if (samples_attachments || owner->compute_device) {
            const auto aliases = [&](GLenum point) {
                if (attachment(point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) != GL_TEXTURE) {
                    return false;
                }
                const auto name =
                    static_cast<GLuint>(attachment(point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME));
                if (samples_attachments)
                    return name == source.texture || name == source.destination_texture ||
                           name == source.lower_scene || owns_texture(name) ||
                           aliases_environment(name) || aliases_workspace(name);
                return owner->compute_device->owns_texture(name);
            };
            for (GLint i = 1; i < owner->limits.color_attachments; ++i) {
                if (aliases(GL_COLOR_ATTACHMENT0 + i)) {
                    return fail(error, "borrowed output attachments alias a shader input");
                }
            }
            if (aliases(GL_DEPTH_ATTACHMENT) || aliases(GL_STENCIL_ATTACHMENT)) {
                return fail(error, "borrowed depth/stencil attachments alias a shader input");
            }
        }
        const auto component =
            attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE);
        if (component == GL_INT || component == GL_UNSIGNED_INT) {
            return fail(error, "integer borrowed output is not a native color target");
        }
        const auto alpha_size = [] {
            return attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE);
        };
        const auto alpha_bits = owner->requires_final_alpha ? alpha_size() : 0;
        if (owner->requires_final_alpha && alpha_bits <= 0) {
            return fail(error,
                "window lifecycle destination_over requires a private color attachment with alpha");
        }
        if (component == GL_FLOAT && (owner->blends_final || target.composite) &&
            !owner->limits.float_blend &&
            (attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE) == 32 ||
                attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE) == 32 ||
                attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE) == 32 ||
                (owner->requires_final_alpha ? alpha_bits : alpha_size()) == 32)) {
            return fail(error, "borrowed 32-bit float target does not support blending");
        }
        return true;
    }
    bool Instance::Impl::dispatch_compute(std::size_t pass_index,
        unsigned iteration,
        const Timing &time,
        compute::Batch &batch,
        std::string &error) {
        const auto &pass = owner->package.passes[pass_index];
        const auto &compiled = owner->passes[pass_index];
        std::array<compute::Field *, MAX_TEXTURES> outputs{};
        for (std::size_t i = 0; i < pass.outputs.size(); ++i)
            outputs[i] = &gpu.field(pass.outputs[i]);
        const auto publish_outputs = [&] {
            for (const Ref output : pass.outputs)
                if (output.side == Side::Write) gpu.fields[output.index].read ^= 1U;
        };
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        if (benchmark_cpu) {
            benchmark_cpu->run(pass.phase == Phase::Initialize,
                time.seed[0],
                owner->values[0].numbers[0],
                time.frame.delta,
                {outputs.data(), pass.outputs.size()});
            publish_outputs();
            return true;
        }
#endif
        std::array<const compute::Field *, MAX_TEXTURES> inputs{};
        for (std::size_t i = 0; i < pass.inputs.size(); ++i)
            inputs[i] = &gpu.field(pass.inputs[i].resource);
        std::array<compute::ParameterValue, MAX_PARAMETERS + 6> parameters{};
        std::size_t count = 0;
        const auto &values = time.raster_values ? *time.raster_values
                             : guest.state      ? guest.state->values
                                                : owner->values;
        for (std::size_t i = 0; i < owner->package.parameters.size(); ++i)
            parameters[count++] = parameter_value(owner->package.parameters[i], values[i]);
        const auto push_float = [&](float value) {
            compute::ParameterValue v;
            v.data = std::array<float, 4>{value, 0, 0, 0};
            parameters[count++] = v;
        };
        const auto push_int = [&](std::int32_t value) {
            compute::ParameterValue v;
            v.data = std::array<std::int32_t, 4>{value, 0, 0, 0};
            parameters[count++] = v;
        };
        push_float(time.frame.delta);
        push_float(time.frame.elapsed);
        push_float(time.frame.progress);
        push_int(static_cast<std::int32_t>(iteration));
        push_int(static_cast<std::int32_t>(pass.iterations));
        compute::ParameterValue seed;
        seed.lanes = 4;
        seed.data = time.seed;
        parameters[count++] = seed;
        const auto before = owner->compute_device->statistics();
        const auto result = batch.dispatch(compiled.kernel->kernel,
            {inputs.data(), pass.inputs.size()},
            {outputs.data(), pass.outputs.size()},
            {parameters.data(), count});
        const auto after = owner->compute_device->statistics();
        gpu.compute_stats.barriers += after.barriers - before.barriers;
        gpu.compute_stats.fetch_barriers += after.fetch_barriers - before.fetch_barriers;
        gpu.compute_stats.framebuffer_barriers +=
            after.framebuffer_barriers - before.framebuffer_barriers;
        gpu.compute_stats.update_barriers += after.update_barriers - before.update_barriers;
        gpu.compute_stats.image_barriers += after.image_barriers - before.image_barriers;
        gpu.compute_stats.uniform_updates += after.uniform_updates - before.uniform_updates;
        if (!result) return fail(error, result.error());
        if (!gl_ok(error, "submitting shader compute pass")) return false;
        publish_outputs();
        if (compiled.kernel->kernel.backend() == compute::Backend::Native)
            ++gpu.compute_stats.native_dispatches;
        else
            ++gpu.compute_stats.slibs_dispatches;
        return true;
    }
    void Instance::Impl::submit_mesh(
        const Mesh *mesh, unsigned count, unsigned instances, bool instanced, unsigned first) {
        hyprimate::trace::ensure_gpu_context();
        HYPRIMATE_TRACE_GPU_ZONE("Hyprimate shader mesh draw");
        if (!mesh) {
            glDrawArrays(GL_TRIANGLES, static_cast<GLint>(first), static_cast<GLsizei>(count));
            return;
        }
        const auto primitive = draw_primitive(mesh->primitive);
        if (!mesh->indices.empty() || mesh->index_stream) {
            const auto type = mesh->index_stream && mesh->index_stream->format == IndexFormat::U16
                                  ? GL_UNSIGNED_SHORT
                                  : GL_UNSIGNED_INT;
            const auto offset = reinterpret_cast<const void *>(
                std::uintptr_t{first} *
                (type == GL_UNSIGNED_SHORT ? sizeof(std::uint16_t) : sizeof(std::uint32_t)));
            if (instanced) {
                glDrawElementsInstanced(primitive,
                    static_cast<GLsizei>(count),
                    type,
                    offset,
                    static_cast<GLsizei>(instances));
            } else {
                glDrawElements(primitive, static_cast<GLsizei>(count), type, offset);
            }
        } else if (instanced) {
            glDrawArraysInstanced(primitive,
                static_cast<GLint>(first),
                static_cast<GLsizei>(count),
                static_cast<GLsizei>(instances));
        } else {
            glDrawArrays(primitive, static_cast<GLint>(first), static_cast<GLsizei>(count));
        }
    }
    bool Instance::Impl::draw(std::size_t index,
        unsigned iteration,
        const Timing &time,
        const Source &source,
        const Target &target,
        DrawState *guard,
        unsigned &active_blocks,
        bool &clear_final,
        std::string &error) {
        constexpr std::array<float, 4> FULL_DOMAIN{0, 0, 1, 1};
        const auto &pass = owner->package.passes[index];
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        const auto &compiled =
            *diagnostics.select_pass(&owner->passes[index], pass.phase == Phase::Render);
#else
        const auto &compiled = owner->passes[index];
#endif
        auto &fbo = gpu.framebuffers[index];
        const bool final = fbo.name == 0 && !pass.transform_feedback;
        const Mesh *mesh = pass_mesh(owner->package, pass);
        unsigned draw_count =
            mesh ? (mesh->index_stream
                           ? gpu.vaos[static_cast<unsigned>(pass.mesh)].index_count
                           : static_cast<unsigned>(
                                 mesh->indices.empty() ? mesh->count : mesh->indices.size()))
                 : 3U;
        if (mesh && mesh->index_stream && time.staged_index_counts)
            draw_count = (*time.staged_index_counts)[static_cast<unsigned>(pass.mesh)];
        unsigned draw_instances = mesh ? mesh->instances : 1U;
        bool instanced = mesh && mesh->instances != 1;
        const auto &draw_values = time.raster_values ? *time.raster_values
                                  : guest.state      ? guest.state->values
                                                     : owner->values;
        if (mesh && (mesh->drawCountParameter >= 0 || mesh->drawInstancesParameter >= 0)) {
            if (mesh->drawCountParameter >= 0)
                draw_count = static_cast<unsigned>(std::clamp(
                    draw_values[static_cast<std::size_t>(mesh->drawCountParameter)].integer,
                    0,
                    static_cast<int>(draw_count)));
            if (mesh->drawInstancesParameter >= 0) {
                draw_instances = static_cast<unsigned>(std::clamp(
                    draw_values[static_cast<std::size_t>(mesh->drawInstancesParameter)].integer,
                    0,
                    static_cast<int>(mesh->instances)));
                instanced = true;
            }
        }
        unsigned draw_first = 0;
        if (continuation && pass.phase == Phase::Render && final && mesh) {
            const auto &range = continuation_state->draws[continuation_state->selected];
            if (range.first > draw_count || range.count > draw_count - range.first)
                return fail(error, "continuation draw range exceeds mesh capacity");
            const unsigned primitive_size = mesh->primitive == Primitive::Triangles ? 3
                                            : mesh->primitive == Primitive::Lines   ? 2
                                                                                    : 1;
            if (range.first % primitive_size || range.count % primitive_size)
                return fail(error, "continuation draw range splits a primitive");
            draw_first = range.first;
            draw_count = range.count;
        }
        if (continuation && pass.phase == Phase::Render && final && !mesh) {
            const auto &range = continuation_state->draws[continuation_state->selected];
            if (!continuation_state->selected_has_mesh_output &&
                (range.first != 0 || range.count != 3))
                return fail(error, "fullscreen continuation draw requires its complete triangle");
        }
        const bool has_draw = draw_count != 0 && draw_instances != 0;
        // An empty, non-clearing private raster pass has no observable GPU work.
        // Keep initialization, depth, feedback and field sampling on their normal paths.
        if (!has_draw && pass.phase == Phase::Render && !final && !pass.clear &&
            !pass.transform_feedback && pass.depth_test == DepthTest::Disabled &&
            pass.workspace_items == WorkspaceItems::None &&
            std::none_of(compiled.samplers.begin(),
                compiled.samplers.begin() + compiled.sampler_count,
                [](const auto &ref) { return ref.kind == ResourceKind::Field; }) &&
            std::none_of(pass.outputs.begin(), pass.outputs.end(), [](const auto &ref) {
                return ref.side == Side::Write;
            })) {
            if (!gl_ok(error, "executing native shader pass")) return false;
            ++stats.render_passes;
            return true;
        }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        const bool timed_composite = diagnostics.active && final && pass.phase == Phase::Render;
        gles_detail::SmokeDiagnosticSession::CompositeTimer composite_timer{
            diagnostics, timed_composite};
#endif
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        const bool live_composite =
            smoke_live.active && final && pass.phase == Phase::Render && !pass.transform_feedback;
        std::chrono::steady_clock::time_point live_start;
        double live_cpu_start = 0;
        if (live_composite) {
            live_start = diagnostics::smoke_raster::finish_now();
            live_cpu_start = HYPRIMATE_SMOKE_THREAD_CPU_MS();
        }
#endif
        const auto size = final                     ? Extent{target.width, target.height}
                          : pass.transform_feedback ? gpu.capture
                                                    : fbo.size;
        const auto *viewport = final && target.final_viewport ? &*target.final_viewport : nullptr;
        const auto raster = viewport ? Extent{static_cast<unsigned>(viewport->width),
                                           static_cast<unsigned>(viewport->height)}
                                     : size;
        // Consecutive fullscreen raster iterations leave their program, VAO,
        // uniform buffers and fixed state intact. Fields must still be sampled
        // on every pass, so keep those passes on the general path.
        const bool repeated = iteration > 0 && !final && !pass.transform_feedback &&
                              pass.mesh < 0 && pass.depth_test == DepthTest::Disabled &&
                              pass.blend == BlendMode::None &&
                              pass.workspace_items == WorkspaceItems::None &&
                              std::none_of(
                                  compiled.samplers.begin(),
                                  compiled.samplers.begin() + compiled.sampler_count,
                                  [](const auto &ref) { return ref.kind == ResourceKind::Field; });
        // A window's final passes share one depth buffer: only the pass that clears the color
        // target also clears depth, so later passes (clear=false) depth-test against earlier ones.
        const bool depth_clear = pass.depth_test != DepthTest::Disabled &&
                                 (pass.depth_attachment ? pass.depth_attachment->clear
                                                        : (!final || pass.clear || clear_final));
        std::optional<DepthState> depth;
        if (pass.depth_test != DepthTest::Disabled)
            depth.emplace(pass.depth_test,
                depth_clear,
                !pass.depth_attachment || pass.depth_attachment->write);
        if (final || pass.transform_feedback) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
            if (final && target.framebuffer == gpu.private_output_framebuffer &&
                fbo.depth_index != MAX_PASSES)
                glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER,
                    GL_DEPTH_ATTACHMENT,
                    GL_RENDERBUFFER,
                    gpu.depth_attachments[fbo.depth_index].name);
        } else {
            gpu.attach_outputs(fbo, pass, gpu.textures);
        }
        if (!pass.transform_feedback) {
            const auto x = final ? target.origin_x : 0;
            const auto y = final ? target.origin_y : 0;
            if (!repeated) {
                owner->color.viewport(viewport ? viewport->x : x,
                    viewport ? viewport->y : y,
                    raster.width,
                    raster.height);
                owner->color.scissor_test(final);
                if (final) owner->color.scissor_box(x, y, size.width, size.height);
            }
            if (depth_clear) {
                constexpr GLfloat far_depth = 1.0F;
                glClearBufferfv(GL_DEPTH, 0, &far_depth);
                depth->drawing();
            }
            const bool composite = final && target.composite;
            if (!repeated)
                owner->color.blend(static_cast<unsigned>(pass.outputs.size()),
                    composite || pass.blend != BlendMode::None);
            const bool clear = !composite && (pass.clear || (final && clear_final));
            if (final) clear_final = false;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            composite_timer.begin_clear();
#endif
            if (clear) {
                for (std::size_t i = 0; i < pass.outputs.size(); ++i) {
                    glClearBufferfv(GL_COLOR, static_cast<GLint>(i), TRANSPARENT.data());
                }
            }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            composite_timer.begin_draw(clear);
#endif
            if (viewport) {
                // A GL viewport does not explicitly bound raster coverage
                // from wide points or lines. Restrict it after clearing.
                GLint left = x, bottom = y, right = x + static_cast<GLint>(size.width),
                      top = y + static_cast<GLint>(size.height);
                const auto intersect = [&](const Clip &clip) {
                    left = std::clamp(clip.x, left, right);
                    bottom = std::clamp(clip.y, bottom, top);
                    right = std::clamp(clip.x + clip.width, left, right);
                    top = std::clamp(clip.y + clip.height, bottom, top);
                };
                intersect(*viewport);
                if (target.private_clip) intersect(*target.private_clip);
                owner->color.scissor_box(left, bottom, right - left, top - bottom);
            } else if (final && target.private_clip) {
                const auto &clip = *target.private_clip;
                owner->color.scissor_box(clip.x, clip.y, clip.width, clip.height);
            }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            if (live_composite) {
                GLint left = x, bottom = y, right = x + static_cast<GLint>(size.width),
                      top = y + static_cast<GLint>(size.height);
                if (viewport) {
                    const auto intersect = [&](const Clip &clip) {
                        left = std::clamp(clip.x, left, right);
                        bottom = std::clamp(clip.y, bottom, top);
                        right = std::clamp(clip.x + clip.width, left, right);
                        top = std::clamp(clip.y + clip.height, bottom, top);
                    };
                    intersect(*viewport);
                    if (target.private_clip) intersect(*target.private_clip);
                } else if (target.private_clip) {
                    left = target.private_clip->x;
                    bottom = target.private_clip->y;
                    right = left + target.private_clip->width;
                    top = bottom + target.private_clip->height;
                }
                HYPRIMATE_SMOKE_LIVE_TARGET(target.framebuffer,
                    target.texture,
                    target.origin_x,
                    target.origin_y,
                    target.width,
                    target.height,
                    viewport ? viewport->x : x,
                    viewport ? viewport->y : y,
                    raster.width,
                    raster.height,
                    left,
                    bottom,
                    right - left,
                    top - bottom,
                    target.clips.size());
                if (target.composite)
                    for (const auto &clip : target.clips)
                        HYPRIMATE_SMOKE_LIVE_DIRECT_SCISSOR(
                            clip.x, clip.y, clip.width, clip.height);
            }
#endif
        }
        // An empty final pass draws nothing: the clear above is its only
        // observable effect, so program/VAO/uniform/interaction setup that
        // only a draw could consume can be skipped. Sampler field fetches
        // and pass-end bookkeeping keep their normal paths.
        const bool skip_empty_setup = !has_draw && final && pass.phase == Phase::Render &&
                                      !pass.transform_feedback && !repeated;
        if (!repeated && !skip_empty_setup) {
            glUseProgram(compiled.program);
            for (const auto &[location, parameter] : compiled.cpu_parameters)
                set_value(location, draw_values[parameter]);
            if (pass.mesh >= 0) {
                gpu.configure_mesh(*owner, static_cast<unsigned>(pass.mesh), false);
            } else {
                glBindVertexArray(gpu.empty_vao);
            }
        }
        const bool bind_items_at_draw =
            has_draw && !pass.transform_feedback && !(final && target.composite) &&
            pass.workspace_items != WorkspaceItems::None &&
            !(pass.workspace_items == WorkspaceItems::Previews ? source.workspace_scene->previews
                                                               : source.workspace_scene->foreground)
                 .empty();
        const auto bind_sampler = [guard](unsigned unit, GLuint sampler) {
            if (guard)
                guard->bind_sampler(unit, sampler);
            else
                glBindSampler(unit, sampler);
        };
        for (unsigned i = 0; i < compiled.sampler_count; ++i) {
            const auto ref = compiled.samplers[i];
            // The item loop binds these units before every actual submission.
            if (bind_items_at_draw && ref.kind == ResourceKind::WorkspaceItem) continue;
            glActiveTexture(GL_TEXTURE0 + i);
            const bool volume = (compiled.volume_units & (std::uint32_t{1} << i)) != 0;
            glBindTexture(
                volume ? GL_TEXTURE_3D : GL_TEXTURE_2D, gpu.texture(ref, source, owner->assets));
            if (!repeated) bind_sampler(i, linear_host_image(ref.kind) ? owner->source_sampler : 0);
            if (ref.kind == ResourceKind::Field) {
                const auto before = owner->compute_device->statistics();
                auto sampled = owner->compute_device->sample(gpu.field(ref));
                if (guard) guard->invalidate_samplers();
                const auto after = owner->compute_device->statistics();
                gpu.compute_stats.barriers += after.barriers - before.barriers;
                gpu.compute_stats.fetch_barriers += after.fetch_barriers - before.fetch_barriers;
                if (!sampled) {
                    error = sampled.error();
                    return false;
                }
                ++gpu.compute_stats.samples;
                glBindTexture(GL_TEXTURE_2D, sampled->texture);
                bind_sampler(i, 0);
                if (compiled.field_sizes && (*compiled.field_sizes)[i] >= 0)
                    glUniform3i((*compiled.field_sizes)[i],
                        static_cast<GLint>(sampled->desc.domain.x),
                        static_cast<GLint>(sampled->desc.domain.y),
                        static_cast<GLint>(sampled->desc.domain.z));
                continue;
            }
        }
        if (!repeated && !skip_empty_setup) {
            for (unsigned i = 0; i < compiled.block_count; ++i) {
                const auto &block = compiled.blocks[i];
                glBindBufferRange(GL_UNIFORM_BUFFER, i, gpu.buffer(block.buffer), 0, block.bytes);
            }
            // A later TF destination may have been bound to a trailing slot by
            // an earlier pass. No stale UBO binding may outlive that pass.
            for (unsigned i = compiled.block_count; i < active_blocks; ++i) {
                glBindBufferBase(GL_UNIFORM_BUFFER, i, 0);
            }
            active_blocks = compiled.block_count;
            frame_uniforms(compiled,
                time,
                source,
                raster,
                final ? target.domain : FULL_DOMAIN,
                iteration,
                pass.iterations,
                target.blur_mask,
                target.window_rounding,
                target.window_rounding_power);
        } else if (!skip_empty_setup && compiled.uniforms[Iteration] >= 0) {
            glUniform1i(compiled.uniforms[Iteration], static_cast<GLint>(iteration));
        }
        if (!repeated && !skip_empty_setup && compiled.interactions >= 0) {
            const auto vectors = std::min(compiled.interaction_vectors,
                static_cast<GLint>(source.environment.interactions.size() * 4));
            static_assert(sizeof(Interaction) == sizeof(float) * 16);
            // Linked programs are shared across instances. Overwrite the whole reflected
            // array so inactive slots cannot expose an earlier output's interactions.
            std::array<float, MAX_INTERACTIONS * 16> packed{};
            if (vectors > 0) {
                std::memcpy(packed.data(),
                    source.environment.interactions.data(),
                    static_cast<std::size_t>(vectors) * 4 * sizeof(float));
            }
            glUniform4fv(compiled.interactions, compiled.interaction_vectors, packed.data());
            stats.upload_bytes +=
                static_cast<std::size_t>(compiled.interaction_vectors) * 4 * sizeof(float);
        }
        if (final && !skip_empty_setup) {
            if (compiled.uniforms[PhysicalOrigin] >= 0)
                glUniform2fv(
                    compiled.uniforms[PhysicalOrigin], 1, target.physical_placement->origin.data());
            if (compiled.uniforms[PhysicalSource] >= 0)
                glUniform4fv(
                    compiled.uniforms[PhysicalSource], 1, target.physical_placement->source.data());
        }
        if (continuation_state && mesh && draw_count && draw_instances) {
            const auto vertices = mesh_vertex_requirement(*mesh, draw_first, draw_count);
            for (const auto &attribute : mesh->attributes) {
                if (attribute.divisor) {
                    const auto &prefix =
                        continuation_state->instance_prefixes[attribute.buffer.index];
                    if (prefix && (std::uint64_t{draw_instances} + attribute.divisor - 1) /
                                          attribute.divisor >
                                      *prefix)
                        return fail(
                            error, "continuation draw exceeds the uploaded instance prefix");
                } else if (attribute.buffer.kind == ResourceKind::Buffer) {
                    const auto &prefix =
                        continuation_state->vertex_prefixes[attribute.buffer.index];
                    if (prefix && vertex_attribute_bytes(attribute, vertices) > *prefix)
                        return fail(error, "continuation draw exceeds the uploaded vertex prefix");
                }
            }
        }
        std::uint64_t submitted_draws = 0;
        if (pass.transform_feedback) {
            const auto &feedback_mesh = *mesh;
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glEnable(GL_RASTERIZER_DISCARD);
            glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, gpu.feedback);
            glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, gpu.buffer(pass.feedback));
            glBeginTransformFeedback(draw_primitive(feedback_mesh.primitive));
            submit_mesh(mesh, draw_count, draw_instances, instanced);
            submitted_draws = 1;
            glEndTransformFeedback();
            // End does not detach the destination. Subsequent VAO and UBO
            // consumers must see sequential, not simultaneous, bindings.
            glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
            glDisable(GL_RASTERIZER_DISCARD);
        } else if (has_draw) {
            if (final && target.composite) {
                if (!gl_ok(error, "preparing direct shader submission")) return false;
                for (const auto &clip : target.clips) {
                    owner->color.scissor_box(clip.x, clip.y, clip.width, clip.height);
                    if (target.submitted) *target.submitted = true;
                    submit_mesh(mesh, draw_count, draw_instances, instanced);
                    ++submitted_draws;
                    if (!gl_ok(error, "executing direct shader submission")) return false;
                }
            } else {
                const auto attachments = static_cast<unsigned>(pass.outputs.size());
                const bool private_blend = pass.blend >= BlendMode::Additive;
                const bool maximum = pass.blend == BlendMode::Maximum;
                if (maximum)
                    owner->color.blend_equations(attachments, GL_MAX);
                else if (private_blend)
                    owner->color.blend_factors(attachments, pass.blend);
                if (pass.workspace_items == WorkspaceItems::None) {
                    submit_mesh(mesh, draw_count, draw_instances, instanced, draw_first);
                    submitted_draws = 1;
                } else {
                    const auto &scene = *source.workspace_scene;
                    const auto items = pass.workspace_items == WorkspaceItems::Previews
                                           ? scene.previews
                                           : scene.foreground;
                    for (const auto &item : items) {
                        const auto &u = compiled.uniforms;
                        if (u[ItemTransform] >= 0)
                            glUniformMatrix4fv(
                                u[ItemTransform], 1, GL_FALSE, item.transform.data());
                        if (u[ItemGeometry] >= 0)
                            glUniform4fv(u[ItemGeometry], 1, item.geometry.data());
                        if (u[ItemMaterial] >= 0)
                            glUniform4fv(u[ItemMaterial], 1, item.material.data());
                        if (u[ItemTint] >= 0) glUniform4fv(u[ItemTint], 1, item.tint.data());
                        for (unsigned unit = 0; unit < compiled.sampler_count; ++unit) {
                            const auto ref = compiled.samplers[unit];
                            if (ref.kind != ResourceKind::WorkspaceItem) continue;
                            const GLuint name = item.textures[ref.index];
                            glActiveTexture(GL_TEXTURE0 + unit);
                            glBindTexture(GL_TEXTURE_2D, name);
                            bind_sampler(unit,
                                item.mipmapped && name ? owner->workspace_mip_sampler
                                                       : owner->source_sampler);
                        }
                        submit_mesh(mesh, draw_count, draw_instances, instanced);
                        ++submitted_draws;
                    }
                }
                if (maximum)
                    owner->color.blend_equations(attachments, GL_FUNC_ADD);
                else if (private_blend)
                    owner->color.blend_factors(attachments, BlendMode::Premultiplied);
                // Item passes may legitimately submit zero draws.
            }
        }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        if (live_composite) {
            HYPRIMATE_SMOKE_LIVE_COMPOSITE_FINISH(
                live_start, live_cpu_start, static_cast<unsigned long long>(submitted_draws));
        }
#endif
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        composite_timer.finish();
#endif
        if (!gl_ok(error, "executing native shader pass")) {
            return false;
        }
        if (pass.transform_feedback && pass.feedback.side == Side::Write) {
            gpu.buffers[pass.feedback.index].read ^= 1U;
        }
        for (const Ref output : pass.outputs) {
            if (output.side == Side::Write) {
                gpu.textures[output.index].read ^= 1U;
            }
        }
        stats.draws += submitted_draws;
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
        return true;
    }
    bool Instance::Impl::cpu_phase_pass(
        std::size_t index, Phase phase, const Timing &frame, std::string &error) {
        const auto &pass = owner->package.passes[index];
        for (unsigned iteration = 0; iteration < pass.iterations; ++iteration) {
            if (!guest.run_cpu(*owner,
                    gpu,
                    continuation,
                    continuation_state.get(),
                    stats.upload_bytes,
                    index,
                    iteration,
                    frame,
                    error)) {
                transaction.faulted = true;
                return false;
            }
            if (phase == Phase::Initialize)
                ++stats.initialize_passes;
            else
                ++stats.update_passes;
        }
        return true;
    }

    std::optional<std::pair<std::size_t, std::size_t>> Instance::Impl::phase_range(
        Phase phase) const {
        const auto &package = owner->package;
        std::size_t begin = continuation ? package.continuations[*continuation].begin : 0U;
        std::size_t end = continuation                    ? package.continuations[*continuation].end
                          : package.continuations.empty() ? package.passes.size()
                                                          : package.continuations.front().begin;
        if (continuation && phase == Phase::Render) {
            return std::nullopt;
        }
        return std::pair{begin, end};
    }

    bool Instance::Impl::phase(Phase phase,
        const Timing &frame,
        const Source &source,
        const Target &target,
        DrawState *guard,
        unsigned &active_blocks,
        bool &clear_final,
        std::string &error,
        std::size_t start_index,
        std::optional<std::pair<std::size_t, std::size_t>> render_range) {
        const auto &passes = owner->package.passes;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        const bool profile_render = diagnostics::smoke_raster::raster_pass_profile_enabled();
#endif
        std::optional<std::pair<std::size_t, std::size_t>> range;
        if (render_range) {
            range = render_range;
        } else {
            range = phase_range(phase);
        }
        if (!range) return fail(error, "undeclared continuation placement");
        const auto [begin, end_index] = *range;
        for (std::size_t i = std::max<std::size_t>(start_index, begin); i < end_index;) {
            if (passes[i].phase != phase) {
                ++i;
                continue;
            }
            if (!passes[i].cpu.empty()) {
                if (capture_lane_role) {
                    ++i;
                    continue;
                }
                if (guard) guard->invalidate_samplers();
                if (!cpu_phase_pass(i, phase, frame, error)) return false;
                ++i;
                continue;
            }
            if (!passes[i].kernel.empty()) {
                if (guard) guard->invalidate_samplers();
                std::size_t end = i + 1;
                while (end < end_index && passes[end].phase == phase && !passes[end].kernel.empty())
                    ++end;
                compute::Batch batch;
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
                if (!benchmark_cpu)
#endif
                {
                    if (!gl_ok(error, "preparing shader compute batch")) {
                        transaction.faulted = phase != Phase::Render;
                        return false;
                    }
                    const auto offset = owner->passes[i].kernel->batch_offset;
                    auto begun = owner->compute_device->begin(
                        std::span(owner->compute_kernels).subspan(offset, end - i));
                    if (!begun) {
                        transaction.faulted = true;
                        return fail(error, begun.error());
                    }
                    batch = std::move(*begun);
                    if (!gl_ok(error, "entering shader compute batch")) {
                        batch = {};
                        discard_errors();
                        transaction.faulted = phase != Phase::Render;
                        return false;
                    }
                }
                for (std::size_t pass_index = i; pass_index < end; ++pass_index) {
                    for (unsigned iteration = 0; iteration < passes[pass_index].iterations;
                        ++iteration) {
                        if (!dispatch_compute(pass_index, iteration, frame, batch, error)) {
                            batch = {};
                            discard_errors();
                            transaction.faulted = phase != Phase::Render;
                            return false;
                        }
                        switch (phase) {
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
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
                if (!benchmark_cpu)
#endif
                {
                    batch = {};
                    if (!gl_ok(error, "restoring caller state after shader compute batch")) {
                        transaction.faulted = phase != Phase::Render;
                        return false;
                    }
                }
                i = end;
                continue;
            }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            const bool timed_solver = diagnostics.active && phase == Phase::Update;
            const bool timed_raster = profile_render && phase == Phase::Render;
            const auto solver_timer =
                diagnostics.begin_pass(timed_solver || timed_raster, stats.draws);
#endif
            for (unsigned iteration = 0; iteration < passes[i].iterations; ++iteration) {
                if (!draw(i,
                        iteration,
                        frame,
                        source,
                        target,
                        guard,
                        active_blocks,
                        clear_final,
                        error)) {
                    transaction.faulted = phase != Phase::Render;
                    return false;
                }
            }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            diagnostics.finish_pass(solver_timer, timed_raster, passes[i].name, stats.draws);
#endif
            ++i;
        }
        return true;
    }
    Instance::Instance() = default;
    Instance::~Instance() = default;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    void Instance::diagnostic_timing(bool enabled) noexcept {
        if (m_impl) m_impl->diagnostics.enabled = enabled;
    }
    DiagnosticTiming Instance::diagnostic_timing() const noexcept {
        return m_impl ? m_impl->diagnostics.result : DiagnosticTiming{};
    }
    DiagnosticTiming Instance::diagnostic_replay_timing() const noexcept {
        return m_impl ? m_impl->diagnostics.replay_result : DiagnosticTiming{};
    }
    bool Instance::diagnostic_committed_values(Values &out) const {
        if (!m_impl || m_impl->transaction.faulted || !m_impl->guest.window() ||
            !m_impl->guest.window()->has_commit)
            return false;
        out = m_impl->guest.window()->committed_values;
        return true;
    }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    bool Instance::diagnostic_replay(const Program &alternative,
        const Source &source,
        const Target &target,
        std::uint64_t tick,
        bool measure_timings,
        std::string &error) {
        error.clear();
        if (!m_impl || !alternative.m_impl || !m_impl->owner->armed || !alternative.m_impl->armed ||
            m_impl->transaction.faulted || m_impl->diagnostics.alternative)
            return fail(error, "unavailable diagnostic shader generation");
        auto &instance = *m_impl;
        const auto &original = *instance.owner;
        const auto &other = *alternative.m_impl;
        const auto &a = original.package;
        const auto &b = other.package;
        if (!a.window_lifecycle || a.window_lifecycle->worker_version || a.version != b.version ||
            a.wasm != b.wasm || a.events != b.events || a.bounds != b.bounds ||
            a.blur_mask != b.blur_mask || a.environment != b.environment ||
            a.parameters != b.parameters || a.textures != b.textures || a.fields != b.fields ||
            a.buffers != b.buffers || a.meshes != b.meshes ||
            a.workspace_capture != b.workspace_capture ||
            a.window_lifecycle != b.window_lifecycle || a.continuations != b.continuations ||
            a.passes.size() != b.passes.size() || a.passes.empty() ||
            original.values != other.values || a.environment.used() || !a.fields.empty() ||
            !a.continuations.empty() || target.composite || target.blur_mask ||
            !target.clips.empty())
            return fail(error, "incompatible diagnostic package");
        const std::size_t last = a.passes.size() - 1;
        for (std::size_t i = 0; i < a.passes.size(); ++i) {
            if (i == last) {
                auto pass = b.passes[i];
                pass.fragment = a.passes[i].fragment;
                if (pass != a.passes[i])
                    return fail(error, "incompatible diagnostic composite pass");
            } else if (a.passes[i] != b.passes[i] || a.passes[i].phase == Phase::Render) {
                return fail(error, "incompatible diagnostic simulation pass");
            }
        }
        const auto &pass = a.passes[last];
        const auto &gpu = other.passes[last];
        if (pass.phase != Phase::Render || pass.mesh >= 0 || pass.iterations != 1 ||
            pass.transform_feedback || pass.depth_test != DepthTest::Disabled ||
            pass.workspace_items != WorkspaceItems::None || pass.outputs.size() != 1 ||
            pass.outputs[0].kind != ResourceKind::Output || !pass.blocks.empty() ||
            gpu.sampler_count > original.sampler_count || gpu.block_count > original.block_count ||
            (gpu.volume_units & ~original.volume_units) ||
            original.uses_frag_coord != other.uses_frag_coord ||
            original.uses_destination != other.uses_destination ||
            original.samples_borrowed_target != other.samples_borrowed_target ||
            original.requires_final_alpha != other.requires_final_alpha ||
            original.source_free != other.source_free || original.final_depth != other.final_depth)
            return fail(error, "unsupported diagnostic composite layout");
        const auto saved_stats = instance.stats;
        bool result;
        {
            gles_detail::SmokeDiagnosticSession::ReplayGuard replay_guard{
                instance.diagnostics, &gpu, measure_timings};
            result = render_window(source, target, WindowDrawMode::Replay, tick, error);
        }
        instance.stats = saved_stats;
        return result;
    }
#endif
#endif
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
    bool Instance::diagnostic_solver_reset(
        const Instance &canonical, std::uint64_t tick, std::string &error) {
        error.clear();
        if (m_impl && m_impl != canonical.m_impl) {
            m_impl->solver_scratch = true;
            m_impl->solver_ready = false;
            m_impl->solver_sample = {};
        }
        if (!m_impl || !canonical.m_impl || m_impl == canonical.m_impl || !m_impl->owner->armed ||
            !canonical.m_impl->owner->armed || canonical.m_impl->transaction.faulted ||
            !m_impl->guest.state || !canonical.m_impl->guest.state || !m_impl->guest.window() ||
            !canonical.m_impl->guest.window() || m_impl->capture_parent ||
            m_impl->capture_lane_role || m_impl->capture_lane || canonical.m_impl->capture_parent ||
            canonical.m_impl->capture_lane_role || canonical.m_impl->capture_lane ||
            m_impl->continuation || canonical.m_impl->continuation)
            return fail(error, "unavailable diagnostic solver instances");
        auto &dst = *m_impl;
        const auto &src = *canonical.m_impl;
        const auto &a = dst.owner->package;
        const auto &b = src.owner->package;
        const auto &w = *src.guest.window();
        if (!a.window_lifecycle || a.window_lifecycle->worker_version || a.version != b.version ||
            a.wasm != b.wasm || a.events != b.events || a.bounds != b.bounds ||
            a.blur_mask != b.blur_mask || a.environment != b.environment ||
            a.parameters != b.parameters || a.textures != b.textures || a.fields != b.fields ||
            a.buffers != b.buffers || a.meshes != b.meshes ||
            a.workspace_capture != b.workspace_capture ||
            a.window_lifecycle != b.window_lifecycle || a.continuations != b.continuations ||
            a.environment.used() || !a.fields.empty() || !a.buffers.empty() || !a.meshes.empty() ||
            !a.continuations.empty() || dst.gpu.capture != src.gpu.capture || !w.has_commit ||
            !w.has_stage || !tick || w.staged.tick != tick || w.worker ||
            dst.guest.window()->worker || src.is_retired_window() || dst.is_retired_window())
            return fail(error, "incompatible diagnostic solver contract");
        const auto begin = a.window_lifecycle->raster_begin();
        if (a.passes.size() <= begin || b.passes.size() <= begin ||
            !std::equal(a.passes.begin(), a.passes.begin() + begin, b.passes.begin()))
            return fail(error, "incompatible diagnostic CPU declarations");
        const auto supported = [begin](const Package &p) {
            for (std::size_t i = begin; i < p.passes.size(); ++i) {
                const auto &pass = p.passes[i];
                if (!pass.cpu.empty() || !pass.kernel.empty() || pass.compute ||
                    pass.transform_feedback || pass.mesh >= 0 || !pass.blocks.empty() ||
                    pass.depth_test != DepthTest::Disabled ||
                    pass.workspace_items != WorkspaceItems::None)
                    return false;
                for (const auto &input : pass.inputs)
                    if (input.resource.kind != ResourceKind::Texture &&
                        input.resource.kind != ResourceKind::Source)
                        return false;
                for (const auto output : pass.outputs)
                    if (output.kind != ResourceKind::Texture && output.kind != ResourceKind::Output)
                        return false;
            }
            return true;
        };
        const auto &gpu = a.window_lifecycle->gpu_update;
        if (!supported(a) || !supported(b) ||
            (gpu && gpu->run_parameter && !w.staged_values[*gpu->run_parameter].integer))
            return fail(error, "unsupported or disabled diagnostic raster update");
        if (!gl_ok(error, "entering diagnostic solver reset")) return false;
        if (dst.gpu.first_owner.textures) {
            Extent extent{};
            for (std::size_t i = 0; i < a.textures.size(); ++i)
                if (dst.gpu.first_owner.textures & (std::uint32_t{1} << i)) {
                    if (!extent.width)
                        extent = src.gpu.textures[i].size;
                    else if (extent != src.gpu.textures[i].size)
                        return fail(error, "incompatible first-owner diagnostic extents");
                }
            if (!dst.allocate_first_owner(extent, error)) return false;
        }
        if (!dst.gpu.diagnostic_copy_textures(*dst.owner, src.gpu, error) ||
            !gl_ok(error, "restoring diagnostic solver reset state"))
            return false;
        auto &dw = *dst.guest.window();
        dw.staged = w.staged;
        dw.staged_values = w.staged_values;
        dw.staged_capture_pixels = w.staged_capture_pixels;
        dw.has_stage = true;
        dst.solver_sample = {};
        dst.solver_sample.tick = tick;
        for (std::size_t i = 0; i < a.textures.size(); ++i)
            if (a.textures[i].image.empty()) {
                dst.solver_sample.grid_width = dst.gpu.textures[i].size.width;
                dst.solver_sample.grid_height = dst.gpu.textures[i].size.height;
                break;
            }
        dst.solver_canonical = canonical.m_impl;
        dst.transaction.faulted = false;
        dst.solver_ready = true;
        return true;
    }
    bool Instance::diagnostic_solver_sample(const Source &source,
        const Target &target,
        DiagnosticSolverSample &sample,
        std::string &error,
        bool measure_timings) {
        error.clear();
        if (!m_impl || !m_impl->solver_ready)
            return fail(error, "diagnostic solver requires reset");
        auto &self = *m_impl;
        self.solver_ready = false;
        const auto canonical = self.solver_canonical.lock();
        if (!canonical || canonical->transaction.faulted ||
            diagnostics::smoke_raster::raster_pass_profile_requested() ||
            canonical->owns_texture(source.texture) || canonical->owns_texture(target.texture) ||
            source.destination_texture || source.lower_scene || source.environment.original ||
            source.environment.processed || source.environment.state ||
            source.environment.disturbances || !source.environment.interactions.empty() ||
            !source.workspace_views.empty() || source.workspace_scene || source.snapshot_sampling ||
            target.composite || target.blur_mask || !target.clips.empty()) {
            self.solver_sample = {};
            return fail(error, "unsupported or aliased diagnostic solver input");
        }
        if (!canonical->guest.window() || !canonical->guest.window()->has_stage ||
            canonical->guest.window()->staged.tick != self.solver_sample.tick) {
            self.solver_sample = {};
            return fail(error, "diagnostic canonical stage changed");
        }
        if (target.framebuffer && glIsFramebuffer(target.framebuffer)) {
            const GLint previous = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
            bool aliased = false;
            const auto check_attachment = [&](GLenum point) {
                if (attachment(point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) != GL_TEXTURE)
                    return false;
                const auto name =
                    static_cast<GLuint>(attachment(point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME));
                return name && (canonical->owns_texture(name) || self.owns_texture(name));
            };
            for (GLint i = 0; i < self.owner->limits.color_attachments; ++i)
                aliased |= check_attachment(GL_COLOR_ATTACHMENT0 + i);
            aliased |=
                check_attachment(GL_DEPTH_ATTACHMENT) || check_attachment(GL_STENCIL_ATTACHMENT);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previous);
            if (!gl_ok(error, "validating diagnostic target attachments") || aliased) {
                self.solver_sample = {};
                if (error.empty()) error = "aliased diagnostic target attachment";
                return false;
            }
        }
        self.solver_measure = measure_timings;
        self.solver_sample.timing_measured = measure_timings;
        self.solver_running = true;
        const bool result = render_impl(
            source, target, gles_detail::DiagnosticSolverRequest{self.solver_sample.tick}, error);
        self.solver_running = false;
        if (!result) {
            self.solver_sample = {};
            return false;
        }
        sample = self.solver_sample;
        return true;
    }
    bool Instance::diagnostic_solver_read_texture(
        std::string_view name, DiagnosticTextureImage &image, std::string &error) const {
        error.clear();
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            (m_impl->solver_scratch && !m_impl->solver_ready && !m_impl->solver_sample.tick))
            return fail(error, "unavailable diagnostic texture");
        const auto &textures = m_impl->owner->package.textures;
        const auto found =
            std::ranges::find_if(textures, [&](const Texture &t) { return t.name == name; });
        if (found == textures.end()) return fail(error, "unknown diagnostic texture");
        if (!gl_ok(error, "entering diagnostic texture read")) return false;
        return m_impl->gpu.diagnostic_read_texture(
                   *m_impl->owner, static_cast<unsigned>(found - textures.begin()), image, error) &&
               gl_ok(error, "restoring diagnostic texture read state");
    }
#endif

    bool Instance::initialize(Program &program,
        unsigned width,
        unsigned height,
        std::string &error,
        std::size_t ancillary_bytes) {
        return initialize_profile(program, width, height, error, ancillary_bytes, std::nullopt);
    }
    bool Instance::initialize_continuation(Program &program,
        unsigned declaration,
        unsigned width,
        unsigned height,
        std::string &error,
        std::size_t ancillary_bytes) {
        if (m_impl) return fail(error, "continuation initialization requires a fresh instance");
        return initialize_profile(program, width, height, error, ancillary_bytes, declaration);
    }
    bool Instance::initialize_profile(Program &program,
        unsigned width,
        unsigned height,
        std::string &error,
        std::size_t ancillary_bytes,
        std::optional<unsigned> continuation) {
        error.clear();
        if (m_impl && m_impl->is_retired_window())
            return fail(error, "retired window instance cannot be reinitialized");
        if (!program.m_impl || !program.m_impl->armed) {
            return fail(error, "no prepared GLES shader program");
        }
        const auto &prepared = *program.m_impl;
        if (prepared.gles2_raster) {
            if (continuation)
                return fail(error, "GLES 2.0 does not support continuation instances");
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
            const auto budget =
                MAX_INSTANCE_BYTES - prepared.immutable_asset_bytes - ancillary_bytes;
            const bool needs_targets =
                prepared.package.passes.size() > 1 ||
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
        if (continuation && *continuation >= prepared.package.continuations.size())
            return fail(error, "unknown continuation declaration");
        const bool has_depth = std::ranges::any_of(prepared.package.passes,
            [](const Pass &pass) { return pass.depth_test != DepthTest::Disabled; });
        if ((prepared.compute_device || has_depth || prepared.has_custom_blend) &&
            !window_rectangles_allow_compute(prepared.limits)) {
            if (prepared.has_custom_blend)
                return fail(error,
                    "custom blend package cannot run with active EXT_window_rectangles state");
            return fail(error,
                prepared.compute_device
                    ? "compute package cannot run with active EXT_window_rectangles state"
                    : "depth package cannot run with active EXT_window_rectangles state");
        }
        if (has_depth && !validate_depth_state(prepared.limits, error)) return false;
        auto asset_budget_bytes = prepared.immutable_asset_bytes;
        if (continuation) asset_budget_bytes += sizeof(Impl::ContinuationState);
        if (prepared.cpu_module) {
            asset_budget_bytes += prepared.package.window_lifecycle &&
                                          prepared.package.window_lifecycle->capture_projection
                                      ? *prepared.cpu_module->declared_max_memory_bytes()
                                      : wasm::MemoryBytes;
            if (!continuation && prepared.package.window_lifecycle &&
                prepared.package.window_lifecycle->worker_version)
                asset_budget_bytes +=
                    window_worker_staging_bytes() + wasm::WindowWorkerFiberStackBytes;
            if (!continuation && prepared.package.window_lifecycle &&
                prepared.package.window_lifecycle->worker_version &&
                !prepared.package.continuations.empty()) {
                asset_budget_bytes += wasm::WindowWorkerContinuationMetadataBytes;
                for (const auto &declaration : prepared.package.continuations)
                    asset_budget_bytes += 4ULL * declaration.limits.packet_bytes;
            }
            if (!continuation && prepared.package.window_lifecycle &&
                prepared.package.window_lifecycle->handoff_bytes) {
                // Reserve incoming, scratch, legacy receipts and presentation checkpoints.
                const auto &profile = *prepared.package.window_lifecycle;
                asset_budget_bytes +=
                    (6 + profile.presentation_checkpoints.value_or(0)) * *profile.handoff_bytes;
            }
            // The shared portable field uploader may pad vec2/vec3 through a
            // reusable 1 MiB staging buffer. Reserve that capacity, not bytes/frame.
            if (prepared.compute_device) asset_budget_bytes += 1024 * 1024;
        }
        const Extent capture{width, height};
        if (m_impl && m_impl->owner == program.m_impl && m_impl->continuation == continuation &&
            m_impl->gpu.capture == capture && !m_impl->transaction.faulted) {
            if (!m_impl->budget_fits(m_impl->gpu.owned_budget_bytes(m_impl->stats.allocated_bytes),
                    asset_budget_bytes,
                    ancillary_bytes)) {
                return fail(error, "shader instance exceeds its 128 MiB storage budget");
            }
            m_impl->gpu.asset_budget_bytes = asset_budget_bytes;
            m_impl->gpu.ancillary_bytes = ancillary_bytes;
            return true;
        }
        if (m_impl && m_impl->owner == program.m_impl && m_impl->continuation == continuation &&
            prepared.package.window_lifecycle)
            return fail(error, "window lifecycle storage cannot be resized");
        if (m_impl && m_impl->owner == program.m_impl && m_impl->continuation == continuation &&
            !m_impl->transaction.faulted && capture.bounded() &&
            m_impl->owner->limits.viewport_fits(width, height)) {
            const auto &textures = m_impl->owner->package.textures;
            bool same_storage = true;
            for (std::size_t i = 0; i < textures.size(); ++i) {
                if (textures[i].image.empty() &&
                    texture_extent(textures[i].size, capture) != m_impl->gpu.textures[i].size) {
                    same_storage = false;
                    break;
                }
            }
            for (std::size_t i = 0; i < m_impl->gpu.fields.size(); ++i) {
                const auto &desc = m_impl->owner->package.fields[i];
                auto domain = desc.domain.value_or(compute::Domain{});
                if (desc.scale) {
                    const auto resolved =
                        texture_extent(Size{.scale = {*desc.scale, *desc.scale}}, capture);
                    domain = {resolved.width, resolved.height, 1};
                }
                same_storage &=
                    m_impl->gpu.fields[i].descriptor == compute::FieldDesc{desc.type, domain};
            }
            if (same_storage) {
                if (!m_impl->budget_fits(
                        m_impl->gpu.owned_budget_bytes(m_impl->stats.allocated_bytes),
                        asset_budget_bytes,
                        ancillary_bytes)) {
                    return fail(error, "shader instance exceeds its 128 MiB storage budget");
                }
                m_impl->gpu.capture = capture;
                m_impl->gpu.asset_budget_bytes = asset_budget_bytes;
                m_impl->gpu.ancillary_bytes = ancillary_bytes;
                return true;
            }
        }
        if (!gl_ok(error, "entering instance preparation")) {
            return false;
        }
        // Allocating GL resources also mutates bindings that the caller's active TF may need.
        if (integer(GL_TRANSFORM_FEEDBACK_ACTIVE) && !integer(GL_TRANSFORM_FEEDBACK_PAUSED)) {
            return fail(error, "caller transform feedback is active and unpaused");
        }
        auto instance = std::make_shared<Impl>();
        instance->owner = program.m_impl;
        instance->continuation = continuation;
        if (continuation)
            instance->continuation_state = std::make_unique<Impl::ContinuationState>();
        instance->gpu.ancillary_bytes = ancillary_bytes;
        instance->gpu.asset_budget_bytes = asset_budget_bytes;
        if (m_impl && (m_impl->capture_lane ||
                          (m_impl->owner->package.window_lifecycle &&
                              m_impl->owner->package.window_lifecycle->capture_projection) ||
                          (prepared.package.window_lifecycle &&
                              prepared.package.window_lifecycle->capture_projection)))
            instance->capture_parent = m_impl.get();
        if (!instance->budget_fits(0, asset_budget_bytes, ancillary_bytes))
            return fail(error, "shader instance exceeds its 128 MiB storage budget");
        instance->gpu.capture = capture;
        if (prepared.cpu_module && !instance->guest.initialize_cpu(prepared, continuation, error))
            return false;
        if (!instance->gpu.allocate(prepared, instance->storage_limit(), instance->stats, error)) {
            discard_errors();
            return false;
        }
        if (!gl_ok(error, "restoring caller state after instance preparation")) {
            return false;
        }
        instance->capture_parent = nullptr;
        // A changed resource set is a new, unprimed simulation transaction.
        // Carrying only matching field sides into it would run initialization
        // again on preserved data while the other resources start from scratch.
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        if (instance->owner->benchmark_workload) {
            instance->benchmark_cpu = std::make_unique<compute::fixture::NestedCpuAdapter>(
                *instance->owner->benchmark_workload,
                instance->gpu.fields.front().descriptor.domain);
        }
#endif
        m_impl = std::move(instance);
        return true;
    }

    bool Instance::fits_ancillary(std::uint64_t retained, std::uint64_t additional) const noexcept {
        if (retained > MAX_INSTANCE_BYTES || additional > MAX_INSTANCE_BYTES - retained)
            return false;
        return !m_impl ||
               m_impl->budget_fits(m_impl->gpu.owned_budget_bytes(m_impl->stats.allocated_bytes),
                   m_impl->gpu.asset_budget_bytes,
                   retained + additional);
    }
    bool Instance::fits_window_output(
        unsigned width, unsigned height, std::uint64_t ancillary) const noexcept {
        return m_impl && m_impl->fits_window_output(width, height, ancillary);
    }

    bool Instance::Impl::fits_window_output(
        unsigned width, unsigned height, std::uint64_t ancillary) const noexcept {
        if (!owner->package.window_lifecycle) return false;
        const auto &instance = *this;
        const Extent size{width, height};
        if (!size.bounded()) return false;
        auto owned = instance.gpu.owned_budget_bytes(instance.stats.allocated_bytes);
        if (instance.owner->final_depth) {
            owned -=
                Impl::GpuResourceStore::WindowOutputDepth::bytes(instance.gpu.window_depth.size);
            owned += Impl::GpuResourceStore::WindowOutputDepth::bytes(size);
        }
        return instance.budget_fits(instance.gpu.owned_budget_bytes(instance.stats.allocated_bytes),
                   instance.gpu.asset_budget_bytes,
                   ancillary) &&
               instance.budget_fits(owned, instance.gpu.asset_budget_bytes, ancillary);
    }

    void Instance::advance(const Frame &frame) noexcept {
        if (!m_impl || m_impl->owner->package.window_lifecycle ||
            (m_impl->transaction.have_tick &&
                frame.tick <= m_impl->transaction.pending_frame.frame.tick)) {
            return;
        }
        auto &instance = *m_impl;
        const auto delta =
            instance.transaction.pending ? instance.transaction.pending_frame.frame.delta : 0;
        if (frame.seed != instance.transaction.pending_frame.frame.seed) {
            instance.transaction.pending_frame.seed = seed_values(frame.seed);
        }
        instance.transaction.pending_frame.frame = frame;
        instance.transaction.pending_frame.frame.delta += delta;
        instance.transaction.have_tick = true;
        instance.transaction.pending = true;
    }

    GLuint Instance::exported_texture(Ref resource) const noexcept {
        if (!m_impl || !m_impl->transaction.primed || m_impl->transaction.faulted ||
            !m_impl->owner->armed)
            return 0;
        const auto &env = m_impl->owner->package.environment;
        return env.state == resource || env.emit == resource
                   ? m_impl->gpu.texture(resource, {}, m_impl->owner->assets)
                   : 0;
    }

    bool Instance::render(
        const Source &source, const Target &target, bool advance_simulation, std::string &error) {
        return render_impl(source, target, gles_detail::OrdinaryRequest{advance_simulation}, error);
    }

    bool Instance::render_source_free(
        const Target &target, bool advance_simulation, std::string &error) {
        if (m_impl && m_impl->continuation)
            return fail(error, "continuation replay requires committed host layers");
        return render_impl({}, target, gles_detail::SourceFreeRequest{advance_simulation}, error);
    }
    bool Instance::can_update_continuation_buffers() const noexcept {
        if (!m_impl || !m_impl->gpu.armed || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->continuation || !m_impl->continuation_state || !m_impl->transaction.primed ||
            !m_impl->guest.state || m_impl->continuation_state->candidate ||
            m_impl->continuation_state->updating)
            return false;
        const auto &package = m_impl->owner->package;
        const auto &decl = package.continuations[*m_impl->continuation];
        return m_impl->continuation_state->has_buffer_update(decl, package.passes);
    }

    bool Instance::update_continuation_buffers(const HyprimateContinuationScreenV1 &screen,
        const HyprimateContinuationOutputV1 &output,
        std::span<const ContinuationInput> inputs,
        HyprimateContinuationFrameResultV1 &result,
        std::span<HyprimateContinuationDrawV1> draws,
        std::string &error,
        std::span<const HyprimateContinuationNoticeV1> notices) {
        error.clear();
        if (!can_update_continuation_buffers())
            return fail(error, "continuation buffer update is not eligible");
        // Context identity is a host precondition; GL names cannot prove it.
        if (!gl_ok(error, "entering continuation buffer update")) return false;
        if (!glGetString(GL_VERSION))
            return fail(error, "continuation buffer update requires a current GLES context");
        const auto &self = *m_impl;
        const auto &package = self.owner->package;
        const auto &decl = package.continuations[*self.continuation];
        for (std::size_t i = decl.begin; i < decl.end; ++i) {
            const auto &pass = package.passes[i];
            if (pass.phase != Phase::Update) continue;
            for (const auto ref : pass.outputs)
                if (!glIsBuffer(self.gpu.buffer(ref)))
                    return fail(error, "continuation buffer storage is unavailable");
        }
        if (!gl_ok(error, "validating continuation buffer storage")) return false;
        return update_continuation_impl(
            screen, output, inputs, nullptr, result, draws, error, notices);
    }

    bool Instance::update_continuation(const HyprimateContinuationScreenV1 &screen,
        const HyprimateContinuationOutputV1 &output,
        std::span<const ContinuationInput> inputs,
        const Target &scratch,
        HyprimateContinuationFrameResultV1 &result,
        std::span<HyprimateContinuationDrawV1> draws,
        std::string &error,
        std::span<const HyprimateContinuationNoticeV1> notices) {
        return update_continuation_impl(
            screen, output, inputs, &scratch, result, draws, error, notices);
    }

    bool Instance::update_continuation_impl(const HyprimateContinuationScreenV1 &screen,
        const HyprimateContinuationOutputV1 &output,
        std::span<const ContinuationInput> inputs,
        const Target *scratch,
        HyprimateContinuationFrameResultV1 &result,
        std::span<HyprimateContinuationDrawV1> draws,
        std::string &error,
        std::span<const HyprimateContinuationNoticeV1> notices) {
        error.clear();
        if (!m_impl || !m_impl->continuation || !m_impl->continuation_state ||
            !m_impl->owner->armed || m_impl->transaction.faulted)
            return fail(error, "no usable continuation consumer");
        auto &self = *m_impl;
        auto &state = *self.continuation_state;
        const auto &decl = self.owner->package.continuations[*self.continuation];
        std::size_t records = 0;
        if (const char *rejected = state.preflight(decl,
                screen,
                output,
                inputs,
                notices,
                draws.size(),
                self.transaction.have_tick,
                self.transaction.have_tick ? self.transaction.pending_frame.frame.tick : 0,
                self.gpu.capture.width,
                self.gpu.capture.height,
                records))
            return fail(error, rejected);
        state.begin(screen, output, inputs, notices, records);
        const hyprimate::ScopeExit clear{[&] noexcept { state.end_borrow(); }};
        Frame frame{};
        frame.tick = screen.tick;
        frame.elapsed = static_cast<float>(screen.elapsed_s);
        frame.delta = static_cast<float>(screen.delta_s);
        frame.width = static_cast<float>(screen.width);
        frame.height = static_cast<float>(screen.height);
        self.transaction.pending_frame.frame = frame;
        self.transaction.have_tick = self.transaction.pending = true;
        bool updated = false;
        if (scratch) {
            updated = render_impl({}, *scratch, gles_detail::ContinuationUpdateRequest{}, error);
        } else {
            const auto fuel =
                self.owner->package.window_lifecycle->fuel_per_quantum.value_or(wasm::FuelPerTick);
            if (auto started = self.guest.state->instance.begin_tick(fuel); !started) {
                error = "WASM tick: " + started.error();
            } else {
                updated = true;
                const auto &passes = self.owner->package.passes;
                for (std::size_t i = decl.begin; i < decl.end; ++i) {
                    if (passes[i].phase == Phase::Update &&
                        !self.cpu_phase_pass(
                            i, Phase::Update, self.transaction.pending_frame, error)) {
                        updated = false;
                        break;
                    }
                }
                if (updated)
                    updated = gl_ok(error, "restoring caller state after continuation update");
                if (updated) {
                    self.transaction.committed_frame = self.transaction.pending_frame;
                    self.transaction.pending = false;
                    self.transaction.primed = true;
                }
            }
        }
        if (!updated || !state.result_written) {
            self.transaction.faulted = true;
            state.clear_prefixes();
            if (error.empty()) error = "continuation update omitted frame result";
            return false;
        }
        state.publish_candidate(result, draws);
        return true;
    }

    bool Instance::render_continuation(unsigned draw,
        const Target &target,
        const EnvironmentInputs *borrowed_environment,
        std::string &error) {
        error.clear();
        if (!m_impl || !m_impl->continuation_state || m_impl->transaction.faulted)
            return fail(error, "invalid continuation candidate draw");
        auto &state = *m_impl->continuation_state;
        const auto &decl = m_impl->owner->package.continuations[*m_impl->continuation];
        const auto &passes = m_impl->owner->package.passes;
        const auto preparation =
            state.prepare_draw(draw, decl, passes, borrowed_environment != nullptr);
        if (preparation.status == Impl::ContinuationState::DrawPreflight::InvalidDraw)
            return fail(error, "invalid continuation candidate draw");
        if (preparation.status == Impl::ContinuationState::DrawPreflight::UndeclaredPlacement) {
            state.clear_prefixes();
            m_impl->transaction.faulted = true;
            return fail(error, "undeclared placement");
        }
        if (preparation.status == Impl::ContinuationState::DrawPreflight::WallpaperNotDeclared)
            return fail(error, "continuation wallpaper input is not declared");
        Source source{};
        if (borrowed_environment) {
            const auto &env = *borrowed_environment;
            const auto finite = [](const auto &values) {
                return std::ranges::all_of(
                    values, [](float value) { return std::isfinite(value); });
            };
            if (!env.original || env.processed || env.state || env.disturbances ||
                !env.interactions.empty() || env.original == target.texture ||
                m_impl->owns_texture(env.original) || !glIsTexture(env.original) ||
                !finite(env.output_origin) ||
                !std::isfinite(env.output_origin[0] + env.output_size[0]) ||
                !std::isfinite(env.output_origin[1] + env.output_size[1]) ||
                !valid_source_uv(env.output_rect) || !valid_source_uv(env.original_uv))
                return fail(error, "invalid or aliased borrowed wallpaper input");
            source.environment = env;
        }
        gles_detail::ContinuationDrawRequest request{preparation.begin, preparation.end};
        if (!render_impl(source, target, request, error)) {
            m_impl->transaction.faulted = true;
            state.clear_prefixes();
            return false;
        }
        return state.account_draw(draw);
    }
    bool Instance::skip_continuation_draw(unsigned draw) noexcept {
        return m_impl && !m_impl->transaction.faulted && m_impl->continuation_state &&
               m_impl->continuation_state->account_draw(draw);
    }
    bool Instance::accept_continuation(std::uint64_t tick) noexcept {
        return m_impl && !m_impl->transaction.faulted && m_impl->continuation_state &&
               m_impl->continuation_state->accept(tick);
    }
    void Instance::reject_continuation() noexcept {
        if (m_impl && m_impl->continuation_state && m_impl->continuation_state->candidate) {
            m_impl->continuation_state->reject();
            m_impl->transaction.faulted = true;
        }
    }

    const WindowPose *Instance::retired_window_pose(std::uint64_t serial) const noexcept {
        if (m_impl && m_impl->gpu.armed && m_impl->owner->armed && !m_impl->transaction.faulted &&
            m_impl->retired_window && serial && m_impl->retired_window->serial == serial)
            return &m_impl->retired_window->pose;
        return nullptr;
    }

    const WindowPose *Instance::window_pose(WindowPoseSelection selection) const noexcept {
        if (!m_impl || !m_impl->owner->armed || m_impl->transaction.faulted ||
            !m_impl->guest.window())
            return nullptr;
        const auto &w = *m_impl->guest.window();
        if (const auto &worker = w.worker;
            worker && (worker->completed || !worker->lease.live() || worker->lease.failed()))
            return nullptr;
        if (selection == WindowPoseSelection::Staged) return w.has_stage ? &w.staged : nullptr;
        if (selection == WindowPoseSelection::Committed)
            return w.has_commit ? &w.committed : nullptr;
        return nullptr;
    }

    std::uint64_t Instance::window_worker_serial(bool staged) const noexcept {
        if (m_impl && m_impl->guest.window() && m_impl->guest.window()->worker) {
            const auto &worker = *m_impl->guest.window()->worker;
            return staged && worker.pin ? worker.pin.serial() : worker.committed_serial;
        }
        return 0;
    }
    bool Instance::set_window_handoff(
        std::span<const std::byte> bytes, std::uint64_t producer_serial) {
        if (!m_impl || !m_impl->guest.window() || m_impl->transaction.faulted ||
            !m_impl->owner->package.window_lifecycle->handoff_bytes ||
            m_impl->owner->package.window_lifecycle->worker_version != 3 ||
            !(m_impl->owner->package.supports(Event::Close) ||
                m_impl->owner->package.supports(Event::Move) ||
                m_impl->owner->package.supports(Event::Resize)) ||
            m_impl->guest.window()->accepted_tick ||
            bytes.size() != *m_impl->owner->package.window_lifecycle->handoff_bytes ||
            !producer_serial)
            return false;
        auto &incoming = m_impl->guest.window()->incoming_handoff;
        if (!incoming.bytes.empty()) return false;
        incoming.bytes.assign(bytes.begin(), bytes.end());
        incoming.serial = producer_serial;
        return true;
    }

    WindowHandoff Instance::take_window_handoff() noexcept {
        if (m_impl && !m_impl->transaction.faulted && m_impl->guest.window()) {
            auto &w = *m_impl->guest.window();
            if (w.worker && (!w.worker->lease.live() || w.worker->lease.failed())) {
                w.scene_handoff = {};
                return {};
            }
            if (w.worker && m_impl->owner->package.window_lifecycle &&
                m_impl->owner->package.window_lifecycle->presentation_checkpoints) {
                const auto *selected = w.worker->presentation.select_continuation();
                if (!selected || selected->handoff.empty()) return {};
                try {
                    return {.bytes = selected->handoff, .serial = selected->serial};
                } catch (...) {
                    return {};
                }
            }
            if (w.worker) return std::exchange(w.scene_handoff, {});
            if (!w.has_commit) {
                w.committed_handoff = {};
                return {};
            }
            return std::exchange(w.committed_handoff, {});
        }
        return {};
    }

    bool Instance::render_window(const Source &source,
        const Target &target,
        WindowDrawMode mode,
        std::uint64_t expected_tick,
        std::string &error) {
        auto execution = gles_detail::RenderExecutionContext::normal();
        return render_window_with_context(
            source, target, gles_detail::LifecycleRequest{mode, expected_tick, execution}, error);
    }
    bool Instance::render_window_with_context(const Source &source,
        const Target &target,
        const gles_detail::LifecycleRequest &request,
        std::string &error) {
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        if (m_impl && request.mode == WindowDrawMode::Owner && !m_impl->diagnostics.enabled &&
            !m_impl->capture_lane_role && m_impl->guest.window() &&
            m_impl->guest.window()->observation.event == HYPRIMATE_CLOSE &&
            m_impl->smoke_live.frames < 4 && smoke_live_timing_enabled()) {
            auto &instance = *m_impl;
            auto &live = instance.smoke_live;
            ++live.frames;
            live.active = true;
            HYPRIMATE_SMOKE_LIVE_FRAME(live.frames,
                static_cast<unsigned long long>(live.tick),
                live.observe_wall,
                live.observe_cpu,
                live.project_wall,
                live.project_cpu);
            const bool result = render_impl(source, target, request, error);
            live.active = false;
            for (unsigned i = 0; i < instance.owner->package.textures.size(); ++i) {
                if (!(live.first_owner_textures & (std::uint32_t{1} << i))) continue;
                const auto &desc = instance.owner->package.textures[i];
                HYPRIMATE_SMOKE_LIVE_FIRST_OWNER(i,
                    live.first_owner_extent.width,
                    live.first_owner_extent.height,
                    pixel_format(desc.format).internal,
                    desc.ping_pong);
            }
            HYPRIMATE_SMOKE_LIVE_FRAME_RESULT(result);
            return result;
        }
        if (m_impl && m_impl->diagnostics.enabled && request.mode == WindowDrawMode::Owner) {
            auto &instance = *m_impl;
            bool result;
            {
                gles_detail::SmokeDiagnosticSession::OwnerGuard owner_guard{instance.diagnostics};
                result = render_impl(source, target, request, error);
            }
            return result;
        }
#endif
        return render_impl(source, target, request, error);
    }

    bool Instance::render_capture(const Source &source, const Target &target, std::string &error) {
        error.clear();
        const auto parent = m_impl;
        if (!parent || !parent->capture_lane || !parent->capture_lane->guest.window() ||
            !parent->capture_lane->guest.window()->has_stage) {
            discard_capture();
            return fail(error, "no staged capture projection");
        }
        bool committed = false;
        const hyprimate::ScopeExit capture_guard{[&]() noexcept {
            if (!committed) parent->capture_lane.reset();
        }};
        auto &lane = *parent->capture_lane;
        if (!lane.gpu.capture_storage_allocated) {
            const auto &pixels = lane.guest.window()->staged_capture_pixels;
            const double width = std::ceil(pixels[0]), height = std::ceil(pixels[1]);
            if (!std::isfinite(width) || !std::isfinite(height) || width < 1 || height < 1 ||
                width > MAX_EXTENT || height > MAX_EXTENT) {
                return fail(error, "capture dimensions exceed the GLES/bounded extent");
            }
            lane.gpu.capture = {static_cast<unsigned>(width), static_cast<unsigned>(height)};
            if (!gl_ok(error, "entering capture instance preparation") ||
                (integer(GL_TRANSFORM_FEEDBACK_ACTIVE) && !integer(GL_TRANSFORM_FEEDBACK_PAUSED))) {
                if (error.empty()) error = "caller transform feedback is active and unpaused";
                return false;
            }
            if (!lane.gpu.allocate(*lane.owner, lane.storage_limit(), lane.stats, error) ||
                !gl_ok(error, "restoring caller state after capture preparation")) {
                discard_errors();
                return false;
            }
            lane.gpu.capture_storage_allocated = true;
        }
        const bool result =
            lane.execute_render(source, target, gles_detail::CaptureRequest{}, error);
        committed = result;
        return result;
    }

    bool Instance::render_retired_window(const Source &source,
        const Target &target,
        std::uint64_t serial,
        unsigned width,
        unsigned height,
        std::string &error) {
        if (!retired_window_pose(serial)) return fail(error, "invalid retired window serial");
        if (!width || !height) return fail(error, "invalid retired presentation extent");
        return render_impl(
            source, target, gles_detail::RetiredRequest{serial, width, height}, error);
    }

    void Instance::revoke_window_worker() noexcept {
        if (m_impl && m_impl->guest.window() && m_impl->guest.window()->worker) {
            m_impl->transaction.faulted = true;
            m_impl->guest.cancel_window_worker();
        }
    }
    void Instance::note_owner_frame(std::uint64_t monitor, std::uint64_t frame) noexcept {
        if (!m_impl || !m_impl->guest.window() || !m_impl->owner->package.window_lifecycle ||
            !m_impl->owner->package.window_lifecycle->presentation_checkpoints)
            return;
        auto *worker = m_impl->guest.window()->worker.get();
        if (!worker || !worker->lease.live() ||
            !worker->presentation.advance_owner_frame(monitor, frame))
            return;
        const auto *confirmed = worker->presentation.select_continuation();
        const auto floor = worker->presentation.retain_from_serial();
        worker->lease.set_presentation_serials(
            confirmed ? confirmed->serial : 0, 0, floor ? floor : worker->committed_serial);
    }
    bool Instance::note_owner_draw(
        std::uint64_t serial, std::uint64_t monitor, std::uint64_t frame) noexcept {
        if (!m_impl || !m_impl->guest.window() || !m_impl->owner->package.window_lifecycle)
            return false;
        auto &window = *m_impl->guest.window();
        const auto &profile = *m_impl->owner->package.window_lifecycle;
        if (!profile.presentation_checkpoints || !window.worker ||
            serial != window.worker->committed_serial || !window.worker->lease.live())
            return false;
        const bool motion = window.committed.frame.event == Event::Move ||
                            window.committed.frame.event == Event::Resize;
        if (profile.handoff_bytes && (motion || !window.committed_handoff.bytes.empty()) &&
            (window.committed_handoff.serial != serial ||
                window.committed_handoff.bytes.size() != *profile.handoff_bytes))
            return false;
        try {
            auto &worker = *window.worker;
            if (profile.continue_open_to_close &&
                (!worker.checkpoint.pin || worker.checkpoint.pin.serial() != serial) &&
                (!worker.candidate.pin || worker.candidate.pin.serial() != serial)) {
                auto pin = worker.lease.pin_serial(serial);
                if (!pin) return false;
                WorkerWindowState::DrawnRaster candidate;
                candidate.pin = std::move(pin);
                candidate.pose = window.committed;
                candidate.values = window.committed_values;
                for (std::size_t i = 0; i < m_impl->owner->package.meshes.size(); ++i)
                    candidate.index_counts[i] = m_impl->gpu.vaos[i].index_count;
                worker.candidate = std::move(candidate);
            }
            const bool noted = worker.presentation.note_owner_draw(serial,
                monitor,
                frame,
                window.committed_handoff.bytes,
                *profile.presentation_checkpoints);
            const auto *confirmed = worker.presentation.select_continuation();
            worker.lease.set_presentation_serials(
                confirmed ? confirmed->serial : 0, 0, worker.presentation.retain_from_serial());
            return noted;
        } catch (...) {
            return false;
        }
    }
    bool Instance::confirm_presented(std::uint64_t serial,
        std::uint64_t monitor,
        std::uint64_t frame,
        PresentationProvenance provenance) noexcept {
        if (!m_impl || !m_impl->guest.window() || !m_impl->owner->package.window_lifecycle ||
            !m_impl->owner->package.window_lifecycle->presentation_checkpoints)
            return false;
        auto &window = *m_impl->guest.window();
        auto *worker = window.worker.get();
        if (!worker || !worker->lease.live()) return false;
        const auto &profile = *m_impl->owner->package.window_lifecycle;
        if (profile.continue_open_to_close &&
            (!worker->candidate.pin || worker->candidate.pin.serial() != serial) &&
            (!worker->checkpoint.pin || worker->checkpoint.pin.serial() != serial))
            return false;
        if (!worker->presentation.confirm_presented(serial, monitor, frame, provenance))
            return false;
        const auto *selected = worker->presentation.select_continuation();
        if (profile.continue_open_to_close && selected && worker->candidate.pin &&
            worker->candidate.pin.serial() == selected->serial)
            worker->checkpoint = std::move(worker->candidate);
        worker->lease.set_presentation_serials(
            selected ? selected->serial : 0, 0, worker->presentation.retain_from_serial());
        return true;
    }
    void Instance::discard_pending_presentation(
        std::uint64_t serial, std::uint64_t monitor, std::uint64_t frame) noexcept {
        if (m_impl && m_impl->guest.window() && m_impl->guest.window()->worker)
            m_impl->guest.window()->worker->presentation.discard_pending(serial, monitor, frame);
    }
    std::uint64_t Instance::select_continuation() const noexcept {
        if (!m_impl || !m_impl->guest.window() || !m_impl->owner->package.window_lifecycle ||
            !m_impl->owner->package.window_lifecycle->presentation_checkpoints)
            return 0;
        const auto *worker = m_impl->guest.window()->worker.get();
        const auto *selected = worker ? worker->presentation.select_continuation() : nullptr;
        if (!selected) return 0;
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        if (diagnostics::worker_receipt::enabled())
            std::fprintf(stderr,
                "[hyprimate] window worker continuation provenance=%s serial=%llu monitor=%llu "
                "frame=%llu\n",
                selected->provenance == PresentationProvenance::Exact ? "exact" : "best-effort",
                static_cast<unsigned long long>(selected->serial),
                static_cast<unsigned long long>(selected->monitor),
                static_cast<unsigned long long>(selected->frame));
#endif
        return selected->serial;
    }
    std::uint64_t Instance::pending_drawn_serial() const noexcept {
        if (!m_impl || !m_impl->guest.window() || !m_impl->owner->package.window_lifecycle ||
            !m_impl->owner->package.window_lifecycle->presentation_checkpoints)
            return 0;
        const auto *worker = m_impl->guest.window()->worker.get();
        const auto *pending = worker ? worker->presentation.newest_pending() : nullptr;
        return pending ? pending->serial : 0;
    }

    bool Instance::accept_window_worker_raster(std::uint64_t serial) noexcept {
        if (!serial || !m_impl || m_impl->transaction.faulted || !m_impl->owner->armed ||
            !m_impl->guest.window())
            return false;
        auto &window = *m_impl->guest.window();
        auto *worker = window.worker.get();
        if (!worker || !window.has_commit || worker->completed || worker->closing_requested ||
            !worker->lease.live() || worker->lease.failed() || serial > worker->committed_serial ||
            serial <= worker->accepted_serial)
            return false;
        const auto matches = [&](const WindowHandoff &handoff) {
            return handoff.serial == serial && !handoff.bytes.empty();
        };
        const WindowHandoff *checkpoint =
            matches(window.committed_handoff) ? &window.committed_handoff : nullptr;
        for (const auto &receipt : window.handoff_receipts)
            if (!checkpoint && matches(receipt.handoff)) checkpoint = &receipt.handoff;
        const bool motion_checkpoint = window.committed.frame.event == Event::Move ||
                                       window.committed.frame.event == Event::Resize;
        if (motion_checkpoint && m_impl->owner->package.window_lifecycle->handoff_bytes &&
            !checkpoint)
            return false;
        WindowHandoff accepted;
        if (checkpoint) {
            try {
                accepted = *checkpoint;
            } catch (...) {
                return false;
            }
        }
        worker->lease.acknowledge_scene(serial);
        worker->accepted_serial = serial;
        if (checkpoint) window.scene_handoff = std::move(accepted);
        return true;
    }

    static void suspend_open_worker_for_close(WindowState &window) noexcept {
        auto &worker = *window.worker;
        worker.pending_authorization = false;
        worker.authorized_tick = 0;
        worker.pin = {};
        worker.closing_requested = true;
        worker.lease.suspend_for_close();
        window.has_stage = false;
    }

    bool Instance::suspend_window_worker_for_close() noexcept {
        if (!m_impl || m_impl->transaction.faulted || !m_impl->guest.window() ||
            !m_impl->owner->package.window_lifecycle->continue_open_to_close)
            return false;
        auto &w = *m_impl->guest.window();
        if (!w.worker || !w.worker->lease.live() || w.worker->lease.failed() ||
            !w.worker->committed_serial ||
            w.worker->accepted_serial != w.worker->committed_serial ||
            w.observation.event != HYPRIMATE_OPEN)
            return false;
        suspend_open_worker_for_close(w);
        return true;
    }

    bool Instance::suspend_window_worker_for_drawn_close(std::uint64_t serial) noexcept {
        if (!serial || !m_impl || !m_impl->gpu.armed || m_impl->transaction.faulted ||
            !m_impl->owner->armed || !m_impl->guest.window())
            return false;
        const auto &profile = m_impl->owner->package.window_lifecycle;
        if (!profile || !profile->continue_open_to_close) return false;
        auto &window = *m_impl->guest.window();
        auto *worker = window.worker.get();
        if (!worker || !window.has_commit || window.committed.frame.event != Event::Open ||
            window.observation.event != HYPRIMATE_OPEN || worker->completed ||
            worker->closing_requested || !worker->lease.live() || worker->lease.failed())
            return false;
        if (profile->presentation_checkpoints) {
            const auto *checkpoint = worker->presentation.select_continuation();
            if (!checkpoint || checkpoint->serial != serial) return false;
            if (!worker->checkpoint.pin || worker->checkpoint.pin.serial() != serial) return false;
            if (worker->committed_serial != serial) {
                window.committed = worker->checkpoint.pose;
                window.committed_values = std::move(worker->checkpoint.values);
                worker->committed_serial = serial;
                worker->restore_checkpoint = true;
            }
            worker->candidate = {};
            worker->accepted_serial = serial;
            worker->lease.set_presentation_serials(
                serial, serial, worker->presentation.retain_from_serial());
        } else if (worker->committed_serial != serial)
            return false;
        suspend_open_worker_for_close(window);
        return true;
    }

    std::shared_ptr<wasm::WindowWorkerPool> make_window_worker_pool() {
        return std::make_shared<wasm::WindowWorkerPool>();
    }

    bool Instance::Impl::advance_live_simulation(const Source &source,
        const Target &target,
        gles_detail::DrawState *guard,
        unsigned &active_blocks,
        bool &clear_final,
        const LiveSimulationAdvance &advance,
        std::string &error) {
        const bool live_cpu_update = advance.live_cpu_update;
        const bool advance_pending = advance.advance_pending;
        const bool pending_source_free = advance.pending_source_free;
        const bool source_free = advance.source_free;
        if (live_cpu_update) {
            const auto fuel =
                continuation
                    ? owner->package.window_lifecycle->fuel_per_quantum.value_or(wasm::FuelPerTick)
                    : wasm::FuelPerTick;
            if (auto started = guest.state->instance.begin_tick(fuel); !started) {
                transaction.faulted = true;
                return fail(error, "WASM tick: " + started.error());
            }
            if (guard) guard->invalidate_samplers();
        }
        if (!transaction.primed && !phase(Phase::Initialize,
                                       transaction.pending_frame,
                                       source,
                                       target,
                                       guard,
                                       active_blocks,
                                       clear_final,
                                       error)) {
            if (pending_source_free) transaction.faulted = true;
            return false;
        }
        if (transaction.pending && !phase(Phase::Update,
                                       transaction.pending_frame,
                                       source,
                                       target,
                                       guard,
                                       active_blocks,
                                       clear_final,
                                       error)) {
            if (pending_source_free) transaction.faulted = true;
            return false;
        }
        if (advance_pending) {
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
            if (benchmark_cpu) {
                const auto before = owner->compute_device->statistics().upload_bytes;
                auto published = benchmark_cpu->publish(*owner->compute_device);
                if (!published) {
                    transaction.faulted = true;
                    return fail(error, published.error());
                }
                if (guard) guard->invalidate_samplers();
                gpu.compute_stats.upload_bytes +=
                    owner->compute_device->statistics().upload_bytes - before;
            }
#endif
            if (!source_free) {
                transaction.committed_frame = transaction.pending_frame;
                transaction.pending = false;
                transaction.primed = true;
            }
        }
        return true;
    }

    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::OrdinaryRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }
    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::SourceFreeRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }
    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::ContinuationUpdateRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }
    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::ContinuationDrawRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }

    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::LifecycleRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }

    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::RetiredRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS

    bool Instance::render_impl(const Source &source,
        const Target &target,
        const gles_detail::DiagnosticSolverRequest &request,
        std::string &error) {
        if (!m_impl) {
            error.clear();
            return fail(error, "no usable shader instance");
        }
        return m_impl->execute_render(source, target, request, error);
    }
#endif

    bool Instance::Impl::validate_retired_raster(const gles_detail::RetiredRequest &route,
        const Source &source,
        const Target &target,
        std::string &error) const {
        const auto &saved = *retired_window;
        const auto &receipt = saved.pose;
        const Extent presentation{route.presentation_width, route.presentation_height};
        if (route.serial != saved.serial || !presentation.bounded() ||
            (!owner->package.window_lifecycle->normalized_worker() &&
                (receipt.frame.scale != 1.F ||
                    receipt.frame.width != static_cast<float>(presentation.width) ||
                    receipt.frame.height != static_cast<float>(presentation.height))) ||
            target.blur_mask || !target.private_output || !target.clear_before_render ||
            target.private_output->ancillary_bytes <
                std::uint64_t{target.private_output->width} * target.private_output->height * 4 ||
            std::uint64_t{target.origin_x < 0 ? 0U : static_cast<unsigned>(target.origin_x)} +
                    target.width >
                target.private_output->width ||
            std::uint64_t{target.origin_y < 0 ? 0U : static_cast<unsigned>(target.origin_y)} +
                    target.height >
                target.private_output->height ||
            !fits_window_output(target.private_output->width,
                target.private_output->height,
                target.private_output->ancillary_bytes) ||
            source.destination_texture || source.environment.original ||
            source.environment.processed || source.environment.state ||
            source.environment.disturbances || !source.environment.interactions.empty() ||
            !source.workspace_views.empty() || source.workspace_scene)
            return fail(error, "invalid retired window presentation or scratch lease");
        if (target.private_clip.has_value() !=
            ((receipt.pose.flags & HYPRIMATE_WINDOW_CLIP_PRESENT) != 0))
            return fail(error, "retired window target clip does not match its receipt");
        return true;
    }

    // Window submission owns its temporary depth lease and raster GL scopes.
    // The shared executor admits borrowed resources before handing off the draw.
    bool Instance::Impl::submit_window_raster(const Source &source,
        const Target &target,
        const WindowRoute &route,
        const WindowExecutionFacts &execution_facts,
        WindowState *window_state,
        const RasterScopeInput &raster,
        std::string &error) {
        auto &instance = *this;
        const auto &program = *owner;
        auto &execution = *execution_facts.execution;
        const auto *retired = execution_facts.retired;
        const auto mode = execution_facts.mode;
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
        const auto expected_tick = execution_facts.expected_tick;
#endif
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
        const bool solver_execution = execution_facts.diagnostic_solver;
#endif
        const bool promote = route.promote;
        const bool staged_pose = route.pose_source == WindowRoute::PoseSource::Staged;
        const bool step_window_update = route.step_window_update;
        const bool step_window_compute = step_window_update && !program.compute_kernels.empty();
        const bool capture_intent = execution.capture_lane();
        const bool output_depth = raster.output_depth;
        std::optional<Target> depth_target;
        std::optional<WindowDepthLease> window_depth_lease;
        std::optional<std::array<double, 2>> capture_pixels;
        bool worker_resize = false;
        if ((promote || capture_intent) && !program.package.window_lifecycle->worker_version) {
            capture_pixels = window_state->staged_capture_pixels;
        } else if (!retired && window_state && program.package.window_lifecycle &&
                   program.package.window_lifecycle->worker_version == 3 &&
                   !program.package.window_lifecycle->normalized_worker()) {
            const auto *selected =
                (staged_pose ? window_state->has_stage : window_state->has_commit) ? route.pose
                                                                                   : nullptr;
            if (selected && selected->frame.event == Event::Resize) {
                const double scale = window_state->observation.scale;
                capture_pixels = {selected->frame.window_capture[2] * scale,
                    selected->frame.window_capture[3] * scale};
                worker_resize = true;
            }
        }
        if (capture_pixels) {
            const double width = std::ceil((*capture_pixels)[0]);
            const double height = std::ceil((*capture_pixels)[1]);
            if (!std::isfinite(width) || !std::isfinite(height) || width < 1 || height < 1 ||
                width > MAX_EXTENT || height > MAX_EXTENT)
                return fail(error, "capture dimensions exceed the GLES/bounded extent");
            const Extent extent{static_cast<unsigned>(width), static_cast<unsigned>(height)};
            if (!worker_resize || extent != instance.gpu.capture) {
                const auto *scratch = output_depth ? &*target.private_output : nullptr;
                if (!instance.gpu.resize_window_raster(*instance.owner,
                        extent,
                        instance.storage_limit(),
                        instance.stats,
                        error,
                        scratch ? scratch->ancillary_bytes : 0,
                        scratch ? Extent{scratch->width, scratch->height} : Extent{}))
                    return false;
            }
        }
        if (output_depth &&
            !prepare_window_depth_target(instance, target, depth_target, window_depth_lease, error))
            return false;
        if ((step_window_compute ||
                ((promote || capture_intent) && instance.gpu.first_owner.textures)) &&
            !gl_ok(error, "restoring caller state after resource validation")) {
            instance.transaction.faulted = true;
            return false;
        }
        if ((promote || capture_intent) && instance.gpu.first_owner.textures) {
            const auto indices = *program.package.window_lifecycle->gpu_update->extent_parameters;
            const auto width = window_state->staged_values[indices[0]].integer;
            const auto height = window_state->staged_values[indices[1]].integer;
            if (width <= 0 || height <= 0 ||
                !instance.allocate_first_owner(
                    {static_cast<unsigned>(width), static_cast<unsigned>(height)}, error)) {
                instance.transaction.faulted = true;
                discard_errors();
                if (error.empty()) error = "invalid first-owner texture dimensions";
                return false;
            }
        }
        std::optional<DrawState> guard(std::in_place,
            raster.current,
            program.sampler_count,
            program.block_count,
            program.volume_units,
            raster.use_feedback,
            program.color,
            program.max_outputs);
        std::optional<TargetScope> scoped_target(
            std::in_place, target, instance.gpu.saved_draw_buffers);
        scoped_target->select();
        unsigned active_blocks = 0;
        bool clear_final = true;
        if (retired) {
            const auto &saved = *instance.retired_window;
            Timing timing{saved.pose.frame, seed_values(saved.pose.frame.seed)};
            timing.raster_values = &saved.values;
            if (program.package.window_lifecycle->normalized_worker()) {
                timing.frame.width = static_cast<float>(retired->presentation_width);
                timing.frame.height = static_cast<float>(retired->presentation_height);
                timing.frame.scale = 1.F;
            }
            const bool drawn = instance.draw(program.package.window_lifecycle->raster_begin(),
                0,
                timing,
                source,
                depth_target ? *depth_target : target,
                &*guard,
                active_blocks,
                clear_final,
                error);
            scoped_target.reset();
            guard.reset();
            return drawn && gl_ok(error, "restoring caller state after retired window draw");
        }
        {
            auto &w = *window_state;
            if (w.worker && w.worker->restore_checkpoint && !promote && !staged_pose) {
                std::swap(w.worker->pin, w.worker->checkpoint.pin);
                const bool restored = instance.guest.upload_window(
                    *instance.owner, instance.gpu, instance.stats.upload_bytes, error);
                std::swap(w.worker->pin, w.worker->checkpoint.pin);
                if (!restored) {
                    instance.transaction.faulted = true;
                    instance.guest.cancel_window_worker();
                    return false;
                }
                for (std::size_t i = 0; i < program.package.meshes.size(); ++i)
                    if (program.package.meshes[i].index_stream)
                        instance.gpu.vaos[i].index_count = w.worker->checkpoint.index_counts[i];
                w.worker->restore_checkpoint = false;
            }
            if ((step_window_compute && !gl_ok(error, "preparing window compute update")) ||
                (promote &&
                    !instance.guest.upload_window(
                        *instance.owner, instance.gpu, instance.stats.upload_bytes, error))) {
                instance.transaction.faulted = true;
                instance.guest.cancel_window_worker();
                return false;
            }
            guard->invalidate_samplers();
            const auto &pose = *route.pose;
            Timing timing{pose.frame, seed_values(pose.frame.seed)};
            timing.raster_values = staged_pose ? &w.staged_values : &w.committed_values;
            if (program.package.window_lifecycle->normalized_worker()) {
                timing.frame.width = w.worker->frame.width;
                timing.frame.height = w.worker->frame.height;
            }
            if ((promote || execution.pair_replay_staged()) && w.worker)
                timing.staged_index_counts = &w.staged_index_counts;
            const auto raster_begin = program.package.window_lifecycle->raster_begin();
            if (capture_intent && !instance.transaction.primed &&
                !instance.phase(Phase::Initialize,
                    timing,
                    source,
                    target,
                    &*guard,
                    active_blocks,
                    clear_final,
                    error))
                return false;
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            const auto timed_phase = [&](Phase phase, double &wall, std::uint64_t &draws) {
                if (solver_execution) {
                    const auto before = instance.stats.draws;
                    const auto run = [&] {
                        return instance.phase(phase,
                            timing,
                            source,
                            phase == Phase::Update ? target
                                                   : (depth_target ? *depth_target : target),
                            &*guard,
                            active_blocks,
                            clear_final,
                            error,
                            raster_begin);
                    };
                    bool result;
                    double wall_time = 0, cpu_time = 0;
                    if (instance.solver_measure) {
                        const auto start = diagnostics::smoke_raster::finish_now();
                        const double cpu_start = HYPRIMATE_SMOKE_THREAD_CPU_MS();
                        result = run();
                        cpu_time = HYPRIMATE_SMOKE_THREAD_CPU_MS() - cpu_start;
                        wall_time = diagnostics::smoke_raster::duration_ms(
                            start, diagnostics::smoke_raster::finish_now());
                    } else {
                        result = run();
                    }
                    auto &sample = instance.solver_sample;
                    if (phase == Phase::Update) {
                        sample.update_draws = instance.stats.draws - before;
                        sample.update_finish_wall_ms = wall_time;
                        sample.update_submit_cpu_ms = cpu_time;
                    } else {
                        sample.composite_draws = instance.stats.draws - before;
                        sample.composite_finish_wall_ms = wall_time;
                        sample.composite_submit_cpu_ms = cpu_time;
                    }
                    return result;
                }
                if (!instance.diagnostics.active)
                    return instance.phase(phase,
                        timing,
                        source,
                        phase == Phase::Update ? target : (depth_target ? *depth_target : target),
                        &*guard,
                        active_blocks,
                        clear_final,
                        error,
                        raster_begin);
                const double cpu_start = HYPRIMATE_SMOKE_THREAD_CPU_MS();
                if (phase == Phase::Update) glFinish();
                const auto start = std::chrono::steady_clock::now();
                const auto before = instance.stats.draws;
                const bool result = instance.phase(phase,
                    timing,
                    source,
                    phase == Phase::Update ? target : (depth_target ? *depth_target : target),
                    &*guard,
                    active_blocks,
                    clear_final,
                    error,
                    raster_begin);
                if (phase == Phase::Update) {
                    wall = diagnostics::smoke_raster::duration_ms(
                        start, diagnostics::smoke_raster::finish_now());
                }
                draws = instance.stats.draws - before;
                instance.diagnostics.phase_cpu_ms += HYPRIMATE_SMOKE_THREAD_CPU_MS() - cpu_start;
                return result;
            };
            const auto live_update = [&] {
                if (!instance.smoke_live.active)
                    return timed_phase(Phase::Update,
                        instance.diagnostics.result.solver_wall_ms,
                        instance.diagnostics.result.solver_draws);
                const auto start = diagnostics::smoke_raster::finish_now();
                const double cpu_start = HYPRIMATE_SMOKE_THREAD_CPU_MS();
                const auto before = instance.stats.draws;
                const bool result = timed_phase(Phase::Update,
                    instance.diagnostics.result.solver_wall_ms,
                    instance.diagnostics.result.solver_draws);
                HYPRIMATE_SMOKE_LIVE_UPDATE_FINISH(instance.transaction.primed,
                    start,
                    cpu_start,
                    static_cast<unsigned long long>(instance.stats.draws - before),
                    result);
                return result;
            };
            if (instance.smoke_live.active && !step_window_update)
                HYPRIMATE_SMOKE_LIVE_UPDATE_SKIPPED(instance.transaction.primed);
            if (step_window_update && execution.defer_pair_promotion() &&
                std::ranges::any_of(program.package.passes, [](const Pass &pass) {
                    return pass.phase == Phase::Update && pass.cpu.empty() && !pass.outputs.empty();
                }))
                execution.pair_stateful_update = true;
            if (step_window_update && !live_update()) {
#else
            if (step_window_update && execution.defer_pair_promotion() &&
                std::ranges::any_of(program.package.passes, [](const Pass &pass) {
                    return pass.phase == Phase::Update && pass.cpu.empty() && !pass.outputs.empty();
                }))
                execution.pair_stateful_update = true;
            if (step_window_update && !instance.phase(Phase::Update,
                                          timing,
                                          source,
                                          target,
                                          &*guard,
                                          active_blocks,
                                          clear_final,
                                          error,
                                          raster_begin)) {
#endif
                instance.transaction.faulted = true;
                instance.guest.cancel_window_worker();
                return false;
            }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS
            const bool drawn = timed_phase(Phase::Render,
                instance.diagnostics.result.composite_wall_ms,
                instance.diagnostics.result.composite_draws);
#else
            const bool drawn = instance.phase(Phase::Render,
                timing,
                source,
                depth_target ? *depth_target : target,
                &*guard,
                active_blocks,
                clear_final,
                error,
                raster_begin);
#endif
            scoped_target.reset();
            guard.reset();
            if (capture_intent) window_depth_lease.reset();
            if (!drawn || !gl_ok(error, "restoring caller state after window draw")) {
                if (mode == WindowDrawMode::Owner) {
                    instance.transaction.faulted = true;
                    instance.guest.cancel_window_worker();
                }
                return false;
            }
#ifdef HYPRIMATE_WORKER_RECEIPT_MARKER
            if (mode == WindowDrawMode::Owner && w.worker && !execution.defer_pair_promotion()) {
                const auto serial =
                    promote && w.worker->pin ? w.worker->pin.serial() : w.worker->committed_serial;
                diagnostics::worker_receipt::stage(
                    static_cast<std::uint32_t>(pose.frame.event), serial, expected_tick);
            }
#endif
            if (capture_intent) {
                w.promote_staged();
                instance.transaction.primed = true;
            }
            if (promote && !execution.defer_pair_promotion()) {
                instance.guest.promote_window(*instance.owner, instance.gpu);
            }
            return true;
        }
    }

    bool Instance::Impl::admit_nonwindow_raster(bool source_free, std::string &error) const {
        if (!owner->armed || transaction.faulted) return fail(error, "no usable shader instance");
        if (is_retired_window())
            return fail(error, "retired window requires its dedicated draw route");
        if (continuation ? !source_free : owner->package.window_lifecycle.has_value())
            return fail(error, "incompatible shader render route");
        return true;
    }

    bool Instance::Impl::admit_window_raster_entry(const Source &source,
        const Target &target,
        WindowDrawMode mode,
        bool pair_replay_active,
        bool retired_route,
        std::string &error) const {
        if (!owner->armed || transaction.faulted) return fail(error, "no usable shader instance");
        const auto &program = *owner;
        if (program.package.environment.original &&
            std::ranges::any_of(program.package.continuations,
                [](const ContinuationDeclaration &decl) {
                    return decl.wallpaper == ContinuationWallpaper::Original;
                }) &&
            (source.environment.original || source.environment.processed ||
                source.environment.state || source.environment.disturbances ||
                !source.environment.interactions.empty()))
            return fail(
                error, "window lifecycle cannot borrow continuation wallpaper environment inputs");
        if (is_retired_window() != retired_route)
            return fail(error, "retired window requires its dedicated draw route");
        if (continuation || !program.package.window_lifecycle.has_value())
            return fail(error, "incompatible shader render route");
        if (target.blur_mask && (!program.package.blur_mask || mode != WindowDrawMode::Replay ||
                                    ((program.package.window_lifecycle->normalized_worker() ||
                                         source.snapshot_sampling) &&
                                        !pair_replay_active)))
            return fail(error, "window blur mask requires a declared, read-only private replay");
        return true;
    }

    // Window-only target admission, after route planning and before the common
    // resource preflight. The common preflight rechecks the borrowed lower
    // scene texture itself; only its window allowance is decided here.
    bool Instance::Impl::admit_window_raster_target(const Source &source,
        const Target &target,
        const RasterFacts &facts,
        std::string &error) const {
        const auto &program = *owner;
        if (!target.framebuffer || !target.texture || target.composite || !target.clips.empty() ||
            (target.private_clip &&
                (target.private_clip->x < target.origin_x ||
                    target.private_clip->y < target.origin_y ||
                    target.private_clip->width < (target.final_viewport ? 0 : 1) ||
                    target.private_clip->height < (target.final_viewport ? 0 : 1) ||
                    std::int64_t{target.private_clip->x} + target.private_clip->width >
                        std::int64_t{target.origin_x} + target.width ||
                    std::int64_t{target.private_clip->y} + target.private_clip->height >
                        std::int64_t{target.origin_y} + target.height)))
            return fail(error, "window lifecycle requires a valid private target and clip");
        if (facts.output_depth && target.private_output &&
            !fits_window_output(target.private_output->width,
                target.private_output->height,
                target.private_output->ancillary_bytes))
            return fail(error, "output depth requires a bounded private color lease within budget");
        if (source.snapshot_sampling) {
            const auto &snapshot = *source.snapshot_sampling;
            const auto &backing = snapshot.backing_size;
            const auto &origin = snapshot.crop_origin;
            const auto &rect = snapshot.presentation;
            if (backing[0] <= 0 || backing[1] <= 0 || backing[0] > program.limits.texture ||
                backing[1] > program.limits.texture || origin[0] < 0 || origin[1] < 0 ||
                std::int64_t{origin[0]} + source.width > backing[0] ||
                std::int64_t{origin[1]} + source.height > backing[1] ||
                !std::ranges::all_of(rect, [](float value) { return std::isfinite(value); }) ||
                rect[2] <= 0 || rect[3] <= 0 || !std::isfinite(rect[0] + rect[2]) ||
                !std::isfinite(rect[1] + rect[3]))
                return fail(error, "invalid isolated snapshot sampling");
        }
        if (source.lower_scene && target.blur_mask)
            return fail(error, "invalid or aliased lower-scene crop");
        return true;
    }

    bool Instance::Impl::preflight_render_entry(const Source &source,
        const Target &target,
        const RasterNeeds &needs,
        RasterFacts &facts,
        std::string &error) {
        if (!owner->armed || transaction.faulted) return fail(error, "no usable shader instance");
        auto &instance = *this;
        if (!needs.update_only) {
            std::pair<std::size_t, std::size_t> range;
            if (needs.render_range) {
                range = *needs.render_range;
            } else {
                const auto found = instance.phase_range(Phase::Render);
                if (!found) return fail(error, "undeclared continuation placement");
                range = *found;
            }
            const auto [begin, end] = range;
            for (auto i = begin; i < end; ++i) {
                const auto &pass = instance.owner->package.passes[i];
                if (pass.phase != Phase::Render || pass.depth_test == DepthTest::Disabled ||
                    pass.outputs.empty() || pass.outputs.front().kind != ResourceKind::Output)
                    continue;
                facts.output_depth = true;
                const auto group = instance.gpu.framebuffers[i].depth_index;
                if (group != MAX_PASSES) facts.output_depth_groups |= std::uint32_t{1} << group;
            }
        }
        if (needs.require_alpha && (!target.framebuffer || !target.texture || target.composite ||
                                       target.blur_mask || !target.clips.empty()))
            return fail(error,
                "source-free rendering requires an eligible package and private color target");
        if (!needs.allow_private_clip && target.private_clip)
            return fail(error, "private clip requires window lifecycle rendering");
        return true;
    }

    bool Instance::Impl::preflight_render_resources(const Source &source,
        const Target &target,
        const RasterNeeds &needs,
        RasterFacts &facts,
        std::string &error) {
        auto &instance = *this;
        const auto &program = *instance.owner;
        const bool advance_simulation = needs.advance_simulation;
        const bool capture_intent = needs.capture_feedback;
        const bool output_depth = facts.output_depth;
        const bool step_window_update = needs.step_window_update;
        const bool step_window_compute = needs.step_window_compute;
        const auto profile = program.package.workspace_capture.profile;
        const bool workspace = profile != WorkspaceCaptureProfile::Legacy;
        const bool needs_scene =
            program.package.workspace_capture.scene == WorkspaceScene::ItemCards;
        if (needs_scene != (source.workspace_scene != nullptr))
            return fail(error, "workspace scene inputs do not match package");
        if (needs_scene) {
            const auto &scene = *source.workspace_scene;
            const auto finite = [](const auto &values) {
                return std::ranges::all_of(
                    values, [](float value) { return std::isfinite(value); });
            };
            if (!finite(scene.projection) || !finite(scene.inverse) || !finite(scene.from) ||
                !finite(scene.to) || !finite(scene.camera) || !finite(scene.origin) ||
                !finite(scene.options) || scene.previews.size() > 4096 ||
                scene.foreground.size() > 4096)
                return fail(error, "invalid or excessive workspace scene data");
            for (const auto items : {scene.previews, scene.foreground}) {
                for (const auto &item : items) {
                    if (!finite(item.transform) || !finite(item.geometry) ||
                        !finite(item.material) || !finite(item.tint))
                        return fail(error, "nonfinite workspace scene item");
                    for (const auto name : item.textures)
                        if (name && (name == target.texture || instance.owns_texture(name) ||
                                        !glIsTexture(name)))
                            return fail(error, "invalid or aliased workspace item texture");
                }
            }
        }
        if (!workspace && !source.workspace_views.empty())
            return fail(error, "legacy packages cannot borrow workspace views");
        if (workspace) {
            if (source.workspace_views.size() != WORKSPACE_VIEW_COUNT)
                return fail(error, "workspace capture requires all view slots");
            const bool scene_stack = profile == WorkspaceCaptureProfile::SceneStack;
            if (!scene_stack && (source.workspace_view_mix != std::array{1.F, 1.F} ||
                                    source.workspace_same_wallpaper))
                return fail(error, "workspace history metadata requires scene_stack");
            const auto &active =
                advance_simulation && (!instance.transaction.primed || instance.transaction.pending)
                    ? instance.transaction.pending_frame
                    : instance.transaction.committed_frame;
            if (active.frame.event != Event::Workspace)
                return fail(error, "workspace views require an active workspace event");
            std::uint32_t populated = 0;
            for (std::size_t i = 0; i < WORKSPACE_VIEW_COUNT; ++i) {
                const auto name = source.workspace_views[i];
                if (!name) {
                    if (!scene_stack && (program.workspace_view_mask & (1U << i)))
                        return fail(error, "required workspace view is missing");
                    continue;
                }
                // Existing lease callers may provide unused legacy current
                // planes. Only scene_stack can provide wallpaper or history.
                if (scene_stack ? !workspace_view_allowed(profile, i)
                                : i >= WORKSPACE_CURRENT_VIEW_COUNT ||
                                      i % WORKSPACE_VIEW_PLANES ==
                                          static_cast<std::size_t>(WorkspaceView::Wallpaper))
                    return fail(error, "workspace view does not match capture profile");
                populated |= std::uint32_t{1} << i;
                if (name == target.texture || instance.owns_texture(name) || !glIsTexture(name))
                    return fail(error, "invalid or aliased workspace view");
                for (std::size_t j = 0; j < i; ++j)
                    if (source.workspace_views[j] == name)
                        return fail(error, "workspace views must not alias");
            }
            if (scene_stack) {
                constexpr auto PLANES =
                    (std::uint32_t{1} << WORKSPACE_VIEW_PLANES) - 2U;  // No composite slot.
                for (unsigned role = 0; role < 2; ++role) {
                    const auto shift = role * WORKSPACE_VIEW_PLANES;
                    if (((populated >> shift) & PLANES) != PLANES)
                        return fail(error, "scene stack has an incomplete current generation");
                    const auto previous =
                        (populated >> (shift + WORKSPACE_CURRENT_VIEW_COUNT)) & PLANES;
                    const auto mix = source.workspace_view_mix[role];
                    if (!std::isfinite(mix) || mix < 0.F || mix > 1.F ||
                        (previous != PLANES && (previous != 0 || mix != 1.F)))
                        return fail(error, "scene stack has incomplete or invalid capture history");
                }
            }
        }
        if ((needs.rectangles_error || program.compute_device || instance.gpu.depth_count != 0 ||
                program.has_custom_blend) &&
            !window_rectangles_allow_compute(program.limits)) {
            if (needs.rectangles_error) return fail(error, needs.rectangles_error);
            if (program.has_custom_blend)
                return fail(error,
                    "custom blend package cannot run with active EXT_window_rectangles state");
            return fail(error,
                program.compute_device
                    ? "compute package cannot run with active EXT_window_rectangles state"
                    : "depth package cannot run with active EXT_window_rectangles state");
        }
        if ((instance.gpu.depth_count != 0 || output_depth) &&
            !validate_depth_state(program.limits, error))
            return false;
        if (!needs.externally_seeded && !advance_simulation && !instance.transaction.primed) {
            return fail(error, "read-only shader draw requires a live initialization");
        }
        if (advance_simulation && !instance.transaction.primed && !instance.transaction.pending &&
            instance.gpu.index_stream_needs_tick)
            return fail(error, "mesh index stream requires an initial update tick");
        const Extent extent{target.width, target.height};
        constexpr auto MAX_COORDINATE = std::numeric_limits<GLint>::max();
        if (!extent.bounded() || !program.limits.viewport_fits(extent.width, extent.height) ||
            target.origin_x < 0 || target.origin_y < 0 ||
            std::int64_t{target.origin_x} + extent.width > MAX_COORDINATE ||
            std::int64_t{target.origin_y} + extent.height > MAX_COORDINATE ||
            !std::ranges::all_of(target.domain, [](float f) { return std::isfinite(f); }) ||
            target.domain[2] <= 0 || target.domain[3] <= 0) {
            return fail(error, "invalid borrowed shader target dimensions or domain");
        }
        if (const auto &view = target.final_viewport;
            view &&
            (!needs.allow_final_viewport || view->width <= 0 || view->height <= 0 ||
                !Extent{static_cast<unsigned>(view->width), static_cast<unsigned>(view->height)}
                    .bounded() ||
                !program.limits.viewport_fits(view->width, view->height) ||
                std::int64_t{view->x} + view->width > MAX_COORDINATE ||
                std::int64_t{view->y} + view->height > MAX_COORDINATE))
            return fail(error, "invalid window receipt viewport");
        if (output_depth) {
            if (!target.private_output || !target.framebuffer || !target.texture ||
                target.composite || !target.clips.empty() || !target.clear_before_render ||
                !Extent{target.private_output->width, target.private_output->height}.bounded() ||
                target.private_output->ancillary_bytes <
                    std::uint64_t{target.private_output->width} * target.private_output->height *
                        4 ||
                static_cast<std::uint64_t>(target.origin_x) + target.width >
                    target.private_output->width ||
                static_cast<std::uint64_t>(target.origin_y) + target.height >
                    target.private_output->height)
                return fail(
                    error, "output depth requires a bounded private color lease within budget");
        }
        if (source.snapshot_sampling && !needs.sample_snapshot)
            return fail(error, "invalid isolated snapshot sampling");
        if (target.composite && (!program.direct() || target.clear_before_render ||
                                    !std::ranges::all_of(target.clips, [&](const Clip &clip) {
                                        return clip.x >= target.origin_x &&
                                               clip.y >= target.origin_y && clip.width > 0 &&
                                               clip.height > 0 &&
                                               std::int64_t{clip.x} + clip.width <=
                                                   std::int64_t{target.origin_x} + extent.width &&
                                               std::int64_t{clip.y} + clip.height <=
                                                   std::int64_t{target.origin_y} + extent.height;
                                    }))) {
            return fail(error, "incompatible in-place shader presentation");
        }
        if (workspace && (target.framebuffer == 0 || target.blur_mask))
            return fail(
                error, "workspace capture requires a private framebuffer without a blur mask");
        if ((needs.sample_source &&
                ((!workspace && (source.texture == 0 || source.texture == target.texture ||
                                    instance.owns_texture(source.texture) ||
                                    !valid_source_uv(source.uv) || !glIsTexture(source.texture))) ||
                    source.width == 0 || source.height == 0 ||
                    source.width > static_cast<unsigned>(program.limits.texture) ||
                    source.height > static_cast<unsigned>(program.limits.texture))) ||
            (target.framebuffer == 0 && target.texture != 0) ||
            (target.framebuffer != 0 && !glIsFramebuffer(target.framebuffer))) {
            return fail(error, "invalid or aliased borrowed shader texture/framebuffer");
        }
        if (!target.window_rounding.valid() || !std::isfinite(target.window_rounding_power) ||
            target.window_rounding_power <= 0)
            return fail(error, "invalid native window rounding metadata");
        if (!instance.continuation && program.uses_destination &&
            (!source.destination_texture || source.destination_texture == target.texture ||
                instance.owns_texture(source.destination_texture) ||
                !valid_source_uv(source.destination_uv) ||
                !glIsTexture(source.destination_texture))) {
            return fail(error, "invalid or aliased borrowed destination texture");
        }
        if (source.lower_scene &&
            (!needs.sample_lower_scene || target.blur_mask ||
                source.lower_scene == target.texture || source.lower_scene == source.texture ||
                instance.owns_texture(source.lower_scene) || !glIsTexture(source.lower_scene) ||
                !valid_source_uv(source.lower_scene_uv)))
            return fail(error, "invalid or aliased lower-scene crop");
        if (program.package.environment.used() &&
            source.environment.interactions.size() > MAX_INTERACTIONS)
            return fail(error, "environment interaction batch exceeds the per-step limit");
        if (!gl_ok(error, "entering native shader draw")) {
            return false;
        }
        const auto current = integer(GL_CURRENT_PROGRAM);
        if (!can_use_program(current, error)) {
            return false;
        }
        const bool use_feedback =
            program.has_feedback &&
            ((advance_simulation &&
                 (!instance.transaction.primed || instance.transaction.pending)) ||
                (capture_intent && (!instance.transaction.primed || step_window_update)));
        bool check_feedback_query = use_feedback;
        if (step_window_compute ||
            (capture_intent && !instance.transaction.primed && !program.compute_kernels.empty())) {
            // Device::begin also checks these, but must not discover a disallowed
            // caller state after the owner has allocated or uploaded storage.
            constexpr GLenum pipeline_binding = 0x825A;  // GLES 3.1 GL_PROGRAM_PIPELINE_BINDING
            const auto &caps = program.compute_device->capabilities();
            if ((caps.major > 3 || (caps.major == 3 && caps.minor >= 1)) &&
                integer(pipeline_binding))
                return fail(error, "compute cannot borrow a context with a bound program pipeline");
            check_feedback_query = true;
        }
        for (const GLenum type : {GL_ANY_SAMPLES_PASSED,
                 GL_ANY_SAMPLES_PASSED_CONSERVATIVE,
                 GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN}) {
            if (type == GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN && !check_feedback_query) {
                continue;
            }
            GLint query = 0;
            glGetQueryiv(type, GL_CURRENT_QUERY, &query);
            if (query != 0) {
                return fail(
                    error, "native draw would contaminate a caller visibility/feedback query");
            }
        }
        if (program.limits.primitives_generated_query) {
            GLint query = 0;
            glGetQueryiv(PRIMITIVES_GENERATED_QUERY, GL_CURRENT_QUERY, &query);
            if (query != 0) {
                return fail(
                    error, "native draw would contaminate a caller primitives-generated query");
            }
        }
        const bool separate_simulation =
            program.compute_only_simulation && advance_simulation &&
            (!instance.transaction.primed || instance.transaction.pending);
        {
            const GLint validation_framebuffer = integer(GL_DRAW_FRAMEBUFFER_BINDING);
            const GLint validation_active_texture = integer(GL_ACTIVE_TEXTURE);
            glActiveTexture(GL_TEXTURE0);
            const GLint validation_texture = integer(GL_TEXTURE_BINDING_2D);
            const hyprimate::ScopeExit validation{[&]() noexcept {
                glBindTexture(GL_TEXTURE_2D, validation_texture);
                glActiveTexture(validation_active_texture);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, validation_framebuffer);
            }};
            TargetScope scoped_target(target, instance.gpu.saved_draw_buffers);
            scoped_target.select();
            if (!instance.validate_target(source, target, error)) {
                return false;
            }
            if (output_depth &&
                (attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) !=
                        GL_TEXTURE ||
                    attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL) !=
                        0 ||
                    attachment(GL_COLOR_ATTACHMENT0,
                        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE) != 0 ||
                    attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LAYER) != 0))
                return fail(error, "output depth requires a level-zero 2D color attachment");
            if (output_depth) {
                glBindTexture(GL_TEXTURE_2D, target.texture);
                if (!gl_ok(error, "validating private output texture") ||
                    static_cast<GLuint>(integer(GL_TEXTURE_BINDING_2D)) != target.texture)
                    return fail(error, "private output must be a 2D texture");
            }
            if (needs.require_alpha &&
                attachment(GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE) <= 0)
                return fail(error, "source-free rendering requires a color attachment with alpha");
            if (program.source_sampler != 0 ||
                (program.package.environment.used() && program.sampler_count)) {
                // A non-2D texture can pass glIsTexture; catch that before simulation.
                if (!workspace) glBindTexture(GL_TEXTURE_2D, source.texture);
                if (workspace) {
                    for (const auto name : source.workspace_views)
                        if (name) glBindTexture(GL_TEXTURE_2D, name);
                }
                if (source.workspace_scene)
                    for (const auto items :
                        {source.workspace_scene->previews, source.workspace_scene->foreground})
                        for (const auto &item : items)
                            for (const auto name : item.textures)
                                if (name) glBindTexture(GL_TEXTURE_2D, name);
                if (!instance.continuation && program.uses_destination)
                    glBindTexture(GL_TEXTURE_2D, source.destination_texture);
                if (source.lower_scene) glBindTexture(GL_TEXTURE_2D, source.lower_scene);
                if (program.package.environment.used()) {
                    for (auto texture : {source.environment.original,
                             source.environment.processed,
                             source.environment.state,
                             source.environment.disturbances}) {
                        if (!texture) continue;
                        if (instance.owns_texture(texture) || !glIsTexture(texture))
                            return fail(error, "invalid or aliased borrowed environmental image");
                        glBindTexture(GL_TEXTURE_2D, texture);
                    }
                }
            }
            if (!gl_ok(error, "validating borrowed shader resources")) {
                return false;
            }
        }
        facts.scope = {current, use_feedback, output_depth};
        facts.separate_simulation = separate_simulation;
        return true;
    }

    bool Instance::Impl::execute_window_render(const Source &source,
        const Target &target,
        const RasterNeeds &needs,
        RasterFacts &facts,
        const WindowRoute &route,
        const WindowExecutionFacts &execution_facts,
        WindowState *window_state,
        std::string &error) {
        if (!admit_window_raster_target(source, target, facts, error) ||
            !preflight_render_resources(source, target, needs, facts, error))
            return false;
        return submit_window_raster(
            source, target, route, execution_facts, window_state, facts.scope, error);
    }

    // Physical state shared by the non-window draws: the private depth
    // lease is prepared first, then the draw/target guard. restore()
    // returns the borrowed draw state while the depth lease stays alive
    // until the scope ends. Route policy (faulting, committing a frame)
    // stays with the typed execute_render overloads below.
    struct Instance::Impl::NonwindowRasterScope {
        Impl &instance;
        const Target &target;
        GLint current;
        bool use_feedback;
        bool output_depth;
        std::uint32_t output_depth_groups;
        bool separate_simulation;
        std::optional<Target> depth_target;
        std::optional<WindowDepthLease> window_depth_lease;
        std::optional<DrawState> guard;
        std::optional<TargetScope> scoped_target;
        unsigned active_blocks = 0;
        bool clear_final;

        NonwindowRasterScope(
            Impl &owner_instance, const Target &borrowed, const RasterFacts &facts, bool clear)
            : instance(owner_instance),
              target(borrowed),
              current(facts.scope.current),
              use_feedback(facts.scope.use_feedback),
              output_depth(facts.scope.output_depth),
              output_depth_groups(facts.output_depth_groups),
              separate_simulation(facts.separate_simulation),
              clear_final(clear) {
        }

        bool begin(std::string &error) {
            if (output_depth &&
                !prepare_private_depth_target(
                    instance, target, output_depth_groups, depth_target, window_depth_lease, error))
                return false;
            if (!separate_simulation) ensure(use_feedback);
            return true;
        }

        void ensure(bool feedback) {
            if (guard) return;
            const auto &program = *instance.owner;
            guard.emplace(current,
                program.sampler_count,
                program.block_count,
                program.volume_units,
                feedback,
                program.color,
                program.max_outputs);
            scoped_target.emplace(target, instance.gpu.saved_draw_buffers);
            scoped_target->select();
        }

        void restore() {
            scoped_target.reset();
            guard.reset();
        }

        DrawState *draw_state() {
            return guard ? &*guard : nullptr;
        }

        bool draw_render(const Source &source,
            const Timing &timing,
            std::string &error,
            std::optional<std::pair<std::size_t, std::size_t>> render_range = std::nullopt) {
            // A guard deferred past simulation captures no feedback state.
            ensure(false);
            return instance.phase(Phase::Render,
                timing,
                source,
                depth_target ? *depth_target : target,
                &*guard,
                active_blocks,
                clear_final,
                error,
                0,
                render_range);
        }
    };

    bool Instance::Impl::execute_gles2(
        const Source &source, const Target &target, bool live, std::string &error) {
        if (!admit_nonwindow_raster(false, error)) return false;
        if (!gpu.armed || !owner->owner_context_is_current())
            return fail(error, "GLES 2.0 draw requires its prepared owner context");
        for (const auto &[name, field] : owner->gles2_raster->bound_fields) {
            if (!field.alive())
                return fail(error, "bound field '" + name + "' is expired or released");
        }
        if (!live && !transaction.primed)
            return fail(error, "read-only shader draw requires a live initialization");
        if (!target.clips.empty() || target.private_clip || target.final_viewport ||
            target.private_output || target.physical_placement)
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
        const bool commit = live && (!transaction.primed || transaction.pending);
        const auto &timing = commit ? transaction.pending_frame : transaction.committed_frame;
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
                        owner->values,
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
                    if ((pass.phase == Phase::Initialize && !run_initialize) ||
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
        if (commit) {
            transaction.committed_frame = transaction.pending_frame;
            transaction.pending = false;
            transaction.primed = true;
        }
        return true;
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::OrdinaryRequest &request,
        std::string &error) {
        error.clear();
        if (owner->gles2_raster)
            return execute_gles2(source, target, request.advance_simulation, error);
        RasterNeeds needs;
        needs.advance_simulation = request.advance_simulation;
        RasterFacts facts;
        if (!admit_nonwindow_raster(false, error) ||
            !preflight_render_entry(source, target, needs, facts, error) ||
            !preflight_render_resources(source, target, needs, facts, error))
            return false;
        NonwindowRasterScope scope(*this, target, facts, target.clear_before_render);
        if (!scope.begin(error)) return false;
        const bool advance_pending =
            request.advance_simulation && (!transaction.primed || transaction.pending);
        const bool live_cpu_update = guest.state && advance_pending;
        if (request.advance_simulation && !advance_live_simulation(source,
                                              target,
                                              scope.draw_state(),
                                              scope.active_blocks,
                                              scope.clear_final,
                                              {.live_cpu_update = live_cpu_update,
                                                  .advance_pending = advance_pending,
                                                  .pending_source_free = false,
                                                  .source_free = false},
                                              error))
            return false;
        const bool drawn = scope.draw_render(source, transaction.committed_frame, error);
        // There is no second copy of guest or GPU state; never replay a tick
        // whose simulation advanced but whose render failed.
        if (!drawn && live_cpu_update) transaction.faulted = true;
        return drawn;
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::SourceFreeRequest &request,
        std::string &error) {
        error.clear();
        if (owner->gles2_raster)
            return fail(error, "GLES 2.0 direct raster requires a borrowed source");
        RasterNeeds needs;
        needs.sample_source = false;
        needs.require_alpha = true;
        needs.rectangles_error =
            "source-free rendering cannot run with active EXT_window_rectangles state";
        needs.advance_simulation = request.advance_simulation;
        needs.allow_final_viewport = continuation.has_value();
        RasterFacts facts;
        if (!admit_nonwindow_raster(true, error)) return false;
        if (!owner->source_free)
            return fail(error,
                "source-free rendering requires an eligible package and private color target");
        if (!preflight_render_entry(source, target, needs, facts, error) ||
            !preflight_render_resources(source, target, needs, facts, error))
            return false;
        NonwindowRasterScope scope(*this, target, facts, true);
        if (!scope.begin(error)) return false;
        const bool advance_pending =
            request.advance_simulation && (!transaction.primed || transaction.pending);
        const bool live_cpu_update = guest.state && advance_pending;
        if (request.advance_simulation && !advance_live_simulation(source,
                                              target,
                                              scope.draw_state(),
                                              scope.active_blocks,
                                              scope.clear_final,
                                              {.live_cpu_update = live_cpu_update,
                                                  .advance_pending = advance_pending,
                                                  .pending_source_free = advance_pending,
                                                  .source_free = true},
                                              error))
            return false;
        const auto &timing =
            advance_pending ? transaction.pending_frame : transaction.committed_frame;
        const bool drawn = scope.draw_render(source, timing, error);
        scope.restore();
        if (!drawn || !gl_ok(error, "restoring caller state after source-free draw")) {
            // A failed live draw has no rollback for guest or GPU writes.
            if (advance_pending) transaction.faulted = true;
            return false;
        }
        if (advance_pending) {
            transaction.committed_frame = transaction.pending_frame;
            transaction.pending = false;
            transaction.primed = true;
        }
        return true;
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::ContinuationUpdateRequest &request,
        std::string &error) {
        (void)request;
        error.clear();
        RasterNeeds needs;
        needs.sample_source = false;
        needs.require_alpha = true;
        needs.rectangles_error =
            "source-free rendering cannot run with active EXT_window_rectangles state";
        needs.advance_simulation = true;
        needs.update_only = true;
        needs.allow_final_viewport = continuation.has_value();
        RasterFacts facts;
        if (!admit_nonwindow_raster(true, error) ||
            !preflight_render_entry(source, target, needs, facts, error) ||
            !preflight_render_resources(source, target, needs, facts, error))
            return false;
        NonwindowRasterScope scope(*this, target, facts, true);
        if (!scope.begin(error)) return false;
        const bool advance_pending = !transaction.primed || transaction.pending;
        const bool live_cpu_update = guest.state && advance_pending;
        if (!advance_live_simulation(source,
                target,
                scope.draw_state(),
                scope.active_blocks,
                scope.clear_final,
                {.live_cpu_update = live_cpu_update,
                    .advance_pending = advance_pending,
                    .pending_source_free = advance_pending,
                    .source_free = true},
                error))
            return false;
        scope.restore();
        if (!gl_ok(error, "restoring caller state after continuation update")) {
            transaction.faulted = true;
            return false;
        }
        if (advance_pending) {
            transaction.committed_frame = transaction.pending_frame;
            transaction.pending = false;
            transaction.primed = true;
        }
        return true;
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::ContinuationDrawRequest &request,
        std::string &error) {
        error.clear();
        RasterNeeds needs;
        needs.sample_source = false;
        needs.require_alpha = true;
        needs.rectangles_error =
            "source-free rendering cannot run with active EXT_window_rectangles state";
        needs.allow_final_viewport = continuation.has_value();
        needs.render_range = std::pair{request.begin, request.end};
        RasterFacts facts;
        if (!admit_nonwindow_raster(true, error) ||
            !preflight_render_entry(source, target, needs, facts, error) ||
            !preflight_render_resources(source, target, needs, facts, error))
            return false;
        NonwindowRasterScope scope(*this, target, facts, true);
        if (!scope.begin(error)) return false;
        const bool drawn = scope.draw_render(
            source, transaction.committed_frame, error, std::pair{request.begin, request.end});
        scope.restore();
        if (!drawn || !gl_ok(error, "restoring caller state after source-free draw")) return false;
        return true;
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::LifecycleRequest &request,
        std::string &error) {
        error.clear();
        RasterNeeds needs;
        needs.capture_feedback = request.execution.capture_lane();
        needs.externally_seeded = true;
        needs.allow_private_clip = true;
        needs.allow_final_viewport = true;
        needs.sample_snapshot = true;
        needs.sample_lower_scene = true;
        needs.rectangles_error =
            "window lifecycle cannot run with active EXT_window_rectangles state";
        RasterFacts facts;
        if (!admit_window_raster_entry(source,
                target,
                request.mode,
                request.execution.pair_replay_active(),
                false,
                error) ||
            !preflight_render_entry(source, target, needs, facts, error))
            return false;
        WindowState *window_state = guest.window();
        WindowRoute route;
        WindowRoutePlanner planner{*this, target, route, error};
        if (!planner.plan(request, window_state)) return false;
        needs.step_window_update = route.step_window_update;
        needs.step_window_compute = route.step_window_update && !owner->compute_kernels.empty();
        WindowExecutionFacts execution_facts;
        execution_facts.execution = &request.execution;
        execution_facts.mode = request.mode;
        execution_facts.expected_tick = request.expected_tick;
        return execute_window_render(
            source, target, needs, facts, route, execution_facts, window_state, error);
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::CaptureRequest &request,
        std::string &error) {
        error.clear();
        RasterNeeds needs;
        needs.capture_feedback = request.execution.capture_lane();
        needs.externally_seeded = true;
        needs.allow_private_clip = true;
        needs.allow_final_viewport = true;
        needs.sample_snapshot = true;
        needs.sample_lower_scene = true;
        needs.rectangles_error =
            "window lifecycle cannot run with active EXT_window_rectangles state";
        RasterFacts facts;
        if (!admit_window_raster_entry(
                source, target, WindowDrawMode::Replay, false, false, error) ||
            !preflight_render_entry(source, target, needs, facts, error))
            return false;
        WindowState *window_state = guest.window();
        WindowRoute route;
        WindowRoutePlanner planner{*this, target, route, error};
        if (!planner.plan(request, window_state)) return false;
        needs.step_window_update = route.step_window_update;
        needs.step_window_compute = route.step_window_update && !owner->compute_kernels.empty();
        auto execution = request.execution;
        WindowExecutionFacts execution_facts;
        execution_facts.execution = &execution;
        return execute_window_render(
            source, target, needs, facts, route, execution_facts, window_state, error);
    }

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::RetiredRequest &request,
        std::string &error) {
        error.clear();
        RasterNeeds needs;
        needs.externally_seeded = true;
        needs.allow_private_clip = true;
        needs.allow_final_viewport = true;
        needs.sample_snapshot = true;
        needs.sample_lower_scene = true;
        needs.rectangles_error =
            "window lifecycle cannot run with active EXT_window_rectangles state";
        RasterFacts facts;
        if (!admit_window_raster_entry(source, target, WindowDrawMode::Replay, false, true, error))
            return false;
        const auto raster_begin = owner->package.window_lifecycle->raster_begin();
        needs.render_range = std::pair<std::size_t, std::size_t>{raster_begin, raster_begin + 1};
        if (!preflight_render_entry(source, target, needs, facts, error) ||
            !validate_retired_raster(request, source, target, error))
            return false;
        WindowRoute route;
        WindowExecutionFacts execution_facts;
        execution_facts.retired = &request;
        auto execution = RenderExecutionContext::normal();
        execution_facts.execution = &execution;
        return execute_window_render(
            source, target, needs, facts, route, execution_facts, nullptr, error);
    }
#ifdef HYPRIMATE_SMOKE_DIAGNOSTICS

    bool Instance::Impl::execute_render(const Source &source,
        const Target &target,
        const gles_detail::DiagnosticSolverRequest &request,
        std::string &error) {
        error.clear();
        RasterNeeds needs;
        needs.externally_seeded = true;
        needs.allow_private_clip = true;
        needs.allow_final_viewport = true;
        needs.sample_snapshot = true;
        needs.sample_lower_scene = true;
        needs.rectangles_error =
            "window lifecycle cannot run with active EXT_window_rectangles state";
        RasterFacts facts;
        if (!admit_window_raster_entry(
                source, target, WindowDrawMode::Replay, false, false, error) ||
            !preflight_render_entry(source, target, needs, facts, error))
            return false;
        WindowState *window_state = guest.window();
        WindowRoute route;
        WindowRoutePlanner planner{*this, target, route, error};
        if (!planner.plan(request, window_state)) return false;
        needs.step_window_update = route.step_window_update;
        needs.step_window_compute = route.step_window_update && !owner->compute_kernels.empty();
        auto execution = RenderExecutionContext::normal();
        WindowExecutionFacts execution_facts;
        execution_facts.execution = &execution;
        execution_facts.expected_tick = request.expected_tick;
        execution_facts.diagnostic_solver = true;
        return execute_window_render(
            source, target, needs, facts, route, execution_facts, window_state, error);
    }
#endif

    void Instance::release() noexcept {
        m_impl.reset();
    }

    void Instance::abandon() noexcept {
        if (!m_impl) return;
        auto &instance = *m_impl;
        instance.gpu.armed = false;
        if (instance.capture_lane) {
            instance.capture_lane->gpu.abandon();
            instance.capture_lane.reset();
        }
        // Per-instance teardown only: shared owner resources are retired by the owner itself.
        instance.gpu.abandon();
        m_impl.reset();
    }

    const Statistics &Instance::statistics() const noexcept {
        return m_impl ? m_impl->stats : EMPTY_STATS;
    }
    void Instance::profile_wasm(bool enabled) noexcept {
        if (m_impl && m_impl->guest.state) m_impl->guest.profile_enabled = enabled;
    }
    wasm::ExecutionStatistics Instance::wasm_statistics() const noexcept {
        return m_impl && m_impl->guest.state ? m_impl->guest.execution_stats
                                             : wasm::ExecutionStatistics{};
    }
    compute::Statistics Instance::compute_statistics() const noexcept {
        return m_impl ? m_impl->gpu.compute_stats : compute::Statistics{};
    }
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
    std::uint64_t Instance::benchmark_cpu_dispatches() const noexcept {
        return m_impl && m_impl->benchmark_cpu ? m_impl->benchmark_cpu->iterations() : 0;
    }
#endif
}  // namespace hyprimate::shader

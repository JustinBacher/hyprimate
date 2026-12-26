#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <hyprland/src/config/ConfigValue.hpp>

#include "compositors/hyprland/workspace/WorkspaceCaptureViews.hpp"
#include "compositors/hyprland/workspace/WorkspacePresentationPass.hpp"

using workspace_animation_detail::Clock;
using workspace_animation_detail::debug_pass_enabled;
using workspace_animation_detail::Direction;
using workspace_animation_detail::PreviewDrawAccess;
using workspace_animation_detail::same_output_submission;
using workspace_animation_detail::stack_view_capture;
using workspace_animation_detail::TurnKind;
using workspace_animation_detail::view_generation;
using workspace_animation_detail::workspace_on_output;
using workspace_animation_detail::workspace_output_context;
using WorkspaceHookBridge = hyprimate::workspace::WorkspaceHookBridge;

namespace workspace_animation_detail {

    bool workspace_on_output(const PHLWORKSPACE &workspace, const PHLMONITOR &monitor) {
        return workspace && workspace->m_monitor.lock() == monitor;
    }

    bool workspace_output_context(const Render::CRenderContext &ctx, const PHLMONITOR &monitor) {
        if (!monitor || !ctx.active() || ctx.m_mode != Render::RENDER_MODE_NORMAL ||
            ctx.m_data.pMonitor.lock() != monitor || !ctx.m_data.currentFB || !ctx.m_data.outFB ||
            ctx.m_data.currentFB->m_size != monitor->m_transformedSize)
            return false;
        const auto scene = ctx.m_data.currentFB->imageDescription();
        const auto expected = monitor->workBufferImageDescription();
        return scene && expected && scene->value() == expected->value();
    }

    bool debug_pass_enabled() {
        static const auto DEBUG_PASS = CConfigValue<Config::INTEGER>("debug:pass");
        return *DEBUG_PASS != 0;
    }

    bool same_ticket(const hyprimate::workspace::TurnTicket &left,
        const hyprimate::workspace::TurnTicket &right) {
        return left.ticket == right.ticket && left.revision == right.revision;
    }

    bool same_output_submission(const CWorkspaceAnimation::Impl *owner,
        Render::CRenderContext &ctx,
        const PHLMONITOR &monitor,
        std::uint64_t serial,
        const Render::CRenderPass *expected_pass) {
        if (owner == nullptr) {
            return false;
        }
        const auto &s = owner->m_output_submission;
        return serial && s.serial == serial && s.context == &ctx && s.monitor.lock() == monitor &&
               monitor && monitor->m_enabled && monitor->m_output == s.output.lock() &&
               ctx.m_currentBuffer && ctx.m_currentBuffer == s.buffer.lock() &&
               ctx.m_currentRenderbuffer && ctx.m_currentRenderbuffer == s.renderbuffer.lock() &&
               ctx.m_data.mainFB && ctx.m_data.mainFB == s.work.lock() &&
               ctx.m_data.currentFB == s.work.lock() && ctx.m_data.outFB == s.out.lock() &&
               &Render::IHyprRenderer::currentPass(ctx) ==
                   (expected_pass ? expected_pass : &ctx.m_pass) &&
               workspace_output_context(ctx, monitor);
    }

    hyprimate::workspace::WorkspaceViewGeneration view_generation(
        const hyprimate::workspace::WorkspaceCapture &capture) {
        return {.receipt = capture.shader_receipt,
            .identity = capture.identity,
            .endpoint = capture.endpoint};
    }

    hyprimate::workspace::WorkspaceCapture stack_view_capture(
        const hyprimate::workspace::WorkspaceCapture &current,
        const CWorkspaceAnimation::Impl::MonitorState::CaptureBlend &blend,
        float mix) {
        auto result = current;
        result.previous = blend.stale;
        result.live_mix = mix;
        return result;
    }

}  // namespace workspace_animation_detail

namespace {

    CWorkspaceAnimation::Impl *active() {
        return WorkspaceHookBridge::active<CWorkspaceAnimation::Impl>();
    }

    // Capture boundaries reset only alpha to record foreground coverage for
    // built-in styles. RGB already contains the complete scene, including each
    // endpoint's own wallpaper. Expose that RGB as opaque to both raw and helper
    // shader samplers without copying pixels or discarding fallback coverage.
    class OpaqueEndpointSamples {
      public:
        explicit OpaqueEndpointSamples(std::array<GLuint, 2> textures) : m_textures(textures) {
            with_bound_textures([&](std::size_t index) {
                glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, &m_alpha[index]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
            });
        }
        ~OpaqueEndpointSamples() {
            with_bound_textures([&](std::size_t index) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, m_alpha[index]);
            });
        }
        OpaqueEndpointSamples(const OpaqueEndpointSamples &) = delete;
        OpaqueEndpointSamples &operator=(const OpaqueEndpointSamples &) = delete;

      private:
        void with_bound_textures(const auto &operation) const {
            GLint previous = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
            for (std::size_t index = 0; index < m_textures.size(); ++index) {
                glBindTexture(GL_TEXTURE_2D, m_textures[index]);
                operation(index);
            }
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
        }

        std::array<GLuint, 2> m_textures;
        std::array<GLint, 2> m_alpha{};
    };

    template <class Context>
    bool pass_list_context(const Context &ctx) {
        // Newer compositors can route pass elements into a collecting window
        // group even when currentPass() points at our local pass.
        if constexpr (requires { ctx.m_compositionGroup; }) {
            if (ctx.m_compositionGroup != 0) return false;
        }
        return true;
    }

    template <class Context>
    bool live_layer_context(const Context &ctx) {
        return pass_list_context(ctx) && ctx.m_backdropCaptures.empty() &&
               !ctx.m_data.renderingTransformedSource && ctx.m_data.renderModif.modifs.empty() &&
               ctx.m_data.clipBox.empty();
    }

    // Pass analysis has already determined native optimized-blur demand when
    // draw runs. Refresh its real compositor cache here, never before the scene
    // texture and never from the preceding frame's wallpaper/HUD.
    class CWorkspaceHudBlurPass final : public IPassElement {
      public:
        using Turn = hyprimate::workspace::WorkspaceTurn;
        CWorkspaceHudBlurPass(const std::shared_ptr<Turn> &turn,
            PHLMONITOR monitor,
            bool invalidate,
            bool *local_preblur = nullptr)
            : m_turn(turn),
              m_monitor(std::move(monitor)),
              m_revision(turn->revision()),
              m_invalidate(invalidate),
              m_local_preblur(local_preblur) {
        }
        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            // Metadata restoration may still run after cancellation, but never after shutdown.
            auto *owner = active();
            if (!owner || ctx.m_data.pMonitor.lock() != m_monitor) {
                return {};
            }
            const auto resources = ctx.sceneResources();
            if (m_invalidate) {
                // completePreBlur clears dirty/queued. Invalidate after every
                // HUD reader, so the first ordinary scene regenerates wallpaper
                // blur rather than reusing planetary pixels.
                if (resources) {
                    resources->setBlurDirty(true);
                    resources->setBlurQueued(true);
                } else {
                    ctx.m_data.pMonitor->m_blurFBDirty = true;
                    ctx.m_data.pMonitor->m_blurFBShouldRender = true;
                }
                return {};
            }
            const auto ownerPin = owner->shared_from_this();
            const auto turnValue = m_turn.lock();
            if (!turnValue || ownerPin->turn(m_monitor) != turnValue.get() ||
                turnValue->revision() != m_revision || !turnValue->active() ||
                !ownerPin->scene_safe() || !ownerPin->hud_safe(m_monitor) ||
                ctx.m_data.pMonitor.lock() != m_monitor ||
                !Turn::queue_context({.monitor = true,
                    .capture_depth = ownerPin->m_capture_activity.depth(),
                    .capture = ctx.m_renderingCapture,
                    .snapshot = ctx.m_renderingSnapshot,
                    .read_only = ctx.readOnlyEffects()})) {
                return {};
            }
            const bool queued =
                resources ? resources->blurQueued() : ctx.m_data.pMonitor->m_blurFBShouldRender;
            if (queued) {
                const CRegion damage{CBox{{}, ctx.m_data.pMonitor->m_transformedSize}};
                g_pHyprRenderer->preBlurForCurrentMonitor(ctx, damage);
                if (m_local_preblur &&
                    !(resources ? resources->blurQueued() : m_monitor->m_blurFBShouldRender)) {
                    *m_local_preblur = true;
                }
            }
            return {};
        }
        bool needsLiveBlur(Render::CRenderContext & /*ctx*/) override {
            return false;
        }
        bool needsPrecomputeBlur(Render::CRenderContext & /*ctx*/) override {
            return false;
        }
        bool undiscardable(Render::CRenderContext & /*ctx*/) override {
            return true;
        }
        bool disableSimplification(Render::CRenderContext & /*ctx*/) override {
            return true;
        }
        bool requiresFullDamage(Render::CRenderContext & /*ctx*/) override {
            return true;
        }
        const char *passName() override {
            return hyprimate::workspace::WORKSPACE_NATIVE_HUD_BLUR_PASS_NAME;
        }
        ePassElementType type() override {
            return EK_CUSTOM;
        }

      private:
        std::weak_ptr<Turn> m_turn;
        PHLMONITOR m_monitor;
        std::uint64_t m_revision;
        bool m_invalidate;
        bool *m_local_preblur;
    };

    class CWorkspacePresentationPass final : public IPassElement {
      public:
        CWorkspacePresentationPass(hyprimate::workspace::TurnTicket ticket,
            std::uint64_t output_serial,
            Render::CRenderContext &ctx,
            PHLMONITOR monitor,
            const std::shared_ptr<hyprimate::workspace::WorkspaceTurn> &turn,
            const std::shared_ptr<CWorkspaceAnimation::Impl::MonitorState> &entry,
            const Time::steady_tp &now,
            bool live_layers,
            hyprimate::workspace::WorkspaceFrame frame,
            bool matching_wallpaper,
            CWorkspaceAnimation::Impl::FrameFeedback feedback,
            hyprimate::perf::Key key)
            : m_ticket(ticket),
              m_output_serial(output_serial),
              m_monitor(std::move(monitor)),
              m_output(m_monitor->m_output),
              m_context(&ctx),
              m_current_fb(ctx.m_data.currentFB),
              m_out_fb(ctx.m_data.outFB),
              m_owner(entry->port.owner->weak_from_this()),
              m_turn(turn),
              m_entry(entry),
              m_revision(turn->revision()),
              m_lifecycle(entry->port.owner->m_lifecycle),
              m_composition(entry->port.owner->composition_id(m_monitor)),
              m_now(now),
              m_profile(entry->port.owner->m_effect_config.policy.capture_profile),
              m_live_layers(live_layers),
              m_frame(std::move(frame)),
              m_matching_wallpaper(matching_wallpaper),
              m_feedback(std::move(feedback)),
              m_key(key) {
        }

        // The factory calls this before adding anything to the native pass list.
        // A failed or superseded private submission leaves the stock scene available.
        bool prepare(Render::CRenderContext &ctx) {
            if (m_profile == Profile::Legacy) return true;
            const auto owner = pin_owner();
            const auto entry = m_entry.lock();
            if (!owner || !entry || owner->m_capture_activity.leased()) return false;
            const auto leaseValue = owner->m_capture_activity.lease();
            const auto turn = m_turn.lock();
            const auto authorized = [&] {
                return turn && current_turn(ctx, *owner, true) == turn.get() &&
                       authored_current(ctx, *owner, *entry, *turn, true);
            };
            if (!authorized()) return false;
            const auto sample = turn->queued_sample(m_ticket);
            const auto texture = private_texture(ctx);
            if (!sample || !texture) return false;
            const auto name = texture->m_texID;
            if (!render_private(ctx, *owner, *entry, *sample, authorized) || !authorized() ||
                turn->queued_sample(m_ticket) != sample || private_texture(ctx) != texture ||
                texture->m_texID != name) {
                return false;
            }
            m_prepared_sample = sample;
            m_private_texture = texture;
            m_private_texture_id = name;
            return true;
        }

        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            const auto ownerPin = pin_owner();
            const auto entry = m_entry.lock();
            const auto current = [&]() -> Turn * {
                return ownerPin ? current_turn(ctx, *ownerPin, false) : nullptr;
            };
            const auto effect = [&](const Turn::PresentationSample &sample,
                                    std::function_ref<bool()> may_present) {
                auto *turn = current();
                if (!turn || !entry || !entry->effect_program || entry->effect_declined ||
                    ownerPin->state(m_monitor) != entry.get() ||
                    ownerPin->m_effect_config.policy.capture_profile != m_profile ||
                    hyprimate::shader::scene_workspace_capture(*entry->effect_program).profile !=
                        m_profile) {
                    return false;
                }
                if (m_profile == Profile::Legacy) {
                    return draw_legacy(ctx, *entry, sample, may_present);
                }
                const auto authorized = [&] {
                    return authored_current(ctx, *ownerPin, *entry, *turn, false);
                };
                if (!m_prepared_sample || *m_prepared_sample != sample || !may_present() ||
                    !authorized() || private_texture(ctx) != m_private_texture ||
                    m_private_texture->m_texID != m_private_texture_id) {
                    return false;
                }
                {
                    const hyprimate::workspace::ProfileCpuScope cpu{
                        m_key, hyprimate::perf::Phase::Draw};
                    const hyprimate::perf::GpuScope gpu{m_key};
                    CTexPassElement::SRenderData data;
                    data.tex = m_private_texture;
                    data.box = {
                        0, 0, m_monitor->m_transformedSize.x, m_monitor->m_transformedSize.y};
                    g_pHyprRenderer->draw(ctx, data, ctx.m_data.damage);
                }
                if (authorized()) publish_authored(*entry, *turn, sample, authorized);
                return true;
            };
            const auto result = Turn::draw_queued(m_ticket, current, effect);
            if (result == Turn::Presentation::Displayed ||
                result == Turn::Presentation::FirstDisplay) {
                if (m_live_layers) {
                    replay_live_layers(ctx, *ownerPin);
                }
                if (ownerPin && hyprimate::perf::enabled()) {
                    const auto monitor =
                        hyprimate::perf::monitor_identity(ownerPin->m_window_port, m_monitor);
                    if (monitor != 0) {
                        hyprimate::perf::touch(EFFECT_PROFILE, monitor);
                    }
                }
            }
            if (result == Turn::Presentation::FirstDisplay) {
                LOG(Log::DEBUG,
                    "[hyprimate] workspace presented monitor={} source={} destination={} "
                    "style=shader",
                    m_monitor->m_name,
                    m_frame.source.identity,
                    m_frame.destination.identity);
                if (ownerPin && active() == ownerPin.get() &&
                    ownerPin->m_lifecycle == m_lifecycle) {
                    if (auto *state = ownerPin->state(m_monitor)) {
                        state->last = Clock::now();
                        state->completed_render_time = 0.0;
                    }
                }
            } else if (result == Turn::Presentation::Cancelled ||
                       result == Turn::Presentation::Skipped) {
                // Authored render faults never queue this pass. Legacy draws and
                // revalidation after stock suppression can still fail here. Clear
                // only while this pass owns the replacement.
                if (ownerPin &&
                    same_output_submission(ownerPin.get(), ctx, m_monitor, m_output_serial) &&
                    ownerPin->m_output_submission.authority.owns(m_ticket))
                    g_pHyprRenderer->draw(ctx,
                        CClearPassElement::SClearData{CHyprColor(0, 0, 0, 1)},
                        ctx.m_data.damage);
                if (result == Turn::Presentation::Cancelled && ownerPin &&
                    active() == ownerPin.get() && ownerPin->m_lifecycle == m_lifecycle) {
                    if (const auto *turn = ownerPin->turn(m_monitor); turn && !turn->active()) {
                        ownerPin->erase_state(m_monitor);
                    }
                }
            }
            return {};
        }
        bool needsLiveBlur(Render::CRenderContext & /*ctx*/) override {
            return false;
        }
        bool needsPrecomputeBlur(Render::CRenderContext & /*ctx*/) override {
            return false;
        }
        bool undiscardable(Render::CRenderContext & /*ctx*/) override {
            return true;
        }
        bool disableSimplification(Render::CRenderContext &ctx) override {
            const auto ownerPin = pin_owner();
            return ownerPin && m_live_layers &&
                   same_output_submission(ownerPin.get(), ctx, m_monitor, m_output_serial) &&
                   ownerPin->m_output_submission.authority.owns(m_ticket);
        }
        bool requiresFullDamage(Render::CRenderContext &ctx) override {
            const auto ownerPin = pin_owner();
            return ownerPin &&
                   same_output_submission(ownerPin.get(), ctx, m_monitor, m_output_serial) &&
                   ownerPin->m_output_submission.authority.owns(m_ticket);
        }
        const char *passName() override {
            return hyprimate::workspace::WORKSPACE_PRESENTATION_PASS_NAME;
        }
        ePassElementType type() override {
            return EK_CUSTOM;
        }

      private:
        using Turn = hyprimate::workspace::WorkspaceTurn;
        using Owner = CWorkspaceAnimation::Impl;
        using Entry = Owner::MonitorState;
        using Profile = hyprimate::shader::WorkspaceCaptureProfile;

        std::shared_ptr<CWorkspaceAnimation::Impl> pin_owner() const {
            auto owner = m_owner.lock();
            if (!owner || active() != owner.get() || owner->m_lifecycle != m_lifecycle) {
                return nullptr;
            }
            return owner;
        }

        Turn *current_turn(Render::CRenderContext &ctx, Owner &owner, bool staging) const {
            const auto &submission = owner.m_output_submission;
            auto *turn = owner.turn(m_monitor);
            if (active() != &owner || owner.m_lifecycle != m_lifecycle || !turn ||
                m_turn.lock().get() != turn || turn->revision() != m_revision ||
                !same_output_submission(&owner, ctx, m_monitor, m_output_serial) ||
                submission.authority.native() ||
                (staging ? submission.authority.has_replacement()
                         : !submission.authority.owns(m_ticket)) ||
                !Turn::queue_context({.monitor = ctx.m_data.pMonitor.lock() == m_monitor,
                    .capture_depth = owner.m_capture_activity.depth(),
                    .capture = ctx.m_renderingCapture,
                    .snapshot = ctx.m_renderingSnapshot,
                    .read_only = ctx.readOnlyEffects()})) {
                return nullptr;
            }
            return turn;
        }

        bool authored_current(Render::CRenderContext &ctx,
            Owner &owner,
            const Entry &entry,
            const Turn &turn,
            bool staging) const {
            if (!owner.scene_safe() || (owner.replays_layers() && !owner.hud_safe(m_monitor)) ||
                current_turn(ctx, owner, staging) != &turn || !turn.drawable() ||
                owner.state(m_monitor) != &entry ||
                owner.m_effect_config.policy.capture_profile != m_profile ||
                owner.m_effect_config.policy.live_layers != m_live_layers ||
                !entry.effect_program || entry.effect_declined ||
                hyprimate::shader::scene_workspace_capture(*entry.effect_program).profile !=
                    m_profile ||
                m_monitor->m_output != m_output || &ctx != m_context ||
                ctx.m_data.currentFB != m_current_fb || ctx.m_data.outFB != m_out_fb ||
                owner.composition_id(m_monitor) != m_composition ||
                !owner.capture_signature_matches(entry, m_monitor) ||
                !owner.authored_endpoints_current(entry, m_monitor, turn) ||
                !owner.burn_window_planes_allowed(m_monitor) || !g_pHyprRenderer ||
                !g_pHyprRenderer->glBackend() || !pass_list_context(ctx) ||
                (m_live_layers && (debug_pass_enabled() || !live_layer_context(ctx))) ||
                entry.presentation != m_frame.presentation ||
                entry.source_frame.composite != entry.source ||
                entry.destination_frame.composite != entry.destination) {
                return false;
            }
            const auto exact = [&](const auto &capture, const auto &stamp, const auto &role) {
                return capture.shader_receipt && capture.shader_receipt == stamp.shader_receipt &&
                       capture.identity == role.identity && stamp.identity == role.identity &&
                       capture.endpoint == stamp.endpoint && capture.endpoint.owner == role.owner;
            };
            const auto matches = [](const auto &current, const auto &blend, const auto &stamp) {
                const auto old = blend.stale ? view_generation(*blend.stale)
                                             : hyprimate::workspace::WorkspaceViewGeneration{};
                return view_generation(current) == stamp.current && old == stamp.previous &&
                       std::isfinite(stamp.mix) && stamp.mix >= 0.F && stamp.mix <= 1.F &&
                       (blend.stale || stamp.mix == 1.F);
            };
            return exact(entry.source_frame, m_frame.source, turn.source()) &&
                   exact(entry.destination_frame, m_frame.destination, turn.destination()) &&
                   (m_profile != Profile::SceneStack ||
                       (matches(entry.source_frame, entry.source_blend, m_frame.source_view) &&
                           matches(entry.destination_frame,
                               entry.destination_blend,
                               m_frame.destination_view))) &&
                   (!owner.m_effect_config.policy.item_scene ||
                       !owner.m_style_capabilities.scene.uses_previews ||
                       (m_frame.neighbors && m_frame.neighbors == entry.neighbors &&
                           turn.previews_current(owner.m_inventory_revision,
                               [&](hyprimate::workspace::WorkspaceAssociation workspace,
                                   std::uint64_t owner_id) {
                                   return owner.owns_workspace(workspace, owner_id);
                               })));
        }

        static GLuint texture_name(const SP<Render::IFramebuffer> &fb) {
            const auto texture = fb ? fb->getTexture() : nullptr;
            return texture ? texture->m_texID : 0U;
        }

        SP<Render::ITexture> private_texture(const Render::CRenderContext &ctx) const {
            const auto &fb = m_frame.presentation;
            if (!hyprimate::gl::native_current(fb) || !fb->isAllocated() ||
                fb->m_size != m_monitor->m_transformedSize || fb->getMirrorTexture() ||
                fb == ctx.m_data.currentFB || fb == ctx.m_data.outFB) {
                return {};
            }
            // NOLINTNEXTLINE(misc-const-correctness): moved from below
            auto texture = fb->getTexture();
            if (!texture || !texture->m_texID ||
                texture->m_texID == texture_name(ctx.m_data.currentFB) ||
                texture->m_texID == texture_name(ctx.m_data.outFB)) {
                return {};
            }
            return texture;
        }

        bool render_private(Render::CRenderContext &ctx,
            Owner &owner,
            Entry &entry,
            const Turn::PresentationSample &sample,
            std::function_ref<bool()> authorized) const {
            using hyprimate::shader::workspace_view_index;
            using hyprimate::shader::WorkspaceView;
            auto source_view = entry.source_frame;
            auto destination_view = entry.destination_frame;
            if (m_profile == Profile::SceneStack) {
                source_view = stack_view_capture(
                    entry.source_frame, entry.source_blend, m_frame.source_view.mix);
                destination_view = stack_view_capture(
                    entry.destination_frame, entry.destination_blend, m_frame.destination_view.mix);
                if (owner.m_effect_config.policy.item_scene &&
                    (!owner.prepare_frame(
                         entry, TurnKind::SourceIsolated, source_view, m_frame.source_view.mix) ||
                        !owner.prepare_frame(entry,
                            TurnKind::DestinationLive,
                            destination_view,
                            m_frame.destination_view.mix))) {
                    return false;
                }
            }
            const auto lease = [&] {
                return hyprimate::workspace::lease_workspace_views(source_view,
                    destination_view,
                    entry.presentation,
                    m_monitor->m_transformedSize,
                    m_profile,
                    ctx.m_data.outFB,
                    ctx.m_data.currentFB,
                    owner.m_effect_config.policy.item_scene);
            };
            const auto views = lease();
            if (!views) return false;
            const hyprimate::workspace::ProfileCpuScope cpu{
                EFFECT_PROFILE, hyprimate::perf::Phase::Draw};
            const hyprimate::workspace::ProfileAttribution attribution{EFFECT_PROFILE};
            const hyprimate::perf::GpuScope gpu{EFFECT_PROFILE};
            const auto effect = prepare_effect(entry, sample);
            if (!effect) return false;
            std::string error;
            bool drawn = false;
            if (m_profile == Profile::Composite) {
                const OpaqueEndpointSamples endpoints{
                    {(*views)[workspace_view_index(false, WorkspaceView::Composite)],
                        (*views)[workspace_view_index(true, WorkspaceView::Composite)]}};
                drawn = effect->render_workspace(ctx, *views, entry.presentation, error);
            } else if (m_profile == Profile::SceneStack) {
                const hyprimate::shader::WorkspaceSceneInputs *scene = nullptr;
                if (owner.m_effect_config.policy.item_scene) {
                    hyprimate::workspace::WorkspaceFrame scene_frame{.source = source_view,
                        .destination = destination_view,
                        .presentation = entry.presentation,
                        .neighbors = m_frame.neighbors,
                        .native_hud = m_live_layers,
                        .source_view = {},
                        .destination_view = {}};
                    if (!scene_frame.presentation || scene_frame.presentation->m_size.y <= 0)
                        return false;
                    const GLuint output = texture_name(scene_frame.presentation);
                    if (!output) return false;
                    const double aspect =
                        scene_frame.presentation->m_size.x / scene_frame.presentation->m_size.y;
                    const GLuint liveOutput = texture_name(ctx.m_data.outFB);
                    const GLuint liveCurrent = texture_name(ctx.m_data.currentFB);
                    // Non-exportable or feedback textures (mirrors, non-normal transforms, or
                    // textures that alias the scene output or live buffers) return zero.
                    const auto texture = [&](const SP<Render::IFramebuffer> &image) -> GLuint {
                        if (!image) return 0;
                        const auto tex = image->getTexture();
                        if (!image->isAllocated() || !hyprimate::gl::native_current(image) ||
                            image->getMirrorTexture() || !tex || !tex->m_texID ||
                            tex->m_type != Render::TEXTURE_RGBA ||
                            tex->m_transform != HYPRUTILS_TRANSFORM_NORMAL ||
                            tex->m_texID == output || tex->m_texID == liveOutput ||
                            tex->m_texID == liveCurrent)
                            return 0;
                        return tex->m_texID;
                    };
                    bool prepared = false;
                    owner.m_styles.for_each([&]<class Style>(const auto &resources) {
                        if (Style::KIND != owner.m_style_kind) return;
                        if constexpr (requires {
                                          Style::prepare_package_scene(resources,
                                              entry.package_scene,
                                              scene_frame,
                                              sample.progress,
                                              aspect,
                                              texture);
                                      }) {
                            prepared = Style::prepare_package_scene(resources,
                                entry.package_scene,
                                scene_frame,
                                sample.progress,
                                aspect,
                                texture);
                        }
                    });
                    if (!prepared || !authorized()) return false;
                    scene = &entry.package_scene.inputs;
                }
                drawn = effect->render_workspace(ctx,
                    *views,
                    entry.presentation,
                    error,
                    {m_frame.source_view.mix, m_frame.destination_view.mix},
                    m_matching_wallpaper,
                    scene);
            } else {
                drawn = effect->render_workspace(ctx, *views, entry.presentation, error);
            }
            if (!drawn) {
                shader_declined(error);
                return false;
            }
            return authorized() && lease() == views;
        }

        hyprimate::shader::SceneShader *prepare_effect(
            Entry &entry, const Turn::PresentationSample &sample) const {
            if (entry.effect_generation != sample.generation) {
                entry.effect_generation = sample.generation;
                entry.effect_seed = m_ticket.ticket;
                entry.effect =
                    std::make_unique<hyprimate::shader::SceneShader>(entry.effect_program);
            }
            if (!entry.effect) return nullptr;
            auto frame = hyprimate::shader::Frame{.tick = sample.tick,
                .seed = entry.effect_seed,
                .event = hyprimate::shader::Event::Workspace,
                .progress = static_cast<float>(sample.progress),
                .elapsed = static_cast<float>(sample.elapsed),
                .delta = static_cast<float>(sample.delta),
                .duration = static_cast<float>(sample.duration),
                .width = static_cast<float>(m_monitor->m_size.x),
                .height = static_cast<float>(m_monitor->m_size.y),
                .scale = static_cast<float>(m_monitor->m_scale)};
            frame.direction = sample.direction == Direction::Forward ? 1.F : -1.F;
            entry.effect->advance(frame);
            return entry.effect.get();
        }

        void shader_declined(const std::string &error) const {
            LOG(Log::DEBUG,
                "[hyprimate] workspace shader declined monitor={}: {}",
                m_monitor->m_name,
                error);
        }

        bool draw_legacy(Render::CRenderContext &ctx,
            Entry &entry,
            const Turn::PresentationSample &sample,
            std::function_ref<bool()> may_present) const {
            entry.effect_declined = true;
            const auto &source = m_frame.source.composite;
            const auto &destination = m_frame.destination.composite;
            if (m_frame.source.identity != m_frame.source.endpoint.identity ||
                m_frame.destination.identity != m_frame.destination.endpoint.identity || !source ||
                !destination || source != entry.source || destination != entry.destination ||
                source == destination || !m_frame.source.shader_readable ||
                !m_frame.destination.shader_readable || !hyprimate::gl::native_current(source) ||
                !hyprimate::gl::native_current(destination)) {
                return false;
            }
            const auto src = source->getTexture(), dst = destination->getTexture();
            if (!src || !dst || src->m_type != Render::TEXTURE_RGBA ||
                dst->m_type != Render::TEXTURE_RGBA || !src->m_texID || !dst->m_texID ||
                src->m_texID == dst->m_texID) {
                return false;
            }
            const hyprimate::workspace::ProfileCpuScope cpu{
                EFFECT_PROFILE, hyprimate::perf::Phase::Draw};
            const hyprimate::workspace::ProfileAttribution attribution{EFFECT_PROFILE};
            const hyprimate::perf::GpuScope gpu{EFFECT_PROFILE};
            const auto effectValue = prepare_effect(entry, sample);
            if (!effectValue || !may_present()) return false;
            std::string error;
            const bool drawn = [&] {
                const OpaqueEndpointSamples endpoints{{src->m_texID, dst->m_texID}};
                return effectValue->draw(ctx, source, destination, error);
            }();
            if (!drawn) {
                entry.effect.reset();
                shader_declined(error);
                return false;
            }
            entry.effect_declined = false;
            return true;
        }

        void publish_authored(Entry &entry,
            Turn &turn,
            const Turn::PresentationSample &sample,
            std::function_ref<bool()> authorized) const {
            if (m_profile == Profile::SceneStack) {
                const auto publishHistory = [&](TurnKind kind, auto &blend) {
                    if (blend.stale && !blend.published) {
                        blend.published = true;
                        turn.start_presented_blend(kind);
                    }
                };
                publishHistory(TurnKind::SourceIsolated, entry.source_blend);
                publishHistory(TurnKind::DestinationLive, entry.destination_blend);
                if (hyprimate::perf::enabled()) {
                    const auto monotonicNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now().time_since_epoch())
                                                 .count();
                    LOG(Log::DEBUG,
                        "[hyprimate] workspace scene_stack presented monitor={} "
                        "generation={} "
                        "progress={} direction={} source={} destination={} "
                        "source_receipt={} "
                        "destination_receipt={} source_previous={} destination_previous={} "
                        "source_mix={} destination_mix={} monotonic_ns={}",
                        m_monitor->m_name,
                        sample.generation,
                        sample.progress,
                        sample.direction == Direction::Forward ? 1 : -1,
                        m_frame.source.identity,
                        m_frame.destination.identity,
                        m_frame.source_view.current.receipt,
                        m_frame.destination_view.current.receipt,
                        m_frame.source_view.previous.receipt,
                        m_frame.destination_view.previous.receipt,
                        m_frame.source_view.mix,
                        m_frame.destination_view.mix,
                        monotonicNs);
                }
            }
            if (authorized()) {
                const auto nowValue = Time::steadyNow();
                const auto send = [&](const PHLWORKSPACE &workspace,
                                      const PHLWORKSPACEREF &captured) {
                    if (workspace && workspace != captured.lock() &&
                        workspace_on_output(workspace, m_monitor) && authorized())
                        g_pHyprRenderer->sendFrameEventsToWorkspace(m_monitor, workspace, nowValue);
                };
                // This also paces a queued third workspace. A successful
                // capture already delivered feedback to its own clients.
                send(m_monitor->m_activeWorkspace, m_feedback.normal);
                send(m_monitor->m_activeSpecialWorkspace, m_feedback.special);
            }
        }

        void replay_live_layers(Render::CRenderContext &ctx, CWorkspaceAnimation::Impl &manager) {
            const auto turnValue = m_turn.lock();
            const auto entry = m_entry.lock();
            auto *owner = &manager;
            if (!turnValue || !entry || !g_pHyprRenderer || !g_pHyprRenderer->glBackend() ||
                !live_layer_context(ctx)) {
                return;
            }
            Render::CRenderPass layers;
            const auto authorized = [&](const Render::CRenderPass *pass) {
                return active() == owner && owner->m_lifecycle == m_lifecycle &&
                       owner->m_effect_config.policy.live_layers &&
                       owner->state(m_monitor) == entry.get() &&
                       owner->turn(m_monitor) == turnValue.get() &&
                       turnValue->revision() == m_revision && turnValue->active() &&
                       owner->composition_id(m_monitor) == m_composition && !debug_pass_enabled() &&
                       same_output_submission(owner, ctx, m_monitor, m_output_serial, pass) &&
                       owner->m_output_submission.authority.owns(m_ticket) && &ctx == m_context &&
                       m_monitor->m_output == m_output &&
                       owner->capture_signature_matches(*entry, m_monitor) &&
                       owner->burn_window_planes_allowed(m_monitor) && owner->scene_safe() &&
                       owner->hud_safe(m_monitor) && live_layer_context(ctx) &&
                       owner->authored_endpoints_current(*entry, m_monitor, *turnValue) &&
                       entry->source_frame.shader_receipt == m_frame.source.shader_receipt &&
                       entry->destination_frame.shader_receipt ==
                           m_frame.destination.shader_receipt &&
                       Turn::queue_context({.monitor = ctx.m_data.pMonitor.lock() == m_monitor,
                           .capture_depth = owner->m_capture_activity.depth(),
                           .capture = ctx.m_renderingCapture,
                           .snapshot = ctx.m_renderingSnapshot,
                           .read_only = ctx.readOnlyEffects()});
            };
            if (!authorized(nullptr)) return;
            bool local_preblur = false;
            const auto resources = ctx.sceneResources();
            const bool outerBlurQueued =
                resources ? resources->blurQueued() : m_monitor->m_blurFBShouldRender;
            const auto invalidate = hyprimate::workspace::CallbackExit{[&]() noexcept {
                if (local_preblur) {
                    // A local preblur replaced the shared cache with animated pixels.
                    if (resources) {
                        resources->setBlurDirty(true);
                    } else {
                        m_monitor->m_blurFBDirty = true;
                    }
                }
                // The nested pass analyzes only its layer subset; retain the outer pass's queue.
                if (resources) {
                    resources->setBlurQueued(outerBlurQueued);
                } else {
                    m_monitor->m_blurFBShouldRender = outerBlurQueued;
                }
            }};
            {
                const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
                const auto stateValue = ctx.saveDrawState();
                const auto backend = g_pHyprRenderer->glBackend();
                const bool blendValue = backend->blendEnabled();
                const auto restoreBlend = hyprimate::workspace::CallbackExit{
                    [&]() noexcept { backend->blend(blendValue); }};
                const auto redirect = Render::IHyprRenderer::redirectPass(ctx, &layers);
                const auto replay = [&](const PHLLSREF &weak, bool popup) {
                    if (!authorized(&layers)) return;
                    if (const auto surface = weak.lock()) {
                        ((*g_pHyprRenderer).*PreviewDrawAccess::LAYER)(
                            ctx, surface, m_monitor, m_now, popup, false, false);
                    }
                };
                turnValue->replay_hud([&](hyprimate::workspace::HudReplay step) {
                    using hyprimate::workspace::HudReplay;
                    if (!authorized(&layers)) return;
                    if (step == HudReplay::Blur) {
                        Render::IHyprRenderer::addPassElement(ctx,
                            hyprimate::workspace::make_workspace_hud_blur_pass(
                                turnValue, m_monitor, false, &local_preblur));
                    } else if (step == HudReplay::RestoreBlur) {
                        return;
                    } else if (step == HudReplay::Popups) {
                        const auto snapshotValue = m_monitor->m_layerSurfaceLayers;
                        for (const auto &list : snapshotValue)
                            for (const auto &layer : list) replay(layer, true);
                    } else {
                        const auto layerValue =
                            step == HudReplay::Bottom ? ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM
                            : step == HudReplay::Top  ? ZWLR_LAYER_SHELL_V1_LAYER_TOP
                                                      : ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
                        const auto snapshotValue = m_monitor->m_layerSurfaceLayers[layerValue];
                        for (const auto &surface : snapshotValue) replay(surface, false);
                    }
                });
                if (authorized(&layers)) {
                    const CRegion damage{CBox{{}, m_monitor->m_transformedSize}};
                    layers.render(ctx, damage);
                }
            }
        }
        static constexpr hyprimate::perf::Key EFFECT_PROFILE{
            hyprimate::perf::Domain::Workspace, "shader", "transition"};
        hyprimate::workspace::TurnTicket m_ticket;
        std::uint64_t m_output_serial;
        PHLMONITOR m_monitor;
        SP<Aquamarine::IOutput> m_output;
        Render::CRenderContext *m_context;
        SP<Render::IFramebuffer> m_current_fb;
        SP<Render::IFramebuffer> m_out_fb;
        std::weak_ptr<CWorkspaceAnimation::Impl> m_owner;
        std::weak_ptr<Turn> m_turn;
        std::weak_ptr<CWorkspaceAnimation::Impl::MonitorState> m_entry;
        std::uint64_t m_revision;
        std::uint64_t m_lifecycle;
        std::int64_t m_composition;
        Time::steady_tp m_now;
        Profile m_profile;
        bool m_live_layers;
        std::optional<Turn::PresentationSample> m_prepared_sample;
        SP<Render::ITexture> m_private_texture;
        GLuint m_private_texture_id = 0;
        hyprimate::workspace::WorkspaceFrame m_frame;
        bool m_matching_wallpaper;
        CWorkspaceAnimation::Impl::FrameFeedback m_feedback;
        hyprimate::perf::Key m_key;
    };

}  // namespace

namespace hyprimate::workspace {

    UP<IPassElement> make_workspace_presentation_pass(WorkspacePresentationPassParams params) {
        auto pass = makeUnique<CWorkspacePresentationPass>(params.ticket,
            params.output_serial,
            *params.context,
            std::move(params.monitor),
            params.turn,
            params.entry,
            params.now,
            params.live_layers,
            std::move(params.frame),
            params.matching_wallpaper,
            std::move(params.feedback),
            params.key);
        try {
            if (!pass->prepare(*params.context)) return {};
        } catch (...) {
            // Private work may have advanced its effect, but has not submitted output.
            return {};
        }
        return pass;
    }

    UP<IPassElement> make_workspace_hud_blur_pass(const std::shared_ptr<WorkspaceTurn> &turn,
        const PHLMONITOR &monitor,
        bool invalidate,
        bool *local_preblur) {
        return makeUnique<CWorkspaceHudBlurPass>(turn, monitor, invalidate, local_preblur);
    }

}  // namespace hyprimate::workspace

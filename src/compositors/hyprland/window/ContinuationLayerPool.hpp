#pragma once

#include <array>
#include <optional>

#include <hyprland/src/render/gl/GLFramebuffer.hpp>

#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "gl/Storage.hpp"
#include "shader/ContinuationHost.hpp"

namespace hyprimate::hyprland {
    // Owns plugin-created images, never compositor scene or output images. The transport
    // supplies live route authorization and (for promotion) its own commit evidence.
    class ContinuationLayerPool {
      public:
        using Layer = shader::ContinuationLayer;
        using State = shader::ContinuationLayerState;
        using SubmissionWitness = animation::SubmissionWitness;
        using ScopedContinuation = animation::ScopedContinuation;
        using OutputEpoch = animation::OutputEpoch;
        using ScreenRevision = animation::ScreenRevision;

        struct Slot {
            SP<Render::IFramebuffer> image;
            Layer lease{};
            ScopedContinuation scope{};
            OutputEpoch output{};
            bool borrowed = false, rendered = false;
        };
        struct Acquisition {
            Layer layer{};
            const char *failure = nullptr;
            bool allocated = false;
        };

        [[nodiscard]] bool rendering() const noexcept;

        [[nodiscard]] Acquisition acquire(const SubmissionWitness &w,
            const ScopedContinuation &scope,
            ScreenRevision revision,
            std::uint64_t placement,
            std::uint32_t width,
            std::uint32_t height,
            const shader::ContinuationGeometry &geometry,
            const SP<Render::IFramebuffer> &scene) noexcept;

        // Stock establishes the import from the live render route. The fence additionally
        // supplies the exact native renderbuffer identity carried by its submission witness.
        [[nodiscard]] static bool independent_image(Render::CRenderContext &ctx,
            const SP<Render::IFramebuffer> &image,
            std::uintptr_t witnessed_renderbuffer = 0) noexcept;

        // Authorize can synchronously revoke the slot. It always runs before the
        // local storage proof, and on return the original lease and target must match.
        template <class Authorize, class Narrow, class Draw>
        const char *with_target(const SubmissionWitness &w,
            Render::CRenderContext &ctx,
            const Layer &layer,
            std::uintptr_t witnessed_renderbuffer,
            Authorize authorize,
            Narrow narrow_guard,
            Draw draw) noexcept {
            if (m_rendering || layer.state != State::Candidate)
                return "with_layer_target: context or route";
            auto *slot = find(layer);
            if (!slot || slot->output != w.output || slot->borrowed || slot->rendered)
                return "with_layer_target: no matching layer slot";
            const auto scope = slot->scope;
            if (!authorize(scope)) return "with_layer_target: tick or route not current";
            if (!matches(*slot, w.output, layer) || slot->rendered || slot->borrowed)
                return "with_layer_target: no matching layer slot";
            const auto image = slot->image;
            const auto texture = image->getTexture();
            auto *fb = private_storage(image, texture, layer.width, layer.height);
            if (!fb || !independent_image(ctx, image, witnessed_renderbuffer))
                return "with_layer_target: framebuffer aliasing or encoding";
            const GLuint framebuffer = fb->getFBID(), color = texture->m_texID;
            const bool narrow = narrow_guard(scope);
            m_rendering = slot->borrowed = true;
            bool ok = false;
            {
                std::optional<gl::CRawGlBracket<1>> full;
                std::optional<Render::GL::CFramebufferBindingGuard> bindings;
                std::optional<gl::SFramebufferGuardRegistration> deletion;
                const auto bind = [&] {
                    if (narrow)
                        Render::GL::g_pHyprOpenGL->bindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                    else
                        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                };
                if (narrow) {
                    bindings.emplace(g_pHyprRenderer->glBackend());
                    deletion.emplace(
                        Render::GL::g_pHyprOpenGL.get(), [](void *backend, GLuint name) {
                            static_cast<Render::GL::CHyprOpenGLImpl *>(backend)
                                ->onFramebufferDeleted(name);
                        });
                    bind();
                } else {
                    full.emplace(
                        gl::SShadowedState{.viewport_width = static_cast<GLsizei>(layer.width),
                            .viewport_height = static_cast<GLsizei>(layer.height),
                            .framebuffer = framebuffer});
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
                }
                const auto valid_target = [&] {
                    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                           gl::framebuffer_attachment_is(GL_COLOR_ATTACHMENT0, color, GL_TEXTURE) &&
                           gl::framebuffer_has_single_draw_buffer(GL_COLOR_ATTACHMENT0);
                };
                if (valid_target() && draw(*slot,
                                          shader::ContinuationTarget{
                                              framebuffer, color, layer.width, layer.height})) {
                    bind();
                    ok = valid_target();
                }
            }
            // Keep this storage pinned and non-reentrant through the post-route proof.
            const bool intact = ok && authorize(scope) && matches(*slot, w.output, layer) &&
                                slot->image == image && image->getTexture() == texture &&
                                private_storage(image, texture, layer.width, layer.height) == fb &&
                                fb->getFBID() == framebuffer && texture->m_texID == color &&
                                independent_image(ctx, image, witnessed_renderbuffer);
            slot->borrowed = m_rendering = false;
            if (!intact)
                return ok ? "with_layer_target: layer or route changed"
                          : "with_layer_target: render callback failed";
            slot->rendered = true;
            return nullptr;
        }

        [[nodiscard]] const Slot *paint_slot(
            const SubmissionWitness &w, std::uint64_t token, const Layer &layer) const noexcept;

        template <class Authorized>
        bool promote(
            const SubmissionWitness &w, const Layer &layer, Authorized authorized) noexcept {
            auto *slot = find(layer);
            if (layer.state != State::Candidate || !slot || slot->output != w.output ||
                slot->borrowed || !slot->rendered || !authorized(slot->scope))
                return false;
            slot->lease.state = State::Committed;
            return true;
        }

        void release(const Layer &layer) noexcept;
        void retire_scope(const ScopedContinuation &scope) noexcept;
        void discard_output(OutputEpoch epoch) noexcept;

        [[nodiscard]] static bool matches(
            const Slot &slot, OutputEpoch output, const Layer &layer) noexcept;

      private:
        static constexpr std::size_t MAX_LAYERS = 16;
        static constexpr std::uint64_t MAX_LAYER_BYTES = 128ULL * 1024 * 1024;
        std::array<Slot, MAX_LAYERS> m_slots{};
        std::uint64_t m_next_lease = 0;
        bool m_rendering = false;

        [[nodiscard]] Slot *find(const Layer &layer) noexcept;
        static void clear_lease(Slot &slot) noexcept;
        [[nodiscard]] static Render::GL::CGLFramebuffer *private_storage(
            const SP<Render::IFramebuffer> &image,
            const SP<Render::ITexture> &texture,
            std::uint32_t width,
            std::uint32_t height) noexcept;

        static bool same_layer(const Layer &a, const Layer &b) noexcept;
        // Idle storage can be reclaimed across outputs. Leased and borrowed
        // images stay live even if a new request matches their dimensions.
        Slot *available_layer_slot(
            OutputEpoch output, std::uint32_t width, std::uint32_t height) noexcept;
    };
}  // namespace hyprimate::hyprland

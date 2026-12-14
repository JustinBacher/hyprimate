#pragma once

#include <array>
#include <limits>
#include <optional>
#include <utility>

#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/gl/GLRenderbuffer.hpp>

#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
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

        [[nodiscard]] bool rendering() const noexcept {
            return m_rendering;
        }

        [[nodiscard]] Acquisition acquire(const SubmissionWitness &w,
            const ScopedContinuation &scope,
            ScreenRevision revision,
            std::uint64_t placement,
            std::uint32_t width,
            std::uint32_t height,
            const shader::ContinuationGeometry &geometry,
            const SP<Render::IFramebuffer> &scene) noexcept {
            const auto deny = [](const char *failure) { return Acquisition{.failure = failure}; };
            if (m_rendering) return deny("acquire_layer: already rendering a layer");
            const auto generation = scope.key.prepared_generation;
            if (scope.key.output != w.output || !generation || !revision.value || !width || !height)
                return deny("acquire_layer: empty identity");
            if (w.transform != 0) return deny("acquire_layer: transformed output");
            const auto &d = geometry.destination;
            const auto &c = geometry.clip;
            if (width > shader::hyprland::MAX_EDGE || height > shader::hyprland::MAX_EDGE ||
                d.x != c.x || d.y != c.y || d.width != width || d.height != height)
                return deny("acquire_layer: destination geometry");
            if (c.x < 0 || c.y < 0 || !c.width || !c.height || c.width > width ||
                c.height > height || std::uint64_t(c.x) + c.width > w.width ||
                std::uint64_t(c.y) + c.height > w.height)
                return deny("acquire_layer: clip geometry");
            if (geometry.u0 != 0 || geometry.v0 != 0 || geometry.u1 != 1 || geometry.v1 != 1)
                return deny("acquire_layer: uv");
            if (eglGetCurrentContext() == EGL_NO_CONTEXT ||
                eglGetCurrentDisplay() == EGL_NO_DISPLAY)
                return deny("acquire_layer: no current EGL context");
            if (m_next_lease == std::numeric_limits<std::uint64_t>::max())
                return deny("acquire_layer: lease exhausted");
            if (!scene) return deny("acquire_layer: no scene framebuffer");
            if (shader::hyprland::alpha_format(scene->m_drmFormat) != DRM_FORMAT_ABGR8888)
                return deny("acquire_layer: scene format is not ABGR8888");
            const auto encoding = scene->imageDescription();
            if (!encoding) return deny("acquire_layer: scene has no image description");
            auto *slot = available_layer_slot(w.output, width, height);
            if (!slot) return deny("acquire_layer: no slot or byte budget available");
            const bool allocated = !slot->image;
            if (allocated) {
                try {
                    gl::CRawGlBracket<1> guard({.framebuffer = 0});
                    auto image = gl::retain_native(
                        g_pHyprRenderer->createFB("hyprimate continuation private"));
                    if (!image ||
                        !gl::allocate_framebuffer(*image, width, height, DRM_FORMAT_ABGR8888))
                        return deny("acquire_layer: framebuffer allocation failed");
                    slot->image = std::move(image);
                } catch (...) {
                    return deny("acquire_layer: framebuffer allocation failed");
                }
            }
            const auto texture = slot->image->getTexture();
            if (!private_storage(slot->image, texture, width, height)) {
                *slot = {};
                return deny("acquire_layer: invalid private framebuffer");
            }
            // This is color metadata on independent storage, not a loan of the scene.
            slot->image->setImageDescription(encoding);
            // GLSL's top is at high GL y; native output textures put their top at v=0.
            texture->m_transform = HYPRUTILS_TRANSFORM_FLIPPED_180;
            slot->scope = scope;
            slot->output = w.output;
            slot->rendered = false;
            slot->lease = {++m_next_lease,
                generation,
                w.context,
                width,
                height,
                revision,
                placement,
                geometry,
                State::Candidate};
            return {.layer = slot->lease, .allocated = allocated};
        }

        // Stock establishes the import from the live render route. The fence additionally
        // supplies the exact native renderbuffer identity carried by its submission witness.
        [[nodiscard]] static bool independent_image(Render::CRenderContext &ctx,
            const SP<Render::IFramebuffer> &image,
            std::uintptr_t witnessed_renderbuffer = 0) noexcept {
            const auto &scene = ctx.m_data.mainFB;
            const auto &output = ctx.m_data.outFB;
            if (!scene || !output || image == scene || image == output) return false;
            auto *fb = dynamic_cast<Render::GL::CGLFramebuffer *>(image.get());
            auto *scene_fb = dynamic_cast<Render::GL::CGLFramebuffer *>(scene.get());
            auto *out_fb = dynamic_cast<Render::GL::CGLFramebuffer *>(output.get());
            const auto color = image->getTexture();
            const auto scene_color = scene->getTexture();
            const auto output_color = output->getTexture();
            if (!fb || !scene_fb || !out_fb || !fb->getFBID() || !color || !color->m_texID ||
                !scene_color || !scene_color->m_texID || fb->getFBID() == scene_fb->getFBID() ||
                fb->getFBID() == out_fb->getFBID() || color->m_texID == scene_color->m_texID ||
                (output_color && color->m_texID == output_color->m_texID) ||
                !shader::hyprland::same_encoding(scene, image))
                return false;
            if (output_color) return output_color->m_texID != 0;
            auto *rb = dynamic_cast<Render::GL::CGLRenderbuffer *>(ctx.m_currentRenderbuffer.get());
            return rb && rb->good() && rb->getFB() == output &&
                   (!witnessed_renderbuffer ||
                       reinterpret_cast<std::uintptr_t>(rb) == witnessed_renderbuffer);
        }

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
            const SubmissionWitness &w, std::uint64_t token, const Layer &layer) const noexcept {
            if (m_rendering || (layer.state == State::Candidate && layer.placement != token))
                return nullptr;
            for (const auto &slot : m_slots)
                if (!slot.borrowed && slot.rendered && matches(slot, w.output, layer) &&
                    private_storage(
                        slot.image, slot.image->getTexture(), layer.width, layer.height))
                    return &slot;
            return nullptr;
        }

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

        void release(const Layer &layer) noexcept {
            if (auto *slot = find(layer)) clear_lease(*slot);
        }
        void retire_scope(const ScopedContinuation &scope) noexcept {
            for (auto &slot : m_slots)
                if (slot.lease.lease && slot.scope == scope) clear_lease(slot);
        }
        void discard_output(OutputEpoch epoch) noexcept {
            for (auto &slot : m_slots)
                if (slot.output == epoch) {
                    clear_lease(slot);
                    slot.output = {};
                    slot.image.reset();
                }
        }

        [[nodiscard]] static bool matches(
            const Slot &slot, OutputEpoch output, const Layer &layer) noexcept {
            return slot.image && layer.lease && slot.output == output &&
                   same_layer(slot.lease, layer);
        }

      private:
        static constexpr std::size_t MAX_LAYERS = 16;
        static constexpr std::uint64_t MAX_LAYER_BYTES = 128ULL * 1024 * 1024;
        std::array<Slot, MAX_LAYERS> m_slots{};
        std::uint64_t m_next_lease = 0;
        bool m_rendering = false;

        [[nodiscard]] Slot *find(const Layer &layer) noexcept {
            if (!layer.lease) return nullptr;
            for (auto &slot : m_slots)
                if (slot.image && same_layer(slot.lease, layer)) return &slot;
            return nullptr;
        }
        static void clear_lease(Slot &slot) noexcept {
            slot.lease = {};
            slot.scope = {};
            slot.rendered = false;
        }
        [[nodiscard]] static Render::GL::CGLFramebuffer *private_storage(
            const SP<Render::IFramebuffer> &image,
            const SP<Render::ITexture> &texture,
            std::uint32_t width,
            std::uint32_t height) noexcept {
            auto *fb = dynamic_cast<Render::GL::CGLFramebuffer *>(image.get());
            const Vector2D size{double(width), double(height)};
            return fb && fb->getFBID() && image->isAllocated() && image->m_size == size &&
                           image->m_drmFormat == DRM_FORMAT_ABGR8888 &&
                           !image->getMirrorTexture() && texture && texture->m_texID &&
                           texture->m_type == Render::TEXTURE_RGBA && texture->m_size == size &&
                           gl::native_current(image)
                       ? fb
                       : nullptr;
        }

        static bool same_layer(const Layer &a, const Layer &b) noexcept {
            const auto rect = [](const auto &x, const auto &y) {
                return x.x == y.x && x.y == y.y && x.width == y.width && x.height == y.height;
            };
            return a.lease == b.lease && a.generation == b.generation &&
                   a.context_owner == b.context_owner && a.width == b.width &&
                   a.height == b.height && a.revision == b.revision && a.placement == b.placement &&
                   a.state == b.state && rect(a.geometry.destination, b.geometry.destination) &&
                   rect(a.geometry.clip, b.geometry.clip) && a.geometry.u0 == b.geometry.u0 &&
                   a.geometry.v0 == b.geometry.v0 && a.geometry.u1 == b.geometry.u1 &&
                   a.geometry.v1 == b.geometry.v1;
        }
        // Idle storage can be reclaimed across outputs. Leased and borrowed
        // images stay live even if a new request matches their dimensions.
        Slot *available_layer_slot(
            OutputEpoch output, std::uint32_t width, std::uint32_t height) noexcept {
            const auto bytes = std::uint64_t(width) * height * 4;
            if (bytes > MAX_LAYER_BYTES) return nullptr;
            const Vector2D size{double(width), double(height)};
            const auto image_bytes = [](const Slot &slot) {
                return std::uint64_t(slot.image->m_size.x) * std::uint64_t(slot.image->m_size.y) *
                       4;
            };
            std::uint64_t total = 0, reclaimable = 0;
            Slot *empty = nullptr, *idle = nullptr;
            for (auto &slot : m_slots) {
                const auto stored = slot.image ? image_bytes(slot) : 0;
                total += stored;
                if (slot.lease.lease || slot.borrowed) continue;
                if (!slot.image) {
                    if (!empty) empty = &slot;
                    continue;
                }
                if (slot.output == output && slot.image->m_size == size &&
                    gl::native_current(slot.image))
                    return &slot;
                if (!idle) idle = &slot;
                reclaimable += stored;
            }
            auto *slot = empty ? empty : idle;
            const auto budget = MAX_LAYER_BYTES - bytes;
            if (!slot || total - reclaimable > budget) return nullptr;
            const auto evict = [&](Slot &entry) {
                total -= image_bytes(entry);
                entry = {};
            };
            if (slot->image) evict(*slot);
            for (auto &entry : m_slots) {
                if (total <= budget) break;
                if (entry.image && !entry.lease.lease && !entry.borrowed) evict(entry);
            }
            return slot;
        }
    };
}  // namespace hyprimate::hyprland

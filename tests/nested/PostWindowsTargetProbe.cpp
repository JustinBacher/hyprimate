// Private nested-compositor probe. This is not an output authority or a production effect.
#include <algorithm>
#include <cmath>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <lua.hpp>

#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/output/MonitorResources.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/SceneResources.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/pass/RectPassElement.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>

#include "../../src/workspace/WorkspaceCaptureScope.hpp"

namespace {
    constexpr const char *PASS_NAME = "post-windows-target-probe";
    constexpr const char *SAMPLE_PASS_NAME = "post-windows-target-sample";
    constexpr const char *TARGET_TITLE = "PaperEvidence-post-windows-target-marker";
    constexpr double X = 120, Y = 80, WIDTH = 180, HEIGHT = 90;
    struct SamplePoint {
        GLint x;
        GLint y;
    };
    constexpr std::array<SamplePoint, 3> SAMPLE_POINTS{{{160, 100}, {250, 140}, {290, 100}}};

    enum class Phase { empty, collecting, issued, sealed, consumed, invalid };

    struct Witness {
        std::uint64_t serial = 0;
        Render::CRenderContext *context = nullptr; // identity only; owned by Hyprland
        Render::CRenderPass *pass = nullptr;
        PHLMONITORREF monitor;
        WP<Aquamarine::IOutput> output;
        WP<Aquamarine::CSwapchain> swapchain;
        Monitor::CMonitorResources *resources = nullptr; // monitor-owned unique object; identity only
        WP<Render::CSceneResources> scene;
        PHLWORKSPACEREF workspace;
        WP<Aquamarine::IBuffer> buffer;
        WP<Render::IRenderbuffer> renderbuffer;
        WP<Render::IFramebuffer> main, out;
        WP<Render::ITexture> color;
        Render::GL::CHyprOpenGLImpl *backend = nullptr; // renderer-owned unique object; identity only
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLContext egl_context = EGL_NO_CONTEXT;
        GLuint main_name = 0, out_name = 0, color_name = 0;
        Vector2D position, size, scene_size, output_size;
        float scale = 0;
        wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;
        Phase phase = Phase::empty;
    };

    struct Probe {
        CHyprSignalListener stage;
        PHLWINDOWREF target;
        PHLMONITORREF target_monitor;
        Witness witness;
        WP<Aquamarine::IOutput> target_output;
        std::uint64_t next_serial = 0;
        bool armed = false;
        bool wrong_target = false;
    } state;

    void receipt(const char *event, std::uint64_t serial, const char *reason) {
        // Flush to the private process stream so the harness can capture the
        // frame immediately; the compositor's debug file can buffer records.
        std::fprintf(stderr, "post-windows-target-probe event=%s serial=%llu reason=%s\n",
            event, static_cast<unsigned long long>(serial), reason);
        std::fflush(stderr);
    }

    bool finite(Vector2D v) { return std::isfinite(v.x) && std::isfinite(v.y); }
    bool positive(Vector2D v) { return finite(v) && v.x > 0 && v.y > 0; }
    bool pixels(Vector2D v) {
        constexpr double MAX = std::numeric_limits<int>::max();
        return positive(v) && v.x <= MAX && v.y <= MAX &&
            std::floor(v.x) == v.x && std::floor(v.y) == v.y;
    }

    // Conservative: do not paint if any mapped window or retained fadeout on this
    // output is protected, even if it is outside the probe's rectangle.
    bool protected_content(const PHLMONITOR &monitor) {
        if (!Desktop::windowState() || !Desktop::layerState() || !Desktop::fadingOutState()) return true;
        for (const auto &window : Desktop::windowState()->windows()) {
            if (window && window->mapped() && window->m_monitor.lock() == monitor &&
                (!window->m_ruleApplicator || window->m_ruleApplicator->noScreenShare().valueOrDefault())) {
                return true;
            }
        }
        for (const auto &layer : Desktop::layerState()->layers()) {
            if (layer && layer->mapped() && layer->m_monitor.lock() == monitor &&
                (!layer->m_ruleApplicator || layer->m_ruleApplicator->noScreenShare().valueOrDefault())) {
                return true;
            }
        }
        for (const auto &fadeout : Desktop::fadingOutState()->fadeouts()) {
            if (fadeout && !fadeout->done() && fadeout->monitor().lock() == monitor &&
                fadeout->source().noScreenShare) return true;
        }
        return false;
    }

    const char *policy(Render::CRenderContext &ctx, const PHLMONITOR &monitor) {
        if (!monitor || !monitor->m_enabled || !monitor->m_dpmsStatus || monitor->m_isUnsafeFallback ||
            !monitor->m_renderingActive || !monitor->m_output || monitor->isMirror()) return "output";
        if (!State::monitorState()) return "monitor-state";
        const auto &monitors = State::monitorState()->monitors();
        if (std::find(monitors.begin(), monitors.end(), monitor) == monitors.end()) return "monitor-unregistered";
        const auto *resources = monitor->resources().get();
        if (!resources || !monitor->m_output->swapchain) return "resources";
        if (!g_pSessionLockManager || g_pSessionLockManager->isSessionLocked()) return "locked";
        if (resources->shouldKeepMirrorFB() || monitor->needsACopyFB() ||
            (ctx.m_data.mainFB && ctx.m_data.mainFB->getMirrorTexture())) return "export-or-mirror";
        if (protected_content(monitor)) return "protected";
        if (!g_pHyprRenderer || !Render::GL::g_pHyprOpenGL ||
            &g_pHyprRenderer->context() != &ctx || !ctx.active() ||
            ctx.m_mode != Render::RENDER_MODE_NORMAL || !ctx.m_swapchainAcquired ||
            ctx.m_gl.fakeFrame || !ctx.m_gl.offloadedFramebuffer ||
            ctx.m_renderingCapture || ctx.m_renderingSnapshot || ctx.readOnlyEffects() ||
            WorkspaceCaptureScope::current_session(ctx)) return "capture-or-context";
        if (ctx.m_data.pMonitor.lock() != monitor ||
            &Render::IHyprRenderer::currentPass(ctx) != &ctx.m_pass ||
            ctx.m_data.projectionType != Render::RPT_MONITOR ||
            !ctx.m_data.renderModif.modifs.empty() || !ctx.m_data.clipBox.empty() ||
            ctx.m_data.renderingTransformedSource || !ctx.m_backdropCaptures.empty()) return "draw-state";
        return nullptr;
    }

    bool observed_egl(const Witness &w) {
        return w.backend && w.backend == Render::GL::g_pHyprOpenGL.get() &&
            w.display != EGL_NO_DISPLAY && w.egl_context != EGL_NO_CONTEXT &&
            w.backend->m_eglDisplay == w.display && w.backend->m_eglContext == w.egl_context &&
            eglGetCurrentDisplay() == w.display && eglGetCurrentContext() == w.egl_context;
    }

    const char *identity(Render::CRenderContext &ctx, const Witness &w) {
        const auto monitor = w.monitor.lock();
        if (const auto reason = policy(ctx, monitor)) return reason;
        const auto *resources = monitor ? monitor->resources().get() : nullptr;
        const auto workspace = w.workspace.lock();
        const auto main = w.main.lock();
        const auto out = w.out.lock();
        const auto color = w.color.lock();
        const auto buffer = w.buffer.lock();
        const auto renderbuffer = w.renderbuffer.lock();
        const auto scene = w.scene.lock();
        const auto output = w.output.lock();
        const auto swapchain = w.swapchain.lock();
        if (&ctx != w.context || &ctx.m_pass != w.pass || !output ||
            monitor->m_output != output || !swapchain ||
            monitor->m_output->swapchain != swapchain ||
            !resources || resources != w.resources ||
            !scene || ctx.sceneResources() != scene ||
            resources->sceneResources() != scene || !workspace ||
            monitor->m_activeWorkspace != workspace || workspace->m_monitor.lock() != monitor ||
            !buffer || ctx.m_currentBuffer != buffer || !renderbuffer ||
            ctx.m_currentRenderbuffer != renderbuffer || renderbuffer->m_hlBuffer.lock() != buffer ||
            !main || !out || main == out || ctx.m_data.mainFB != main ||
            ctx.m_data.currentFB != main || ctx.m_data.outFB != out || renderbuffer->getFB() != out ||
            !color || main->getTexture() != color) return "identity";
        if (monitor->m_position != w.position || monitor->m_size != w.size ||
            monitor->m_transformedSize != w.scene_size || monitor->m_pixelSize != w.output_size ||
            monitor->m_scale != w.scale || monitor->m_transform != w.transform ||
            main->m_size != w.scene_size || out->m_size != w.output_size) return "geometry";
        if (out->m_size != buffer->size) return "output-buffer-extent";
        auto *main_gl = dynamic_cast<Render::GL::CGLFramebuffer *>(main.get());
        auto *out_gl = dynamic_cast<Render::GL::CGLFramebuffer *>(out.get());
        if (!main_gl || !out_gl) return "framebuffer-not-gles";
        if (!main->isAllocated()) return "scene-framebuffer-unallocated";
        if (!renderbuffer->good()) return "output-renderbuffer-invalid";
        if (!out_gl->getFBID()) return "output-framebuffer-unallocated";
        if (!w.main_name || !w.out_name || !w.color_name ||
            main_gl->getFBID() != w.main_name || out_gl->getFBID() != w.out_name ||
            color->m_texID != w.color_name) return "framebuffer-identity";
        if (!observed_egl(w)) return "egl";
        return nullptr;
    }

    void anchor(Render::CRenderContext &ctx, const PHLMONITOR &monitor) {
        state.witness = {};
        if (!state.armed) return;
        const auto expected_monitor = state.target_monitor.lock();
        if (!expected_monitor || monitor != expected_monitor) return;
        const auto serial = ++state.next_serial;
        const auto expected_output = state.target_output.lock();
        if (!expected_output || monitor->m_output != expected_output) {
            receipt("anchor-denied", serial, "output-replaced");
            return;
        }
        const auto deny = [serial](const char *reason) {
            receipt("anchor-denied", serial, reason);
        };
        if (const auto reason = policy(ctx, monitor)) {
            deny(reason);
            return;
        }
        auto *resources = monitor->resources().get();
        const auto main = ctx.m_data.mainFB;
        const auto out = ctx.m_data.outFB;
        const auto renderbuffer = ctx.m_currentRenderbuffer;
        const auto color = main ? main->getTexture() : nullptr;
        if (!finite(monitor->m_position)) {
            deny("position-not-finite");
            return;
        }
        if (!positive(monitor->m_size)) {
            deny("logical-size-invalid");
            return;
        }
        if (!pixels(monitor->m_transformedSize)) {
            deny("scene-size-invalid");
            return;
        }
        if (!pixels(monitor->m_pixelSize)) {
            deny("output-size-invalid");
            return;
        }
        if (!std::isfinite(monitor->m_scale) || monitor->m_scale <= 0) {
            deny("scale-invalid");
            return;
        }
        if (monitor->m_size.x < X + WIDTH || monitor->m_size.y < Y + HEIGHT) {
            deny("probe-outside-logical-output");
            return;
        }
        if (!resources) {
            deny("monitor-resources-missing");
            return;
        }
        if (!monitor->m_activeWorkspace ||
            monitor->m_activeWorkspace->m_monitor.lock() != monitor) {
            deny("active-workspace-mismatch");
            return;
        }
        const auto scene = ctx.sceneResources();
        if (!scene) {
            deny("context-scene-missing");
            return;
        }
        if (scene != resources->sceneResources()) {
            deny("monitor-scene-mismatch");
            return;
        }
        if (!ctx.m_currentBuffer) {
            deny("acquired-buffer-missing");
            return;
        }
        if (!renderbuffer) {
            deny("renderbuffer-missing");
            return;
        }
        if (renderbuffer->m_hlBuffer.lock() != ctx.m_currentBuffer) {
            deny("renderbuffer-buffer-mismatch");
            return;
        }
        if (!main) {
            deny("main-framebuffer-missing");
            return;
        }
        if (!out) {
            deny("output-framebuffer-missing");
            return;
        }
        if (main == out) {
            deny("scene-output-framebuffers-alias");
            return;
        }
        if (ctx.m_data.currentFB != main) {
            deny("current-scene-framebuffer-mismatch");
            return;
        }
        if (renderbuffer->getFB() != out) {
            deny("renderbuffer-output-framebuffer-mismatch");
            return;
        }
        auto *main_gl = dynamic_cast<Render::GL::CGLFramebuffer *>(main.get());
        auto *out_gl = dynamic_cast<Render::GL::CGLFramebuffer *>(out.get());
        if (!main_gl || !out_gl) {
            deny("framebuffer-not-gles");
            return;
        }
        if (!main->isAllocated()) {
            deny("scene-framebuffer-unallocated");
            return;
        }
        if (!renderbuffer->good()) {
            deny("output-renderbuffer-invalid");
            return;
        }
        if (!out_gl->getFBID()) {
            deny("output-framebuffer-unallocated");
            return;
        }
        if (main->m_size != monitor->m_transformedSize) {
            deny("scene-framebuffer-size-mismatch");
            return;
        }
        if (out->m_size != monitor->m_pixelSize) {
            deny("output-framebuffer-size-mismatch");
            return;
        }
        if (out->m_size != ctx.m_currentBuffer->size) {
            deny("output-buffer-extent-mismatch");
            return;
        }
        if (!color) {
            deny("scene-color-missing");
            return;
        }
        Witness w;
        w.serial = serial;
        w.context = &ctx;
        w.pass = &ctx.m_pass;
        w.monitor = monitor;
        w.output = monitor->m_output;
        w.swapchain = monitor->m_output->swapchain;
        w.resources = resources;
        w.scene = scene;
        w.workspace = monitor->m_activeWorkspace;
        w.buffer = ctx.m_currentBuffer;
        w.renderbuffer = renderbuffer;
        w.main = main;
        w.out = out;
        w.color = color;
        w.backend = Render::GL::g_pHyprOpenGL.get();
        w.display = w.backend->m_eglDisplay;
        w.egl_context = w.backend->m_eglContext;
        w.main_name = main_gl->getFBID();
        w.out_name = out_gl->getFBID();
        w.color_name = color->m_texID;
        w.position = monitor->m_position;
        w.size = monitor->m_size;
        w.scene_size = monitor->m_transformedSize;
        w.output_size = monitor->m_pixelSize;
        w.scale = monitor->m_scale;
        w.transform = monitor->m_transform;
        w.phase = Phase::collecting;
        if (const auto reason = identity(ctx, w)) {
            deny(reason);
            return;
        }
        state.witness = std::move(w);
        receipt("anchor", state.witness.serial, "normal-scene");
    }

    class CTargetPass final : public IPassElement {
      public:
        CTargetPass(std::uint64_t serial, bool wrong_target) : m_serial(serial), m_wrong_target(wrong_target) {}

        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            auto &w = state.witness;
            if (w.serial != m_serial || w.phase != Phase::sealed) {
                receipt("physical-denied", m_serial, "unsealed-or-stale");
                return {};
            }
            w.phase = Phase::consumed;
            if (const auto reason = identity(ctx, w)) {
                receipt("physical-denied", m_serial, reason);
                return {};
            }
            GLint original = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &original);
            // The negative fixture changes only the draw binding during this check,
            // restores it immediately, and never draws into that target.
            if (m_wrong_target) glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            GLint actual = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &actual);
            const bool bound = actual > 0 && static_cast<GLuint>(actual) == w.main_name;
            if (m_wrong_target) glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(original));
            if (!bound) {
                receipt("physical-denied", m_serial, m_wrong_target ? "fixture-wrong-draw-binding" : "draw-binding");
                return {};
            }
            CRegion damage = ctx.m_data.damage.copy();
            damage.intersect(X * w.scale, Y * w.scale, WIDTH * w.scale, HEIGHT * w.scale);
            damage.intersect(0, 0, w.scene_size.x, w.scene_size.y);
            if (damage.empty()) {
                receipt("physical-denied", m_serial, "empty-damage");
                return {};
            }
            CRectPassElement::SRectData rectangle;
            rectangle.box = {X * w.scale, Y * w.scale, WIDTH * w.scale, HEIGHT * w.scale};
            rectangle.color = CHyprColor(0.95, 0.12, 0.75, 1.0);
            std::vector<UP<IPassElement>> result;
            result.emplace_back(makeUnique<CRectPassElement>(rectangle));
            // This records dispatch of the native child, not presentation or commit.
            receipt("draw", m_serial, "native-rect-dispatched");
            return result;
        }
        bool needsLiveBlur(Render::CRenderContext &) override { return false; }
        bool needsPrecomputeBlur(Render::CRenderContext &) override { return false; }
        bool disableSimplification(Render::CRenderContext &) override { return true; }
        std::optional<CBox> boundingBox(Render::CRenderContext &) override { return CBox{X, Y, WIDTH, HEIGHT}; }
        const char *passName() override { return PASS_NAME; }
        ePassElementType type() override { return EK_CUSTOM; }
      private:
        std::uint64_t m_serial;
        bool m_wrong_target;
    };
    class CTargetSamplePass final : public IPassElement {
      public:
        CTargetSamplePass(std::uint64_t serial, bool wrong_target)
            : m_serial(serial), m_wrong_target(wrong_target) {}

        std::vector<UP<IPassElement>> draw(Render::CRenderContext &ctx) override {
            auto &w = state.witness;
            if (w.serial != m_serial || w.phase != Phase::consumed) {
                receipt("sample-denied", m_serial, "post-windows-pass-not-run");
                return {};
            }
            if (const auto reason = identity(ctx, w)) {
                receipt("sample-denied", m_serial, reason);
                return {};
            }
            if (w.scale != 1.F || w.transform != WL_OUTPUT_TRANSFORM_NORMAL ||
                w.scene_size != w.output_size) {
                receipt("sample-denied", m_serial, "requires-scale-one-normal-transform");
                return {};
            }
            if (std::any_of(SAMPLE_POINTS.begin(), SAMPLE_POINTS.end(), [&w](const SamplePoint &point) {
                    return point.x < 0 || point.y < 0 || point.x >= w.scene_size.x ||
                        point.y >= w.scene_size.y;
                })) {
                receipt("sample-denied", m_serial, "sample-outside-scene");
                return {};
            }

            GLint draw_framebuffer = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_framebuffer);
            if (draw_framebuffer <= 0 || static_cast<GLuint>(draw_framebuffer) != w.main_name) {
                receipt("sample-denied", m_serial, "scene-draw-binding-not-restored");
                return {};
            }

            GLint previous_read = 0, previous_pack_buffer = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous_read);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous_pack_buffer);
            constexpr std::array<GLenum, 4> PACK_STATES{
                GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
            std::array<GLint, PACK_STATES.size()> previous_pack{};
            std::array<std::array<GLubyte, 4>, SAMPLE_POINTS.size()> pixels{};
            glBindFramebuffer(GL_READ_FRAMEBUFFER, w.main_name);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            for (std::size_t i = 0; i < PACK_STATES.size(); ++i) {
                glGetIntegerv(PACK_STATES[i], &previous_pack[i]);
                glPixelStorei(PACK_STATES[i], i == 0 ? 1 : 0);
            }
            // Normal monitor projection maps scene y=0 to the GL framebuffer's row zero.
            for (std::size_t i = 0; i < SAMPLE_POINTS.size(); ++i) {
                const auto &point = SAMPLE_POINTS[i];
                glReadPixels(point.x, point.y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[i].data());
            }
            for (std::size_t i = 0; i < PACK_STATES.size(); ++i)
                glPixelStorei(PACK_STATES[i], previous_pack[i]);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(previous_pack_buffer));
            glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous_read));

            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_framebuffer);
            if (draw_framebuffer <= 0 || static_cast<GLuint>(draw_framebuffer) != w.main_name) {
                receipt("sample-denied", m_serial, "scene-draw-binding-changed-during-read");
                return {};
            }

            std::fprintf(stderr,
                "post-windows-target-probe samples serial=%llu pixels=%u,%u,%u;%u,%u,%u;%u,%u,%u\n",
                static_cast<unsigned long long>(m_serial),
                static_cast<unsigned>(pixels[0][0]), static_cast<unsigned>(pixels[0][1]),
                static_cast<unsigned>(pixels[0][2]), static_cast<unsigned>(pixels[1][0]),
                static_cast<unsigned>(pixels[1][1]), static_cast<unsigned>(pixels[1][2]),
                static_cast<unsigned>(pixels[2][0]), static_cast<unsigned>(pixels[2][1]),
                static_cast<unsigned>(pixels[2][2]));
            std::fflush(stderr);

            const auto expected = g_pHyprRenderer->getConvertedColor(ctx, CHyprColor(0.95F, 0.12F, 0.75F, 1.F));
            const auto expected_byte = [](double component) {
                return static_cast<int>(std::lround(std::clamp(component, 0.0, 1.0) * 255.0));
            };
            const bool body_visible =
                std::abs(static_cast<int>(pixels[0][0]) - expected_byte(expected.r)) <= 8 &&
                std::abs(static_cast<int>(pixels[0][1]) - expected_byte(expected.g)) <= 8 &&
                std::abs(static_cast<int>(pixels[0][2]) - expected_byte(expected.b)) <= 8;
            const char *sample_result = m_wrong_target
                ? (body_visible ? "wrong-target-body-color-collision" : "wrong-target-scene-sampled")
                : (body_visible ? "rect-body-sentinel-visible" : "rect-child-not-visible-at-body");
            receipt("sampled", m_serial, sample_result);
            return {};
        }

        bool needsLiveBlur(Render::CRenderContext &) override { return false; }
        bool needsPrecomputeBlur(Render::CRenderContext &) override { return false; }
        bool undiscardable(Render::CRenderContext &) override { return true; }
        bool disableSimplification(Render::CRenderContext &) override { return true; }
        const char *passName() override { return SAMPLE_PASS_NAME; }
        ePassElementType type() override { return EK_CUSTOM; }

      private:
        std::uint64_t m_serial;
        bool m_wrong_target;
    };


    int arm(lua_State *L) {
        if (lua_gettop(L) != 1 || !lua_isboolean(L, 1))
            return luaL_error(L, "arm expects one boolean: wrong_draw_target");
        if (state.armed || state.witness.phase == Phase::issued || state.witness.phase == Phase::sealed)
            return luaL_error(L, "probe already armed or queued");
        if (!Desktop::windowState()) return luaL_error(L, "window state unavailable");
        PHLWINDOW target;
        for (const auto &window : Desktop::windowState()->windows()) {
            if (!window || !window->mapped() || window->metadata().title() != TARGET_TITLE) continue;
            if (target) return luaL_error(L, "multiple target marker windows");
            target = window;
        }
        if (!target) return luaL_error(L, "mapped target marker window not found");
        const auto monitor = target->m_monitor.lock();
        if (!monitor || !monitor->m_enabled || !monitor->m_output)
            return luaL_error(L, "marker has no enabled output");
        state.target = target;
        state.target_monitor = monitor;
        state.target_output = monitor->m_output;
        state.wrong_target = lua_toboolean(L, 1);
        state.armed = true;
        receipt("armed", 0, state.wrong_target ? "wrong-draw-target" : "normal");
        monitor->addDamage(CBox{0, 0, monitor->m_transformedSize.x, monitor->m_transformedSize.y});
        monitor->scheduleFrame();
        lua_pushboolean(L, true);
        return 1;
    }

    void on_stage(const Event::SRenderStageEvent &event) {
        if (event.stage == RENDER_BEGIN && event.context &&
            event.context->get().m_mode == Render::RENDER_MODE_NORMAL) {
            if (!state.armed) {
                state.witness = {};
            } else if (event.monitor == state.target_monitor.lock()) {
                anchor(event.context->get(), event.monitor);
            }
            return;
        }
        auto &w = state.witness;
        if (event.stage == RENDER_POST_WINDOWS && event.context &&
            (event.monitor == w.monitor.lock() ||
                (state.armed && event.monitor == state.target_monitor.lock()))) {
            auto &ctx = event.context->get();
            if (w.phase == Phase::issued) {
                w.phase = Phase::invalid;
                receipt("collection-denied", w.serial, "duplicate-traversal");
                return;
            }
            if (!state.armed || event.monitor != state.target_monitor.lock()) return;
            const auto target = state.target.lock();
            if (!target || !target->mapped() || target->m_monitor.lock() != event.monitor) {
                state.armed = false;
                receipt("collection-denied", state.next_serial, "marker-retired");
                return;
            }
            if (w.phase != Phase::collecting) {
                receipt("collection-denied", state.next_serial, "no-anchor");
                return;
            }
            if (const auto reason = identity(ctx, w)) {
                receipt("collection-denied", w.serial, reason);
                return;
            }
            w.phase = Phase::issued;
            state.armed = false;
            Render::IHyprRenderer::addPassElement(ctx, makeUnique<CTargetPass>(w.serial, state.wrong_target));
            receipt("collection", w.serial, "primary-post-windows");
            return;
        }
        if (event.stage == RENDER_LAST_MOMENT && event.context && event.monitor == w.monitor.lock() &&
            &event.context->get() == w.context && w.phase == Phase::issued) {
            auto &ctx = event.context->get();
            if (const auto reason = identity(ctx, w)) {
                w.phase = Phase::invalid;
                receipt("sample-queue-denied", w.serial, reason);
                return;
            }
            w.phase = Phase::sealed;
            Render::IHyprRenderer::addPassElement(
                ctx, makeUnique<CTargetSamplePass>(w.serial, state.wrong_target));
            receipt("sealed", w.serial, "last-moment-after-top-shell");
            return;
        }
        if (event.stage == RENDER_POST && event.monitor == w.monitor.lock()) w = {};
    }
} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    if (std::string(__hyprland_api_get_hash()) != std::string(__hyprland_api_get_client_hash()))
        throw std::runtime_error("Hyprland/header version mismatch; rebuild against the running compositor");
    if (!HyprlandAPI::addLuaFunction(handle, "post_windows_target_test", "arm", &arm))
        throw std::runtime_error("Failed to register post-windows target probe Lua function");
    state.stage = Event::bus()->m_events.render.stage.listen(on_stage);
    return {PASS_NAME, "private post-windows physical target evidence", "Hyprimate test", "1"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    state.stage.reset();
    state.armed = false;
    state.witness.phase = Phase::invalid;
    if (g_pHyprRenderer) {
        auto &ctx = g_pHyprRenderer->context();
        auto &current = Render::IHyprRenderer::currentPass(ctx);
        current.removeAllOfType(PASS_NAME);
        current.removeAllOfType(SAMPLE_PASS_NAME);
        if (&current != &ctx.m_pass) {
            ctx.m_pass.removeAllOfType(PASS_NAME);
            ctx.m_pass.removeAllOfType(SAMPLE_PASS_NAME);
        }
    }
    state.witness = {};
}

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/output/MonitorResources.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/SceneResources.hpp>
#include <hyprland/src/render/pass/ClearPassElement.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/shader/DisturbanceAtlas.hpp"
#include "compositors/hyprland/shader/HyprShaderProgram.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "compositors/hyprland/shader/SceneShader.hpp"
#include "shader/GlesInstances.hpp"

namespace hyprimate::shader {
    namespace {
        using hyprland::alpha_format;
        using hyprland::ClipList;
        using hyprland::direct_target;
        using hyprland::Extent;
        using hyprland::extent;
        using hyprland::Image;
        using hyprland::private_target;
        using hyprland::same_encoding;

        bool fail(std::string &error, const char *message) {
            error = message;
            return false;
        }
    }  // namespace
    namespace {
        std::uint64_t scene_bytes(unsigned width, unsigned height, DRMFormat format) {
            const bool wide =
                format == DRM_FORMAT_ABGR16161616F || format == DRM_FORMAT_XBGR16161616F ||
                format == DRM_FORMAT_ARGB16161616F || format == DRM_FORMAT_XRGB16161616F ||
                format == DRM_FORMAT_ABGR16161616 || format == DRM_FORMAT_XBGR16161616 ||
                format == DRM_FORMAT_ARGB16161616 || format == DRM_FORMAT_XRGB16161616;
            return std::uint64_t{width} * height * (wide ? 8U : 4U);
        }
    }  // namespace

    class SceneProgram {
      public:
        std::shared_ptr<WindowProgram> prepared;
        Event event = Event::Wallpaper;
    };

    const Environment &scene_environment(const SceneProgram &program) noexcept {
        return program.prepared->program.package().environment;
    }

    const WorkspaceCaptureOptions &scene_workspace_capture(const SceneProgram &program) noexcept {
        return program.prepared->program.package().workspace_capture;
    }

    static std::shared_ptr<SceneProgram> retain_scene_program(
        Event event, std::shared_ptr<WindowProgram> program, std::string &error) {
        if (!program) return {};
        if (std::ranges::any_of(
                program->program.package().bounds, [](float pad) { return pad != 0; })) {
            fail(error, "scene shader bounds must fit the output");
            return {};
        }
        static std::vector<std::weak_ptr<SceneProgram>> cache;
        std::erase_if(cache, [](const auto &entry) { return entry.expired(); });
        for (const auto &entry : cache) {
            if (auto old = entry.lock(); old && old->event == event && old->prepared == program) {
                return old;
            }
        }
        auto prepared = std::make_shared<SceneProgram>(SceneProgram{std::move(program), event});
        cache.emplace_back(prepared);
        return prepared;
    }

    std::shared_ptr<SceneProgram> prepare_scene_program(Event event,
        const std::string &path,
        const std::string &parameters,
        std::string &error,
        std::span<const backend::NamedValue> mapped) {
        if (event != Event::Workspace && event != Event::Wallpaper) {
            fail(error, "not a scene shader event");
            return {};
        }
        return retain_scene_program(
            event, prepare_window_program(event, path, parameters, error, mapped), error);
    }

    std::shared_ptr<SceneProgram> prepare_workspace_program(
        Package package, Values values, std::string &error) {
        if (package.window_lifecycle) {
            fail(error, "window lifecycle requires the window selection route");
            return {};
        }
        auto selection = prepare_window_selection_from_package(Event::Workspace,
            std::move(package),
            std::move(values),
            WindowProgramOrigin::User,
            error);
        return retain_scene_program(Event::Workspace, std::move(selection.program), error);
    }

    struct SceneShader::Impl {
        explicit Impl(std::shared_ptr<SceneProgram> shader)
            : program(std::move(shader)), receipt_id(next_compute_instance_id()) {
        }
        std::shared_ptr<SceneProgram> program;
        EffectInstance instance;
        const std::uint64_t receipt_id;
        Frame frame{};
        Image black;
        Image publication;
        std::optional<Extent> initialized_size;
        std::optional<bool> last_direct;
    };

    SceneShader::SceneShader(std::shared_ptr<SceneProgram> program)
        : m_impl(std::make_unique<Impl>(std::move(program))) {
    }

    SceneShader::~SceneShader() {
        if (scene_environment(*m_impl->program).used()) {
            const auto &stats = m_impl->instance.statistics();
            LOG(Log::DEBUG,
                "[hyprimate] environment retire update={} draw={} upload_bytes={} allocated={} "
                "allocations={}",
                stats.update_passes,
                stats.draws,
                stats.upload_bytes,
                stats.allocated_bytes,
                stats.allocations);
        }
        const auto &owner = *m_impl->program->prepared->owner;
        if (m_impl->program->prepared->has_compute && m_impl->initialized_size)
            m_impl->program->prepared->log_compute_instance_retirement(
                m_impl->receipt_id, m_impl->instance.compute_statistics(), "scene");
#ifdef HYPRIMATE_COMPUTE_BENCH_ADAPTER
        if (m_impl->program->prepared->has_compute && m_impl->initialized_size)
            if (const auto iterations = m_impl->instance.benchmark_cpu_dispatches(); iterations > 0)
                LOG(Log::DEBUG,
                    "[hyprimate] compute benchmark cpu instance_id={} iterations={}",
                    m_impl->receipt_id,
                    iterations);
#endif
        const gl::ScopedCompositorContext context{owner};
        if (context)
            m_impl->instance.release();
        else
            m_impl->instance.abandon();
        gl::release_native(m_impl->black, owner);
        gl::release_native(m_impl->publication, owner);
    }

    void SceneShader::advance(const Frame &frame) noexcept {
        if (frame.tick > m_impl->frame.tick) m_impl->frame = frame;
    }

    GLuint SceneShader::environment_state() const noexcept {
        const auto &environment = scene_environment(*m_impl->program);
        return environment.state ? m_impl->instance.exported_texture(*environment.state) : 0;
    }

    const Image &SceneShader::published_wallpaper() const noexcept {
        return m_impl->publication;
    }

    bool SceneShader::render_workspace(Render::CRenderContext &ctx,
        std::span<const GLuint> views,
        const Image &presentation,
        std::string &error,
        std::array<float, 2> view_mix,
        bool same_wallpaper,
        const WorkspaceSceneInputs *scene) {
        auto &state = *m_impl;
        auto &prepared = *state.program->prepared;
        const auto monitor = ctx.m_data.pMonitor.lock();
        if (state.program->event != Event::Workspace ||
            scene_workspace_capture(*state.program).profile == WorkspaceCaptureProfile::Legacy ||
            !monitor || !ctx.active() || ctx.m_mode != Render::RENDER_MODE_NORMAL ||
            ctx.readOnlyEffects() || ctx.m_renderingCapture || ctx.m_renderingSnapshot ||
            !ctx.shouldRenderContent(false) || !prepared.owner->ensure_current() ||
            !g_pHyprRenderer || !presentation || presentation == ctx.m_data.currentFB ||
            presentation == ctx.m_data.outFB || !gl::native_current(presentation)) {
            return fail(error, "unavailable private workspace shader target");
        }
        const auto size = extent(monitor->m_transformedSize.x, monitor->m_transformedSize.y);
        if (!size) return fail(error, "invalid workspace target extent");
        const auto bytes = scene_bytes(size->width, size->height, presentation->m_drmFormat);
        constexpr std::array<float, 4> FULL{0, 0, 1, 1};
        auto target = private_target(presentation, *size, FULL);
        if (!target) return fail(error, "invalid private workspace render target");
        for (const auto &host : {ctx.m_data.currentFB, ctx.m_data.outFB}) {
            const auto texture = host ? host->getTexture() : nullptr;
            if (texture && texture->m_texID == target->texture)
                return fail(error, "private workspace output aliases a compositor target");
        }
        target->private_output = PrivateOutput{size->width, size->height, bytes};

        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        if (size != state.initialized_size) {
            if (!state.instance.initialize(
                    prepared.program, size->width, size->height, error, bytes))
                return false;
            state.initialized_size = size;
        }
        state.instance.advance(state.frame);
        const Source source{.width = size->width,
            .height = size->height,
            .workspace_views = views,
            .workspace_view_mix = view_mix,
            .workspace_same_wallpaper = same_wallpaper,
            .workspace_scene = scene};
        return state.instance.render(source, *target, true, error);
    }

    bool SceneShader::draw(Render::CRenderContext &ctx,
        const Image &source,
        const Image &destination,
        std::string &error,
        bool authoritative,
        const EnvironmentInputs &environment) {
        auto &state = *m_impl;
        auto &prepared = *state.program->prepared;
        const auto monitor = ctx.m_data.pMonitor.lock();
        const auto encoding = ctx.m_data.currentFB;
        const bool workspace = state.program->event == Event::Workspace;
        const bool live = authoritative && !ctx.readOnlyEffects();
        if (!monitor || !encoding || !ctx.active() || !ctx.shouldRenderContent(false) ||
            !prepared.owner->ensure_current() || !g_pHyprRenderer ||
            (workspace && (!live || !source || !destination))) {
            return fail(error, "unavailable compositor scene shader context");
        }
        const auto size = extent(monitor->m_transformedSize.x, monitor->m_transformedSize.y);
        if (!size || (workspace && !same_encoding(source, destination))) {
            return fail(error, "incompatible scene shader endpoint dimensions or color encoding");
        }
        const auto lease = [&](const Image &image) -> GLuint {
            const auto tex = image ? image->getTexture() : nullptr;
            return tex && tex->m_texID && tex->m_type == Render::TEXTURE_RGBA &&
                           tex->m_transform == HYPRUTILS_TRANSFORM_NORMAL &&
                           !image->getMirrorTexture() && tex->m_size == monitor->m_transformedSize
                       ? tex->m_texID
                       : 0;
        };
        const Render::GL::CFramebufferBindingGuard bindings{g_pHyprRenderer->glBackend()};
        const auto &request = scene_environment(*state.program);
        const auto atlas_bytes = request.interactions && !request.channel.empty()
                                     ? DisturbanceAtlas::storage_capacity
                                     : 0U;
        const auto &input_encoding = workspace ? source : encoding;
        const auto format = alpha_format(input_encoding->m_drmFormat);
        const bool publish = request.publish;
        const auto publication_bytes =
            publish ? scene_bytes(size->width, size->height, format) : 0U;
        const bool create_black = !workspace && !state.black && live;
        const auto scene_ancillary = atlas_bytes + (state.black || create_black ? 4U : 0U);
        if (size != state.initialized_size) {
            if (!live || !state.instance.initialize(prepared.program,
                             size->width,
                             size->height,
                             error,
                             scene_ancillary + publication_bytes))
                return false;
            state.initialized_size = size;
        } else if ((publish || create_black) &&
                   !state.instance.fits_ancillary(scene_ancillary, publication_bytes)) {
            return fail(error, "published wallpaper and simulation exceed the instance budget");
        }
        if (create_black) {
            auto black =
                gl::retain_native(g_pHyprRenderer->createFB("hyprimate empty wallpaper input"));
            if (!black || !gl::allocate_framebuffer(*black, 1, 1, DRM_FORMAT_ABGR8888)) {
                return fail(error, "cannot allocate isolated wallpaper input");
            }
            const Render::GL::CFramebufferBindingGuard clear_bindings{g_pHyprRenderer->glBackend()};
            const auto saved = ctx.saveDrawState();
            g_pHyprRenderer->bindFB(ctx, black);
            ctx.m_data.fbSize = {1, 1};
            ctx.m_data.damage = CRegion{0, 0, 1, 1};
            ctx.m_data.clipBox = {};
            ctx.m_data.transformDamage = false;
            g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor(0, 0, 0, 0)});
            state.black = std::move(black);
        }
        const auto black = state.black ? state.black->getTexture()->m_texID : 0;
        const auto src = workspace ? lease(source) : black;
        const auto dst = workspace ? lease(destination) : black;
        if (!src || !dst) return fail(error, "invalid scene shader source lease");
        const Source input{.texture = src,
            .width = workspace ? size->width : 1U,
            .height = workspace ? size->height : 1U,
            .destination_texture = dst,
            .environment = environment};
        if (live) state.instance.advance(state.frame);
        const Box box{0, 0, double(size->width), double(size->height)};
        constexpr std::array<float, 4> FULL{0, 0, 1, 1};
        const auto report = [&](bool direct) {
            if (!live || state.last_direct == direct) return;
            state.last_direct = direct;
            LOG(Log::DEBUG,
                "[hyprimate] shader {} final={} width={} height={}",
                workspace ? "workspace" : "wallpaper",
                direct ? "direct" : "pooled",
                size->width,
                size->height);
        };
        if (!publish && prepared.program.can_composite_direct()) {
            ClipList clips;
            bool submitted = false;
            if (const auto target =
                    direct_target(ctx, input_encoding, box, *size, FULL, clips, submitted)) {
                const bool drawn = state.instance.render(input, *target, live, error);
                if (!drawn && submitted)
                    LOG(Log::WARN, "[hyprimate] direct scene submission failed: {}", error);
                if (drawn && submitted) report(true);
                return drawn || submitted;
            }
        }
        Image layer;
        if (publish) {
            const auto want = input_encoding->imageDescription();
            if (!want) return fail(error, "no image description for published wallpaper");
            if (state.publication && state.publication->imageDescription() &&
                state.publication->imageDescription()->value() == want->value() &&
                state.publication->m_drmFormat == format &&
                state.publication->m_size == monitor->m_transformedSize) {
                layer = state.publication;
            } else if (live) {
                layer = g_pHyprRenderer->createFB("hyprimate published wallpaper");
                if (!layer ||
                    !gl::allocate_framebuffer(*layer, size->width, size->height, format) ||
                    layer->m_drmFormat != format) {
                    return fail(
                        error, "cannot allocate published wallpaper in the required format");
                }
                layer->setImageDescription(want);
                layer = gl::retain_native(std::move(layer));
                if (!layer) return fail(error, "cannot retain published wallpaper");
            }
        } else {
            if (!monitor->resources() || !input_encoding->imageDescription()) {
                return fail(error, "no compositor scene work buffer owner");
            }
            const auto bytes = scene_bytes(size->width, size->height, format);
            if (!state.instance.fits_ancillary(scene_ancillary, bytes))
                return fail(error, "scene work buffer and simulation exceed the instance budget");
            const gl::FramebufferAllocationState allocation;
            layer = monitor->resources()->getUnusedWorkBuffer(
                format, input_encoding->imageDescription(), monitor->m_transformedSize);
            if (ctx.sceneResources())
                layer = ctx.sceneResources()->prepareWorkBuffer(std::move(layer));
        }
        const auto target = private_target(layer, *size, FULL);
        if (!target || layer == encoding || layer == source || layer == destination ||
            ((!publish || live) && !state.instance.render(input, *target, live, error)))
            return false;
        if (publish && layer != state.publication) {
            gl::release_native(state.publication, *prepared.owner);
            state.publication = layer;
        }
        CTexPassElement::SRenderData data;
        data.tex = layer->getTexture();
        data.box = {box.x, box.y, box.w, box.h};
        data.damage = ctx.m_data.damage;
        data.useProvidedDamage = true;
        g_pHyprRenderer->draw(ctx, data, data.damage);
        report(false);
        return true;
    }
}  // namespace hyprimate::shader

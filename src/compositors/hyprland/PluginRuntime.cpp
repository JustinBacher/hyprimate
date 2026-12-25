#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <aquamarine/output/Output.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/helpers/Color.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Context.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <lua.hpp>

#include "PluginRuntime.hpp"
#include "compositors/hyprland/EffectConfigLua.hpp"
#include "compositors/hyprland/RenderPassCleanup.hpp"
#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/perf/RuntimeProfiler.hpp"
#include "compositors/hyprland/shader/ShaderWallpaper.hpp"
#include "compositors/hyprland/shader/WindowRenderer.hpp"
#include "compositors/hyprland/window/AnimationCloseRenderer.hpp"
#include "compositors/hyprland/window/AnimationTransformer.hpp"
#include "compositors/hyprland/window/HyprAnimationCanvas.hpp"
#include "compositors/hyprland/window/HyprContinuationOutput.hpp"
#include "compositors/hyprland/window/HyprContinuationPresentation.hpp"
#include "compositors/hyprland/window/HyprStockContinuationOutput.hpp"
#include "compositors/hyprland/window/HyprWindowAnimationBinding.hpp"
#include "compositors/hyprland/window/HyprWindowPort.hpp"
#include "compositors/hyprland/window/StyleTypes.hpp"
#include "compositors/hyprland/window/swarm/SwarmStyle.hpp"
#include "compositors/hyprland/workspace/WorkspaceAnimation.hpp"
#include "diagnostics/SmokeEvidence.hpp"
#include "hyprland_config_generated.hpp"
#include "perf/LiveProfiler.hpp"
#include "shader/EffectSetup.hpp"
#include "shader/RegisteredEffects.hpp"
#include "shader/WorkspaceHostOptions.hpp"
#include "shared/Trace.hpp"
#include "window/ContinuationBroker.hpp"

namespace {
    constexpr const char *WOBBLE_MESSAGE =
        "[hyprimate] Disable decoration:wobble:enabled before enabling hyprimate";

    // Static storage: naming this pass during teardown must not allocate a
    // temporary std::string (the host removeAllOfType takes const std::string&).
    const std::string WINDOW_SOURCE_PASS{"hyprimate-window-source"};

    std::uint64_t initial_seed() {
        std::random_device entropy;
        return (std::uint64_t{entropy()} << 32U) | entropy();
    }

    // Gives the animation code the events and workspace effect that were prepared.
    void apply_effect_config(hyprimate::config::SConfig &config,
        const hyprimate::shader::EffectConfig &effects,
        const hyprimate::shader::PreparedEffects &prepared) {
        using hyprimate::shader::Event;
        const auto of = [&](Event event) -> const auto & {
            return prepared[static_cast<std::size_t>(event)];
        };
        config.style = hyprimate::config::Style::Shader;
        config.open.enabled = of(Event::Open).enabled;
        config.close.enabled = of(Event::Close).enabled;
        config.movement.enabled = of(Event::Move).enabled || of(Event::Resize).enabled;
        config.movement.workspaceMovement = effects.workspace_movement;
        config.enabled = config.open.enabled || config.close.enabled || config.movement.enabled;
        config.duringWorkspaceSwitch = effects.during_workspace_switch;
        const auto &workspace = of(Event::Workspace);
        config.workspace.enabled = workspace.enabled && workspace.package;
        config.workspace.effect = workspace.workspace_host.empty() ? workspace.path : "";
        config.workspace.effectParameters = "{}";
        config.workspace.effectDuration = workspace.duration_ms;
        hyprimate::backend::apply_workspace_host(config.workspace, workspace);
    }

    std::array<PackageRouteModule::Request, PackageRouteModule::EVENT_COUNT> effect_requests(
        const hyprimate::shader::PreparedEffects &prepared) {
        using hyprimate::shader::Event;
        constexpr auto move = static_cast<std::size_t>(Event::Move),
                       resize = static_cast<std::size_t>(Event::Resize);
        const auto fill = [](auto &request, const hyprimate::shader::PreparedEffect &effect) {
            request.path = effect.path;
            request.effect = effect.effect;
            request.package = effect.package;
            request.values = effect.values;
            for (const auto &[name, value] : effect.host)
                if (name == "sprite") {
                    request.asset_key = std::get<std::string>(value);
                    request.asset_hook = sprite_asset_hook();
                }
        };
        std::array<PackageRouteModule::Request, PackageRouteModule::EVENT_COUNT> requests;
        for (std::size_t i = 0; i < requests.size(); ++i) {
            const auto &effect = prepared[i];
            if (!effect.package || effect.translation_only) continue;
            fill(requests[i], effect);
            requests[i].duration = effect.natural ? -1.0 : effect.duration_ms;
            // Lets a natural effect also run for a time the user chose.
            requests[i].configured_style =
                effect.package->window_timing == hyprimate::shader::WindowTiming::Natural;
        }
        if (const auto &effect = prepared[resize]; effect.translation_only) {
            const auto &movement = prepared[move];
            // The same effect and options continue in the movement's own instance.
            requests[move].translated_resize =
                requests[move].configured_style && movement.path == effect.path &&
                movement.values == effect.values && movement.host == effect.host;
            if (!requests[move].translated_resize)
                fill(requests[move].translated_resize_move.emplace(), effect);
        }
        return requests;
    }

}  // namespace

class CPluginRuntime::Impl {
  public:
    explicit Impl(HANDLE handle);
    ~Impl();
    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;
    Impl(Impl &&) = delete;
    Impl &operator=(Impl &&) = delete;

  private:
    void initialize();
    void shutdown() noexcept;
    void configure(bool refresh_effects = false);
    [[nodiscard]] std::array<std::optional<hyprimate::config::Style>,
        PackageRouteModule::EVENT_COUNT>
    event_styles() const;
    void apply_animation_policy(
        const std::array<std::optional<hyprimate::config::Style>, PackageRouteModule::EVENT_COUNT>
            &styles);
    void update_inert();
    void configure_workspace(bool force = false);
    void configure_wallpaper(bool force = false);
    void reload();
    void read_config(bool refresh = false);
    bool set_effects(lua_State *state);
    static int lua_configure(lua_State *state);
    void render_pre(const PHLMONITOR &monitor);
    void render_stage(const Event::SRenderStageEvent &event);
    void restore_scanout();
    bool needs_frame(hyprimate::animation::MonitorId monitor) const;
    void notify(const std::string &text) const;

    hyprimate::animation::StyleResources<ProductionStyles> m_resources;
    CHyprWindowPort m_port;
    hyprimate::shader::ShaderWallpaper m_wallpaper{m_port};
    std::unique_ptr<hyprimate::animation::ContinuationBroker> m_continuation_broker;
    std::unique_ptr<CHyprContinuationBase> m_continuation;
    std::unique_ptr<CHyprContinuationPresentation> m_continuation_presentation;
    HyprWindowAnimations m_animations{m_port, m_resources, initial_seed()};
    HANDLE m_handle;
    hyprimate::config::SConfigValues m_values;
    hyprimate::config::SConfig m_config;
    // Lua calls a plain C function, so the running plugin is found through this.
    static inline Impl *s_lua_owner = nullptr;
    // What configure() set; unset uses the registered settings.
    std::optional<hyprimate::shader::EffectConfig> m_effect_config;
    // The configuration m_effects was prepared from.
    std::optional<hyprimate::shader::EffectConfig> m_prepared_config;
    hyprimate::shader::PreparedEffects m_effects;
    bool m_workspace_changed = false;
    bool m_config_loading = false;
    CConfigValue<Config::INTEGER> m_wobble{"decoration:wobble:enabled"};
    bool m_inert = false;
    bool m_close_available = false;
    hyprimate::animation::FrameId m_frame = 0;
    std::vector<PHLMONITORREF> m_inhibited;
    std::unique_ptr<CAnimationCloseRenderer> m_close;
    std::unique_ptr<CWorkspaceAnimation> m_workspace;
    std::optional<hyprimate::config::SWallpaperSettings> m_wallpaper_request;
    struct BackendRequestKey {
        decltype(m_config.style) style;
        std::array<PackageRouteModule::Request, PackageRouteModule::EVENT_COUNT> requests;
        bool operator==(const BackendRequestKey &) const = default;
    };
    std::optional<BackendRequestKey> m_backend_request;
    std::set<std::string> m_backend_warnings;
    std::unique_ptr<hyprimate::perf::RuntimeProfiler> m_profiler;
    CHyprSignalListener m_open, m_close_event, m_destroy, m_pre_checks, m_pre, m_stage;
    CHyprSignalListener m_reload, m_pre_reload, m_config_refresh, m_monitor_layout,
        m_monitor_removed;
};

CPluginRuntime::Impl::Impl(HANDLE handle) : m_handle(handle) {
    try {
        initialize();
    } catch (...) {
        // Member destructors run after this catch; retire host-owned state first.
        // shutdown() attempts every step and reports failures without throwing;
        // the construction failure stays primary.
        const auto original = std::current_exception();
        shutdown();
        std::rethrow_exception(original);
    }
}

void CPluginRuntime::Impl::initialize() {
    m_port.bind(m_animations);
    m_resources.get<PackageRouteModule>().wallpaper = &m_wallpaper;
#ifdef HYPRIMATE_DIAGNOSTICS
    if (hyprimate::smoke_evidence::enabled())
        std::fprintf(stderr, "[hyprimate] smoke-evidence ready\n");
#endif
    m_continuation_broker = std::make_unique<hyprimate::animation::ContinuationBroker>();
#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    // The private fence host is a parity control; stock hosts are chosen below when it is
    // unavailable.
    m_continuation =
        std::make_unique<CHyprFenceContinuationOutput>(m_handle, m_port, *m_continuation_broker);
    m_port.bind_continuation(m_continuation.get());
#endif
    hyprimate::config::registerConfigValues(m_handle, m_values);
    m_config = hyprimate::config::readConfig(m_values);
    if (m_config.enabled && *m_wobble != 0) {
        notify(WOBBLE_MESSAGE);
        throw std::runtime_error(WOBBLE_MESSAGE);
    }
    m_close = std::make_unique<CAnimationCloseRenderer>(m_handle, m_animations, m_port);
    std::string error;
    m_close_available = m_close->install(error);
    if (!m_close_available) {
        notify("[hyprimate] close transitions unavailable: " + error);
    }
    m_workspace = std::make_unique<CWorkspaceAnimation>(m_handle, m_port);
    m_workspace->set_prepare_capture([this](const PHLMONITOR &monitor) {
        return !monitor || m_animations.prepare_workspace_capture(m_port.monitor_identity(monitor));
    });
    error.clear();
    if (!m_workspace->install(error)) {
        notify("[hyprimate] workspace transitions unavailable: " + error);
    }
    read_config(true);
    configure_workspace();
    configure_wallpaper();
    configure();

    m_open = Event::bus()->m_events.window.openLate.listen([this](const PHLWINDOW &window) {
        if (window) {
            const hyprimate::perf::OutsideOutputScope acquisition{
                m_port.monitor_identity(window->m_monitor.lock()), "open"};
            m_animations.track(PHLWINDOWREF{window});
            m_port.track_pre_unmap(window);
        }
    });
    m_close_event = Event::bus()->m_events.window.close.listen([this](const PHLWINDOW &window) {
        if (window) {
            const hyprimate::perf::OutsideOutputScope acquisition{
                m_port.monitor_identity(window->m_monitor.lock()), "close"};
            m_animations.close(
                m_port.identity(PHLWINDOWREF{window}), hyprimate::animation::Clock::now());
        }
    });
    m_destroy = Event::bus()->m_events.window.destroy.listen(
        [this](const PHLWINDOWREF &window) { m_animations.destroyed(m_port.identity(window)); });
    m_pre_checks =
        Event::bus()->m_events.render.preChecks.listen([this](const PHLMONITOR &monitor) {
            m_workspace->on_render_pre_checks(monitor);
            if (!monitor || monitor->m_solitaryClient.expired() ||
                !needs_frame(m_port.monitor_identity(monitor))) {
                return;
            }
            if (std::ranges::none_of(
                    m_inhibited, [&](const auto &item) { return item.lock() == monitor; })) {
                m_inhibited.emplace_back(monitor);
            }
            monitor->m_solitaryClient.reset();
        });
    m_monitor_layout = Event::bus()->m_events.monitor.layoutChanged.listen([this] {
        if (m_continuation) m_continuation->revoke_all();
        m_workspace->clear();
        for (const auto &monitor : State::monitorState()->monitors()) {
            m_animations.monitor_changed(m_port.monitor_identity(monitor));
        }
        restore_scanout();
    });
    m_monitor_removed =
        Event::bus()->m_events.monitor.preRemoved.listen([this](const PHLMONITOR &monitor) {
            if (m_continuation) m_continuation->remove_monitor(monitor);
            m_workspace->remove_monitor(monitor);
            m_port.forget_workspace_switch(monitor);
            m_animations.monitor_removed(m_port.monitor_identity(monitor));
            restore_scanout();
        });
    m_pre = Event::bus()->m_events.render.pre.listen(
        [this](const PHLMONITOR &monitor) { render_pre(monitor); });
    m_stage = Event::bus()->m_events.render.stage.listen(
        [this](const Event::SRenderStageEvent &event) { render_stage(event); });
    m_pre_reload = Event::bus()->m_events.config.preReload.listen([this] {
        m_effect_config.reset();
        m_config_loading = true;
    });
    s_lua_owner = this;
    if (!HyprlandAPI::addLuaFunction(m_handle, "hyprimate", "configure", &lua_configure))
        notify("[hyprimate] Lua configure function unavailable");
    m_reload = Event::bus()->m_events.config.reloaded.listen([this] { reload(); });
    // In 0.57 dynamic hl.config() writes schedule a property refresh even for plugin keys
    // with no compositor refresh bits. Don't read/parse every style's settings every frame.
    m_config_refresh = Event::bus()->m_events.config.props_refreshed.listen([this](bool) {
        read_config();
        update_inert();
        configure_workspace();
        configure_wallpaper();
        configure();
    });
    for (const auto &window : Desktop::windowState()->windows()) {
        if (window) {
            m_animations.track(PHLWINDOWREF{window});
            m_port.track_pre_unmap(window);
        }
    }
    bool continuation_installed = false;
#if defined(HYPRIMATE_CONTINUATION_WITNESS) && defined(HYPRIMATE_HAS_CONTINUATION_FENCE)
    m_continuation_presentation = std::make_unique<CHyprContinuationPresentation>(*m_continuation);
    continuation_installed = m_continuation->install();
    std::fprintf(stderr,
        "[hyprimate] private continuation fence %s\n",
        continuation_installed ? "installed" : "unavailable");
    if (!continuation_installed) {
        m_continuation_presentation.reset();
        m_port.bind_continuation(nullptr);
        m_continuation.reset();
    }
#elif defined(HYPRIMATE_CONTINUATION_WITNESS)
    std::fprintf(stderr, "[hyprimate] private continuation fence unavailable\n");
#endif
    if (!continuation_installed) {
        // Stock Hyprland: ordinary render hooks with native-parity, post-windows wakes.
        m_continuation = std::make_unique<CHyprStockContinuationOutput>(
            m_handle, m_port, *m_continuation_broker, m_wallpaper);
        m_port.bind_continuation(m_continuation.get());
        m_continuation_presentation =
            std::make_unique<CHyprContinuationPresentation>(*m_continuation);
        continuation_installed = m_continuation->install();
#if defined(HYPRIMATE_DIAGNOSTICS) || defined(HYPRIMATE_CONTINUATION_WITNESS)
        std::fprintf(stderr,
            "[hyprimate] stock continuation host %s\n",
            continuation_installed ? "installed" : "unavailable");
#endif
    }
    m_profiler = std::make_unique<hyprimate::perf::RuntimeProfiler>(m_handle,
        m_port,
        [this](std::uint64_t monitor) { m_animations.profile_frame_presented(monitor); });
}

CPluginRuntime::Impl::~Impl() {
    // Destructors are implicitly noexcept; shutdown() must never throw.
    // Fail-closed host disarm failures are logged and abort unload.
    shutdown();
}

// Allocation-free attempt helper for teardown.
// critical=true: fail-closed host disarm (listener, hook, pass, transformer).
// critical=false: recoverable (non-ownership damage/schedule/recheck).
// Logs via fixed fprintf; never allocates; never skips later steps.
// Note: unique_ptr::reset is noexcept; this helper cannot intercept
// exceptions from the deleter's destructor, only from the explicit call.
template <class F>
static inline void attempt(const char *label, bool critical, F &&op, bool &fatal_failure) {
    try {
        op();
    } catch (...) {
        std::fprintf(stderr, "[hyprimate] %s: %s\n", critical ? "Fatal" : "Recoverable", label);
        if (critical) {
            fatal_failure = true;
        }
    }
}

void CPluginRuntime::Impl::shutdown() noexcept {
    // Fail-closed host disarm steps: any failure means host callbacks/passes/
    // transformers/hooks remain armed; unload must be aborted.
    // Recoverable steps: non-ownership damage/schedule/recheck; reported only.
    // This function never throws.

    CAnimationTransformer::release_filled_surfaces();

    bool fatal_failure = false;
    if (s_lua_owner == this) s_lua_owner = nullptr;

    // 1. Event listeners - host deregistration (fail-closed)
    for (auto *listener : {&m_open,
             &m_close_event,
             &m_destroy,
             &m_pre_checks,
             &m_pre,
             &m_stage,
             &m_reload,
             &m_pre_reload,
             &m_config_refresh,
             &m_monitor_layout,
             &m_monitor_removed}) {
        attempt(
            "deregister event listener", true, [listener] { listener->reset(); }, fatal_failure);
    }

    // 2. Close animation unhook - host callback deregistration (fail-closed)
    if (m_close) {
        attempt("unhook close animation", true, [this] { m_close->unhook(); }, fatal_failure);
    }

    // 3. Port disconnect - host callback deregistration (fail-closed)
    attempt("disconnect port", true, [this] { m_port.disconnect(); }, fatal_failure);

    // 4. Continuation shutdown - host pass/hook deregistration (fail-closed)
    if (m_continuation) {
        attempt(
            "shutdown continuation", true, [this] { m_continuation->shutdown(); }, fatal_failure);
    }

    // 5. Continuation presentation/bind - host pass/hook deregistration (fail-closed)
    attempt(
        "reset continuation presentation",
        true,
        [this] { m_continuation_presentation.reset(); },
        fatal_failure);
    attempt(
        "bind null continuation",
        true,
        [this] { m_port.bind_continuation(nullptr); },
        fatal_failure);

    // 6. Continuation broker shutdown - host callback deregistration (fail-closed)
    if (m_continuation_broker) {
        attempt(
            "shutdown continuation broker",
            true,
            [this] { m_continuation_broker->shutdown(); },
            fatal_failure);
    }

    // 7. Profiler reset - owns registered host commands (fail-closed)
    attempt("reset profiler", true, [this] { m_profiler.reset(); }, fatal_failure);

    // 8. Workspace shutdown - host hook/pass deregistration (fail-closed)
    if (m_workspace) {
        attempt(
            "shutdown workspace animation",
            true,
            [this] { m_workspace->shutdown(); },
            fatal_failure);
    }

    // 9. Wallpaper shutdown - purges host pass (fail-closed)
    attempt("shutdown wallpaper", true, [this] { m_wallpaper.shutdown(); }, fatal_failure);

    // 10. Remove window source pass - host pass deregistration (fail-closed)
    attempt(
        "remove window source pass",
        true,
        [] { hyprimate::hyprland::remove_queued_pass(WINDOW_SOURCE_PASS); },
        fatal_failure);

    // 11. Detach transformers - host transformer deregistration (fail-closed)
    attempt(
        "detach transformers", true, [this] { m_animations.detach_transformers(); }, fatal_failure);

    // 12. End all animations - owned resource, recoverable
    attempt("end_all animations", false, [this] { m_animations.end_all(); }, fatal_failure);

    // 13. Release alpha matte - owned resource, recoverable
    attempt(
        "release window alpha matte",
        false,
        [] { hyprimate::shader::release_window_alpha_matte(); },
        fatal_failure);

    // 14. Recheck solitary monitors - host schedule/recheck (recoverable)
    for (const auto &entry : m_inhibited) {
        attempt(
            "recheckSolitary monitor",
            false,
            [&entry] {
                if (const auto monitor = entry.lock()) monitor->recheckSolitary();
            },
            fatal_failure);
    }

    // Fail-closed: if any host disarm step failed, abort unload.
    // std::abort() terminates the compositor process.
    if (fatal_failure) {
        std::fprintf(stderr,
            "[hyprimate] Compositor abort: host disarm incomplete, cannot unload cleanly\n");
        std::abort();
    }
}

void CPluginRuntime::Impl::notify(const std::string &text) const {
    HyprlandAPI::addNotification(m_handle, text, CHyprColor(1.F, 0.35F, 0.2F, 1.F), 10000.F);
}

std::array<std::optional<hyprimate::config::Style>, PackageRouteModule::EVENT_COUNT>
CPluginRuntime::Impl::event_styles() const {
    std::array<std::optional<hyprimate::config::Style>, PackageRouteModule::EVENT_COUNT> styles{};
    const auto &resources = m_resources.get<PackageRouteModule>();
    const auto overrides = PackageRouteModule::event_overrides(resources);
    constexpr auto move = static_cast<std::size_t>(hyprimate::shader::Event::Move);
    for (std::size_t index = 0; index < overrides.size(); ++index) {
        // Configured Open/Close are fallbacks, but configured Move participates
        // in motion routing even if package preparation failed.
        const bool claimed = resources.prepared[index].configured_style
                                 ? index == move && m_config.movement.enabled
                                 : overrides[index];
        if (claimed) styles[index] = PackageRouteModule::KIND;
    }
    return styles;
}

void CPluginRuntime::Impl::apply_animation_policy(
    const std::array<std::optional<hyprimate::config::Style>, PackageRouteModule::EVENT_COUNT>
        &styles) {
    const auto event_enabled = [this](hyprimate::shader::Event event) {
        return m_effects[static_cast<std::size_t>(event)].enabled;
    };
    m_animations.configure({.style = hyprimate::window::window_runtime_style(m_config.style),
        .open_style = styles[0],
        .close_style = styles[1],
        .move_style = styles[2],
        .resize_style = styles[3],
        .enabled = m_config.enabled,
        .inert = m_inert,
        .opening = m_config.open.enabled,
        .movement = m_config.movement.enabled,
        .closing = m_config.close.enabled,
        .workspace_movement = m_config.movement.workspaceMovement,
        .during_workspace_switch = m_config.duringWorkspaceSwitch,
        .close_available = m_close_available,
        .move_enabled = event_enabled(hyprimate::shader::Event::Move),
        .resize_enabled = event_enabled(hyprimate::shader::Event::Resize)});
    m_port.set_pre_unmap_enabled(
        !m_inert && m_config.enabled && m_config.close.enabled && m_close_available);
}

void CPluginRuntime::Impl::configure(bool refresh_effects) {
    if (m_continuation && (!m_config.enabled || m_inert)) m_continuation->revoke_all();
    constexpr std::array eventNames{"open: ", "close: ", "move: ", "resize: "};
    auto shader_requests = effect_requests(m_effects);
    // Re-arm warning suppression only on an actual backend request change
    // (or a forced reload), never on an unchanged props refresh. Compare
    // in place and copy the key only on a change.
    const bool requestUnchanged = !refresh_effects && m_backend_request &&
                                  m_backend_request->style == m_config.style &&
                                  m_backend_request->requests == shader_requests;
    if (!requestUnchanged) {
        m_backend_warnings.clear();
        m_backend_request = BackendRequestKey{m_config.style, shader_requests};
    }
    const auto errors = PackageRouteModule::refresh(
        m_resources.get<PackageRouteModule>(), std::move(shader_requests), refresh_effects);
    for (std::size_t index = 0; index < errors.size(); ++index) {
        if (!errors[index].empty()) {
#ifdef HYPRIMATE_DIAGNOSTICS
            if (hyprimate::smoke_evidence::enabled())
                std::fprintf(stderr,
                    "[hyprimate] external effect %s%s\n",
                    eventNames[index],
                    errors[index].c_str());
#endif
            const std::string warningKey = std::string{eventNames[index]} + errors[index];
            if (m_backend_warnings.insert(warningKey).second) {
                LOG(Log::WARN,
                    "[hyprimate] package backend for {} unavailable, leaving normal "
                    "compositor presentation: {}",
                    eventNames[index],
                    errors[index]);
                notify(std::string{"[hyprimate] external effect "} + eventNames[index] +
                       errors[index]);
            }
        }
    }
    const auto &selections = m_resources.get<PackageRouteModule>();
    std::set<std::string_view> effects;
    for (const auto &selection : selections.prepared)
        if (selection.program) effects.insert(selection.effect);
    if (selections.configured_move.program) effects.insert(selections.configured_move.effect);
    m_port.effect_handoff().enable(effects.size() > 1);
    apply_animation_policy(event_styles());
}

void CPluginRuntime::Impl::configure_workspace(bool force) {
    m_workspace->configure(m_config.workspace, force || std::exchange(m_workspace_changed, false));
}

void CPluginRuntime::Impl::configure_wallpaper(bool force) {
    const auto &options = m_config.wallpaper;
    if (force || m_wallpaper_request != options) {
        m_wallpaper.configure(options.effect,
            options.effectParameters,
            options.effectDuration,
            options.sourceNamespace);
        m_wallpaper_request = options;
    }
}

void CPluginRuntime::Impl::update_inert() {
    const bool inert = m_config.enabled && *m_wobble != 0;
    if (inert && !m_inert) {
        notify(WOBBLE_MESSAGE);
    }
    m_inert = inert;
}

void CPluginRuntime::Impl::read_config(bool refresh) {
    m_config = hyprimate::config::readConfig(m_values);
    hyprimate::shader::OptionValues options;
    hyprimate::config::visitEffectOptions(
        m_values, [&](std::string_view path, hyprimate::config::EffectOptionValue value) {
            std::visit([&](auto &&item) { options.emplace_back(path, std::move(item)); },
                std::move(value));
        });
    auto config = m_effect_config ? *m_effect_config
                                  : hyprimate::shader::registered_effects(m_config, options);
    if (refresh || m_prepared_config != config) {
        m_effects = hyprimate::shader::prepare_effects(config, hyprimate::shader::effect_roots());
        std::set<std::string> errors;
        for (const auto &effect : m_effects)
            if (!effect.error.empty() && errors.insert(effect.error).second) {
                LOG(Log::WARN, "[hyprimate] {}", effect.error);
                notify("[hyprimate] " + effect.error);
            }
        const auto &workspace =
            m_effects[static_cast<std::size_t>(hyprimate::shader::Event::Workspace)];
        m_workspace->set_effect(workspace.path, workspace.package, workspace.values);
        m_workspace_changed = true;
        m_prepared_config = std::move(config);
    }
    apply_effect_config(m_config, *m_prepared_config, m_effects);
}

// Returns false with an error message on the Lua stack.
bool CPluginRuntime::Impl::set_effects(lua_State *state) {
    std::string error;
    try {
        if (auto config = hyprimate::config::read_effect_config(state)) {
            m_effect_config = std::move(*config);
            // While Hyprland reads its configuration, the reload event applies the result.
            if (!m_config_loading) reload();
            return true;
        } else
            error = std::move(config.error());
    } catch (const std::exception &exception) {
        error = exception.what();
    }
    error.insert(0, "hyprimate: ");
    lua_pushlstring(state, error.data(), error.size());
    return false;
}

int CPluginRuntime::Impl::lua_configure(lua_State *state) {
    if (!s_lua_owner) return luaL_error(state, "hyprimate is not loaded");
    // lua_error() skips destructors, so set_effects() has destroyed its objects by now.
    return s_lua_owner->set_effects(state) ? 0 : lua_error(state);
}

void CPluginRuntime::Impl::reload() {
    if (m_continuation) m_continuation->revoke_all();
    const auto started = std::chrono::steady_clock::now();
    m_config_loading = false;
    read_config(true);
    update_inert();
    configure_workspace(true);
    configure_wallpaper(true);
    m_animations.reload();
    configure(true);
    restore_scanout();
    LOG(Log::DEBUG,
        "[hyprimate] plugin reload_us={}",
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started)
            .count());
}

void CPluginRuntime::Impl::render_pre(const PHLMONITOR &monitor) {
    CAnimationTransformer::settle_filled_surfaces();
    HYPRIMATE_TRACE_FRAME_MARK("Hyprimate compositor");
    HYPRIMATE_TRACE_ZONE("Hyprimate frame pre-render");
    if (m_profiler) m_profiler->output_pre(monitor);
    hyprimate::gl::collect_native_resources();
    restore_scanout();
    if (monitor) {
        if (!m_config.duringWorkspaceSwitch) {
            m_port.update_workspace_switch(monitor, m_workspace->turn_active(monitor));
        }
        const hyprimate::animation::FrameStamp stamp{.monitor = m_port.monitor_identity(monitor),
            .frame = ++m_frame,
            .now = hyprimate::animation::Clock::now()};
#ifdef HYPRIMATE_DIAGNOSTICS
        if (hyprimate::smoke_evidence::enabled())
            hyprimate::smoke_evidence::prepare(stamp.monitor, stamp.frame);
#endif
        if (m_continuation) m_continuation->frame(monitor, stamp);
        m_port.effect_handoff().damage(monitor, stamp.monitor);
        m_animations.frame(stamp);
    }
    m_workspace->on_render_pre(monitor);
}

void CPluginRuntime::Impl::render_stage(const Event::SRenderStageEvent &event) {
    HYPRIMATE_TRACE_ZONE("Hyprimate compositor render pass");
    HYPRIMATE_TRACE_GPU_FRAME_BEGIN(event.stage == RENDER_BEGIN && event.context &&
                                    event.context->get().active() &&
                                    static_cast<bool>(event.context->get().m_data.currentFB));
    if (m_profiler) {
        if (event.stage == RENDER_BEGIN) {
            bool normal = false;
            if (event.monitor && event.context) {
                const auto &ctx = event.context->get();
                normal = ctx.active() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
                         !ctx.m_renderingSnapshot && !ctx.m_renderingCapture &&
                         !ctx.readOnlyEffects() && ctx.m_data.pMonitor.lock() == event.monitor;
            }
            m_profiler->output_begin(event.monitor, normal);
        }
    }
#ifdef HYPRIMATE_DIAGNOSTICS
    if (!event.monitor && event.stage == RENDER_POST && hyprimate::smoke_evidence::enabled())
        hyprimate::smoke_evidence::clear();
#endif
    if (!event.monitor) {
        if (m_profiler && event.stage == RENDER_POST) m_profiler->output_post(event.monitor);
        return;
    }
    const auto monitorValue = m_port.monitor_identity(event.monitor);
#ifdef HYPRIMATE_DIAGNOSTICS
    if (hyprimate::smoke_evidence::enabled()) {
        if (event.stage == RENDER_BEGIN) {
            const void *context = nullptr;
            if (event.context) {
                auto &ctx = event.context->get();
                if (ctx.active() && ctx.m_mode == Render::RENDER_MODE_NORMAL &&
                    !ctx.m_renderingSnapshot && !ctx.m_renderingCapture && !ctx.readOnlyEffects() &&
                    ctx.m_data.pMonitor.lock() == event.monitor)
                    context = &ctx;
            }
            hyprimate::smoke_evidence::begin(monitorValue, context);
        } else if (event.stage == RENDER_POST) {
            hyprimate::smoke_evidence::end(monitorValue);
        }
    }
#endif
    if (m_continuation && event.stage == RENDER_BEGIN && event.context) {
        m_continuation->render_begin(event.monitor, event.context->get());
    } else if (m_continuation && event.stage == RENDER_POST) {
        m_continuation->render_end(event.monitor);
    }
    if (event.stage == RENDER_POST_WALLPAPER && event.context) {
        CHyprAnimationCanvas canvas{event.context->get(), m_port.canvas_resources()};
        m_animations.before_windows(monitorValue, canvas);
        if (m_continuation)
            m_continuation->plan(event.monitor,
                event.context->get(),
                hyprimate::shader::ContinuationPlanStage::PostWallpaper);
    } else if (event.stage == RENDER_PRE_WINDOW && event.context) {
        auto &ctx = event.context->get();
        if (const auto window = ctx.m_data.currentWindow.lock()) {
            if (m_close_available && ctx.m_renderingSnapshot) {
                m_close->note_monitor_snapshot(window, event.monitor, ctx);
            }
            CHyprAnimationCanvas canvas{ctx, m_port.canvas_resources()};
            m_animations.before_window(
                m_port.identity(PHLWINDOWREF{window}), canvas, monitorValue, m_frame);
            if (m_continuation) m_continuation->before_window(event.monitor, ctx, window);
        }
    } else if (event.stage == RENDER_POST_WINDOWS && event.context) {
        CHyprAnimationCanvas canvas{event.context->get(), m_port.canvas_resources()};
        m_animations.after_windows(monitorValue, canvas);
        if (m_continuation)
            m_continuation->plan(event.monitor,
                event.context->get(),
                hyprimate::shader::ContinuationPlanStage::PostWindows);
    } else if (m_close_available && event.stage == RENDER_BEGIN && event.context) {
        m_close->begin_monitor_frame(event.monitor, event.context->get());
    } else if (m_close_available && event.stage == RENDER_LAST_MOMENT && event.context) {
        m_close->finish_monitor_frame(event.monitor, event.context->get());
    } else if (event.stage == RENDER_POST && needs_frame(monitorValue)) {
        event.monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }
    if (m_profiler && event.stage == RENDER_POST) m_profiler->output_post(event.monitor);
}

bool CPluginRuntime::Impl::needs_frame(hyprimate::animation::MonitorId monitor) const {
    return m_animations.needs_frame(monitor) ||
           (m_continuation && m_continuation->needs_frame(monitor));
}

void CPluginRuntime::Impl::restore_scanout() {
    std::erase_if(m_inhibited, [this](const auto &entry) {
        const auto monitor = entry.lock();
        if (!monitor) {
            return true;
        }
        if (needs_frame(m_port.monitor_identity(monitor))) {
            return false;
        }
        monitor->recheckSolitary();
        return true;
    });
}

CPluginRuntime::CPluginRuntime(HANDLE handle) : m_impl(std::make_unique<Impl>(handle)) {
}
CPluginRuntime::~CPluginRuntime() {
    m_impl.reset();  // Drop caches and pending animations before collecting their host references.
    hyprimate::gl::finish_native_resources();
}

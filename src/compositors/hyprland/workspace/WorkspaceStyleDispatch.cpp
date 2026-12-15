#include <concepts>

#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "shader/PackageSelection.hpp"
#include "shader/WorkspaceBackendParameters.hpp"

using hyprimate::shader::WorkspaceCaptureProfile;
using hyprimate::shader::WorkspaceCaptureTiming;

CWorkspaceAnimation::Impl::Impl(HANDLE handle, CHyprWindowPort &port)
    : m_handle(handle), m_window_port(port) {
    m_styles.for_each([this]<class Style>(auto &resources) {
        const auto CHANGED = [this] {
            if (m_last_settings && m_last_settings->style == Style::KIND) {
                m_turns.reload();
                m_settings_changed = true;
                configure(*m_last_settings, false);
            }
        };
        if constexpr (requires { resources.curves.install(m_handle, CHANGED); }) {
            if (!resources.curves.install(m_handle, CHANGED)) {
                HyprlandAPI::addNotification(m_handle,
                    "[hyprimate] Workspace style Lua curve registration unavailable",
                    CHyprColor(1.F, 0.35F, 0.2F, 1.F),
                    10000.F);
            }
        }
    });
}

bool CWorkspaceAnimation::Impl::request_enabled() {
    if (m_style_capabilities.planes.native_direction && m_last_settings &&
        m_last_settings->enabled && !m_capture_activity.busy() && mutation_depth() == 0) {
        // Native animation settings can change without a plugin config callback.
        // Refresh once at request admission, never in the output-frame loop.
        const auto KEEP_ALIVE = shared_from_this();
        if (m_effect_config.policy.native_timing) {
            if (m_package_timing.update()) {
                m_settings_changed = true;
                configure(*m_last_settings, false);
            }
            return HookBridge::active<Impl>() == this && m_turns.enabled();
        }
        m_styles.for_each([&]<class Style>(auto &resources) {
            if constexpr (requires { Style::refresh_timing(resources); }) {
                if (Style::KIND == m_style_kind && Style::refresh_timing(resources)) {
                    m_settings_changed = true;
                    configure(*m_last_settings, false);
                }
            }
        });
        return HookBridge::active<Impl>() == this && m_turns.enabled();
    }
    return m_turns.enabled();
}

void CWorkspaceAnimation::Impl::configure(
    const hyprimate::config::SWorkspaceSettings &requested, bool force) {
    const auto keep_alive = shared_from_this();
    if (!force && !m_settings_changed && m_last_settings == requested) {
        return;
    }
    const auto settings = requested;
    const auto *previous = m_last_settings ? &*m_last_settings : nullptr;
    bool native_changed =
        !previous || previous->enabled != settings.enabled || previous->style != settings.style;
    if (!native_changed) {
        m_styles.for_each([&]<class Style>(auto & /*resources*/) {
            if (settings.style == Style::KIND) {
                native_changed = Style::options(*previous) != Style::options(settings);
            }
        });
    }
    auto lifecycle = m_lifecycle;
    if (native_changed) {
        lifecycle = ++m_lifecycle;
        if (m_capture_activity.busy()) {
            m_turns.clear();
        }
    }
    const bool EXPLICIT_EFFECT = !settings.effect.empty() && settings.effectDuration > 0.0;
    std::string effective_effect = EXPLICIT_EFFECT ? settings.effect : std::string{};
    std::string effective_parameters = settings.effectParameters;
    double effective_duration_ms = settings.effectDuration;
    // A style may prepare its automatic bundle from its own options instead of
    // mapped manifest parameters; explicit effects always use the generic path.
    bool style_bundle = false;
    bool same_style_options = false;
    m_styles.for_each([&]<class Style>(auto & /*resources*/) {
        if constexpr (requires { &Style::prepare_bundled_package; }) {
            if (Style::KIND == settings.style && !EXPLICIT_EFFECT) {
                style_bundle = true;
                same_style_options =
                    previous && Style::options(*previous) == Style::options(settings);
            }
        }
    });
    const bool STYLE_BUNDLE = style_bundle;
    if (effective_effect.empty()) {
        if (const auto selector = hyprimate::backend::bundled_workspace_selector(settings)) {
            effective_effect = *selector;
            effective_duration_ms = hyprimate::backend::workspace_backend_duration_ms(settings);
        }
    }
    const double EFFECT_DURATION = effective_duration_ms / 1000.0;
    const bool SAME_EFFECT =
        !STYLE_BUNDLE && previous && previous->enabled && previous->effectDuration > 0.0 &&
        previous->effect == effective_effect && previous->effectParameters == effective_parameters;
    // Program fields are prepared locally and published below together with
    // the policy derived from the program. No callback runs between the
    // preparation branches and publication, so a reentrant reader sees either
    // the whole previous config or the whole new one, never a torn program.
    auto prepared_program = m_effect_config.program;
    double prepared_duration = m_effect_config.duration;
    std::pair<std::string, std::string> prepared_request = m_effect_config.request;
    const bool MATCHES_PREPARED =
        m_effect_config.program && m_effect_config.request.first == effective_effect &&
        m_effect_config.request.second == effective_parameters &&
        m_effect_config.style_bundle == STYLE_BUNDLE && (!STYLE_BUNDLE || same_style_options) &&
        (EXPLICIT_EFFECT || !native_changed);
    if (!settings.enabled || effective_effect.empty() || !std::isfinite(EFFECT_DURATION) ||
        EFFECT_DURATION <= 0.0) {
        prepared_program.reset();
        prepared_duration = 0.0;
        prepared_request = {};
    } else if (!force && MATCHES_PREPARED) {
        prepared_duration = EFFECT_DURATION;
    } else if (force || !SAME_EFFECT) {
        std::string error;
        auto effect = [&]() -> std::shared_ptr<hyprimate::shader::SceneProgram> {
            using namespace hyprimate;
            if (!STYLE_BUNDLE) {
                backend::NamedValues mapped;
                if (!EXPLICIT_EFFECT) mapped = backend::workspace_parameters(settings);
                return shader::prepare_scene_program(shader::Event::Workspace,
                    effective_effect,
                    effective_parameters,
                    error,
                    mapped);
            }
            const auto manifest = shader::resolve_package_selection(effective_effect);
            if (!manifest) {
                error = manifest.error();
                return {};
            }
            auto package = shader::load_package(*manifest);
            if (!package) {
                error = std::move(package.error());
                return {};
            }
            std::shared_ptr<shader::SceneProgram> program;
            m_styles.for_each([&]<class Style>(auto & /*resources*/) {
                if constexpr (requires { &Style::prepare_bundled_package; }) {
                    if (Style::KIND != settings.style) return;
                    auto prepared = Style::prepare_bundled_package(
                        std::move(*package), settings, effective_parameters);
                    if (!prepared) {
                        error = std::move(prepared.error());
                        return;
                    }
                    program = shader::prepare_workspace_program(
                        std::move(prepared->package), std::move(prepared->values), error);
                }
            });
            return program;
        }();
        if (m_lifecycle != lifecycle) {
            return;
        }
        if (effect) {
            prepared_program = std::move(effect);
            prepared_duration = EFFECT_DURATION;
            prepared_request = {effective_effect, effective_parameters};
        } else {
            prepared_program.reset();
            prepared_duration = 0.0;
            prepared_request = {};
            LOG(Log::WARN, "[hyprimate] workspace shader unavailable: {}", error);
        }
    }
    const auto *capture =
        prepared_program ? &hyprimate::shader::scene_workspace_capture(*prepared_program) : nullptr;
    const auto SCENE = capture ? capture->scene : hyprimate::shader::WorkspaceScene::None;
    const auto POLICY = hyprimate::workspace::prepare_workspace_effect_policy(
        capture ? capture->profile : WorkspaceCaptureProfile::Legacy,
        EXPLICIT_EFFECT,
        SCENE != hyprimate::shader::WorkspaceScene::None,
        capture && capture->live_layers,
        hyprimate::workspace::workspace_automatic_live_layers(settings, EXPLICIT_EFFECT),
        capture && capture->timing == WorkspaceCaptureTiming::Native);
    const bool CAPTURE_POLICY_CHANGED =
        hyprimate::workspace::workspace_capture_policy_changed(m_effect_config.policy, POLICY);
    m_effect_config.program = std::move(prepared_program);
    m_effect_config.duration = prepared_duration;
    m_effect_config.request = std::move(prepared_request);
    m_effect_config.policy = POLICY;
    if (m_effect_config.policy.native_timing) m_package_timing.update();
    m_settings_changed = m_settings_changed || native_changed || force || CAPTURE_POLICY_CHANGED;
    m_last_settings = settings;
    m_effect_config.style_bundle = STYLE_BUNDLE;
    m_styles.for_each([&]<class Style>(auto &resources) {
        if (settings.style != Style::KIND) {
            return;
        }
        const hyprimate::workspace::ProfileCpuScope CPU{
            {hyprimate::perf::Domain::Workspace, Style::NAME, "transition"},
            hyprimate::perf::Phase::Setup};
        const auto PREVIOUS = resources.settings.last;
        Style::prepare(resources, settings);
        if (m_lifecycle != lifecycle) {
            return;
        }
        const bool ENABLED =
            settings.enabled && m_effect_config.program &&
            (!m_effect_config.policy.native_timing || m_package_timing.duration > 0.0);
        const bool PRESERVE_LATCHED_SHADER =
            settings.enabled && !ENABLED &&
            (!POLICY.inherit_builtin ||
                ((!Style::needs_individual_windows(resources) ||
                     m_hook_bridge.installed(HookBridge::Hook::Window)) &&
                    (!Style::uses_native_hud(resources) ||
                        m_hook_bridge.installed(HookBridge::Hook::Layer)))) &&
            has_latched_shader_turn();
        if (CAPTURE_POLICY_CHANGED || PREVIOUS != resources.settings.last ||
            m_style_kind != Style::KIND || !settings.enabled ||
            (m_turns.enabled() && !ENABLED && !PRESERVE_LATCHED_SHADER)) {
            const auto cleared = clear();
            if (m_lifecycle != cleared) {
                return;
            }
            lifecycle = m_lifecycle;
        } else if (PRESERVE_LATCHED_SHADER) {
            // Shader-only entries retain their latched program/timing; all others can
            // no longer complete under the package configuration and must fall back.
            expire_unlatched_turns();
        }
        m_style_capabilities.scene =
            hyprimate::workspace::prepare_workspace_scene_capabilities<Style>(
                POLICY, settings.enabled, STYLE_BUNDLE, resources);
        if (!m_style_capabilities.scene.uses_previews) {
            m_observed.clear();
        }
        bool scene_supported = !POLICY.item_scene;
        if constexpr (requires {
                          Style::supports_package_scene(
                              resources, SCENE, POLICY.live_layers);
                      }) {
            if (POLICY.item_scene)
                scene_supported =
                    Style::supports_package_scene(resources, SCENE, POLICY.live_layers);
        }
        const bool SUPPORTED =
            scene_supported &&
            (!m_style_capabilities.scene.individual_windows ||
                m_hook_bridge.installed(HookBridge::Hook::Window)) &&
            (!replays_layers() || m_hook_bridge.installed(HookBridge::Hook::Layer));
        if (ENABLED && !SUPPORTED && m_settings_changed) {
            HyprlandAPI::addNotification(m_handle,
                "[hyprimate] Selected workspace options require an unavailable native capture hook",
                CHyprColor(1.F, 0.35F, 0.2F, 1.F),
                10000.F);
        }
        if (m_lifecycle != lifecycle) {
            return;
        }
        m_effect_config.admit_turns = ENABLED && SUPPORTED;
        // A shader-only setup can become disabled for new turns while a
        // previously admitted pair still needs its registry and capture policy.
        configure_style<Style>(
            settings.enabled && SUPPORTED, POLICY.package_window_planes, resources);
    });
    if (m_lifecycle == lifecycle && m_effect_config.admit_turns && m_turns.enabled()) {
        prime_outputs();
    }
}

template <class Style>
void CWorkspaceAnimation::Impl::configure_style(
    bool enabled, bool package_window_planes, Style::Resources &resources) {
    const auto lifecycle = m_lifecycle;
    if (m_style_kind != Style::KIND) {
        m_invalid_curve.reset();
    }
    m_style_kind = Style::KIND;
    // package_window_planes is the caller's prepared-policy snapshot, while
    // inherit/native timing stay live reads, exactly as before this grouping.
    auto policy = m_effect_config.policy;
    policy.package_window_planes = package_window_planes;
    m_style_capabilities.planes =
        hyprimate::workspace::prepare_workspace_plane_capabilities<Style>(policy, resources);
    const auto RESOLVE =
        [&](std::string_view requested_curve) -> hyprimate::workspace::Transition::Curve {
        if (m_effect_config.policy.native_timing) {
            if (m_package_timing.response) return m_package_timing.response;
            if (const auto bezier = m_package_timing.bezier) {
                return [bezier](double progress) {
                    return static_cast<double>(bezier->getYForPoint(static_cast<float>(progress)));
                };
            }
            return {};
        }
        auto &manager = Animation::mgr();
        if (!manager) {
            return {};
        }
        const std::string NAME(requested_curve);
        bool known = false;
        using Selection = hyprimate::workspace::Transition::CurveSelection;
        if constexpr (requires {
                          {
                              resources.curves.resolve(NAME, resources.settings.prepared.duration)
                          } -> std::same_as<Selection>;
                      }) {
            auto selection = resources.curves.resolve(NAME, resources.settings.prepared.duration);
            if (m_lifecycle != lifecycle) {
                return {};
            }
            using Kind = Selection::Kind;
            if (selection.kind == Kind::Spring) {
                m_invalid_curve.reset();
                return std::move(selection.curve);
            }
            known = selection.kind == Kind::Bezier;
        } else {
            if constexpr (requires {
                              resources.curves.resolve(NAME, resources.settings.prepared.duration);
                          }) {
                if (auto curve =
                        resources.curves.resolve(NAME, resources.settings.prepared.duration)) {
                    if (m_lifecycle != lifecycle) {
                        return {};
                    }
                    m_invalid_curve.reset();
                    return curve;
                }
            }
            known = manager->bezierExists(NAME);
        }
        const bool KNOWN = known;
        if (!KNOWN && (!m_invalid_curve || *m_invalid_curve != NAME)) {
            HyprlandAPI::addNotification(m_handle,
                "[hyprimate] Unknown workspace curve '" + NAME +
                    (m_turns.curve() ? "'; retaining the last valid curve."
                                     : "'; using the native default curve."),
                CHyprColor(1.F, 0.35F, 0.2F, 1.F),
                10000.F);
            if (m_lifecycle != lifecycle) {
                return {};
            }
            m_invalid_curve = NAME;
        }
        if (!KNOWN && m_turns.curve()) {
            return m_turns.curve();
        }
        std::string selected = NAME;
        if (!KNOWN) {
            selected = manager->bezierExists("default") ? "default" : "linear";
        }
        const auto CURVE = manager->getBezier(selected);
        if (!CURVE) {
            return {};
        }
        if (KNOWN) {
            m_invalid_curve.reset();
        }
        return [CURVE](double progress) {
            return static_cast<double>(CURVE->getYForPoint(static_cast<float>(progress)));
        };
    };
    const double duration =
        m_effect_config.policy.native_timing ? m_package_timing.duration : m_effect_config.duration;
    const double registry_duration = std::isfinite(duration) && duration > 0.0
                                         ? duration
                                         : (m_states.empty() ? 0.0 : m_turns.duration());
    m_turns.configure(enabled,
        static_cast<std::uint64_t>(Style::KIND),
        registry_duration,
        m_effect_config.policy.native_timing ? m_package_timing.curve
                                             : resources.settings.prepared.curve,
        m_settings_changed,
        RESOLVE);
    if (m_lifecycle != lifecycle) {
        return;
    }
    m_settings_changed = false;
}

double CWorkspaceAnimation::Impl::TurnPort::duration(const hyprimate::workspace::JourneyEndpoint &,
    const hyprimate::workspace::JourneyEndpoint &,
    double) {
    return entry->base_duration;
}

std::optional<std::pair<double, hyprimate::workspace::Transition::Curve>>
CWorkspaceAnimation::Impl::TurnPort::next_pair(const hyprimate::workspace::JourneyEndpoint &from,
    const hyprimate::workspace::JourneyEndpoint &destination) {
    if (!owner->m_effect_config.admit_turns || !owner->m_turns.enabled()) {
        return std::pair<double, hyprimate::workspace::Transition::Curve>{};
    }
    entry->latch_effect();
    return std::pair{duration(from, destination, entry->base_duration), entry->curve};
}

double CWorkspaceAnimation::Impl::TurnPort::live_boundary() const {
    if (owner->m_effect_config.policy.capture_profile == WorkspaceCaptureProfile::SceneStack &&
        entry->effect_program)
        return hyprimate::shader::scene_workspace_capture(*entry->effect_program).live_boundary;
    if (!owner->m_effect_config.policy.inherit_builtin) return 1.0;
    double boundary = 1.0;
    owner->m_styles.for_each([&]<class Style>(auto &resources) {
        if (Style::KIND == owner->m_style_kind) {
            boundary = Style::live_boundary(resources);
        }
    });
    return boundary;
}

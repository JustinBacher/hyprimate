#include <concepts>

#include "compositors/hyprland/workspace/WorkspaceAnimationImpl.hpp"
#include "shader/PackageSelection.hpp"
#include "shader/WorkspaceBackendParameters.hpp"

using hyprimate::shader::WorkspaceCaptureProfile;
using hyprimate::shader::WorkspaceCaptureTiming;

CWorkspaceAnimation::Impl::Impl(HANDLE handle, CHyprWindowPort &port)
    : m_handle(handle), m_window_port(port) {
    m_styles.for_each([this]<class Style>(auto &resources) {
        const auto changed = [this] {
            if (m_last_settings && m_last_settings->style == Style::KIND) {
                m_turns.reload();
                m_settings_changed = true;
                configure(*m_last_settings, false);
            }
        };
        if constexpr (requires { resources.curves.install(m_handle, changed); }) {
            if (!resources.curves.install(m_handle, changed)) {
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
        const auto keepAlive = shared_from_this();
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
    const auto keepAlive = shared_from_this();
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
    const bool explicitEffect = !settings.effect.empty() && settings.effectDuration > 0.0;
    std::string effective_effect = explicitEffect ? settings.effect : std::string{};
    std::string effective_parameters = settings.effectParameters;
    double effective_duration_ms = settings.effectDuration;
    // A style may prepare its automatic bundle from its own options instead of
    // mapped manifest parameters; explicit effects always use the generic path.
    bool style_bundle = false;
    bool same_style_options = false;
    m_styles.for_each([&]<class Style>(auto & /*resources*/) {
        if constexpr (requires { &Style::prepare_bundled_package; }) {
            if (Style::KIND == settings.style && !explicitEffect) {
                style_bundle = true;
                same_style_options =
                    previous && Style::options(*previous) == Style::options(settings);
            }
        }
    });
    const bool styleBundle = style_bundle;
    if (effective_effect.empty() && m_effect_package) {
        effective_effect = m_effect_path;
        effective_duration_ms = hyprimate::backend::workspace_backend_duration_ms(settings);
    } else if (effective_effect.empty()) {
        if (const auto selector = hyprimate::backend::bundled_workspace_selector(settings)) {
            effective_effect = *selector;
            effective_duration_ms = hyprimate::backend::workspace_backend_duration_ms(settings);
        }
    }
    const double effectDurationValue = effective_duration_ms / 1000.0;
    const bool sameEffect =
        !styleBundle && previous && previous->enabled && previous->effectDuration > 0.0 &&
        previous->effect == effective_effect && previous->effectParameters == effective_parameters;
    // Program fields are prepared locally and published below together with
    // the policy derived from the program. No callback runs between the
    // preparation branches and publication, so a reentrant reader sees either
    // the whole previous config or the whole new one, never a torn program.
    auto prepared_program = m_effect_config.program;
    double prepared_duration = m_effect_config.duration;
    std::pair<std::string, std::string> prepared_request = m_effect_config.request;
    const bool matchesPrepared =
        m_effect_config.program && m_effect_config.request.first == effective_effect &&
        m_effect_config.request.second == effective_parameters &&
        m_effect_config.style_bundle == styleBundle && (!styleBundle || same_style_options) &&
        (explicitEffect || !native_changed);
    if (!settings.enabled || effective_effect.empty() || !std::isfinite(effectDurationValue) ||
        effectDurationValue <= 0.0) {
        prepared_program.reset();
        prepared_duration = 0.0;
        prepared_request = {};
    } else if (!force && matchesPrepared) {
        prepared_duration = effectDurationValue;
    } else if (force || !sameEffect) {
        std::string error;
        auto effect = [&]() -> std::shared_ptr<hyprimate::shader::SceneProgram> {
            using namespace hyprimate;
            if (m_effect_package) {
                auto package = *m_effect_package;
                auto values = m_effect_values;
                if (!explicitEffect)
                    m_styles.for_each([&]<class Style>(auto & /*resources*/) {
                        if constexpr (requires { &Style::prepare_package; }) {
                            if (Style::KIND != settings.style) return;
                            auto prepared = Style::prepare_package(
                                std::move(package), std::move(values), settings);
                            if (!prepared) {
                                error = std::move(prepared.error());
                                return;
                            }
                            package = std::move(prepared->package);
                            values = std::move(prepared->values);
                        }
                    });
                if (!error.empty()) return {};
                return shader::prepare_workspace_program(
                    std::move(package), std::move(values), error);
            }
            if (!styleBundle) {
                backend::NamedValues mapped;
                if (!explicitEffect) mapped = backend::workspace_parameters(settings);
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
            prepared_duration = effectDurationValue;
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
    const auto sceneValue = capture ? capture->scene : hyprimate::shader::WorkspaceScene::None;
    const auto policyValue = hyprimate::workspace::prepare_workspace_effect_policy(
        capture ? capture->profile : WorkspaceCaptureProfile::Legacy,
        explicitEffect,
        sceneValue != hyprimate::shader::WorkspaceScene::None,
        capture && capture->live_layers,
        hyprimate::workspace::workspace_automatic_live_layers(settings, explicitEffect),
        capture && capture->timing == WorkspaceCaptureTiming::Native);
    const bool capturePolicyChanged =
        hyprimate::workspace::workspace_capture_policy_changed(m_effect_config.policy, policyValue);
    m_effect_config.program = std::move(prepared_program);
    m_effect_config.duration = prepared_duration;
    m_effect_config.request = std::move(prepared_request);
    m_effect_config.policy = policyValue;
    if (m_effect_config.policy.native_timing) m_package_timing.update();
    m_settings_changed = m_settings_changed || native_changed || force || capturePolicyChanged;
    m_last_settings = settings;
    m_effect_config.style_bundle = styleBundle;
    m_styles.for_each([&]<class Style>(auto &resources) {
        if (settings.style != Style::KIND) {
            return;
        }
        const hyprimate::workspace::ProfileCpuScope cpu{
            {hyprimate::perf::Domain::Workspace, Style::NAME, "transition"},
            hyprimate::perf::Phase::Setup};
        const auto previous = resources.settings.last;
        Style::prepare(resources, settings);
        if (m_lifecycle != lifecycle) {
            return;
        }
        const bool enabledValue =
            settings.enabled && m_effect_config.program &&
            (!m_effect_config.policy.native_timing || m_package_timing.duration > 0.0);
        const bool preserveLatchedShader =
            settings.enabled && !enabledValue &&
            (!policyValue.inherit_builtin ||
                ((!Style::needs_individual_windows(resources) ||
                     m_hook_bridge.installed(HookBridge::Hook::Window)) &&
                    (!Style::uses_native_hud(resources) ||
                        m_hook_bridge.installed(HookBridge::Hook::Layer)))) &&
            has_latched_shader_turn();
        if (capturePolicyChanged || previous != resources.settings.last ||
            m_style_kind != Style::KIND || !settings.enabled ||
            (m_turns.enabled() && !enabledValue && !preserveLatchedShader)) {
            const auto cleared = clear();
            if (m_lifecycle != cleared) {
                return;
            }
            lifecycle = m_lifecycle;
        } else if (preserveLatchedShader) {
            // Shader-only entries retain their latched program/timing; all others can
            // no longer complete under the package configuration and must fall back.
            expire_unlatched_turns();
        }
        m_style_capabilities.scene =
            hyprimate::workspace::prepare_workspace_scene_capabilities<Style>(
                policyValue, settings.enabled, styleBundle, resources);
        if (!m_style_capabilities.scene.uses_previews) {
            m_observed.clear();
        }
        // NOLINTNEXTLINE(misc-const-correctness): assigned inside if constexpr requires-block
        bool scene_supported = !policyValue.item_scene;
        if constexpr (requires {
                          Style::supports_package_scene(
                              resources, sceneValue, policyValue.live_layers);
                      }) {
            if (policyValue.item_scene)
                scene_supported =
                    Style::supports_package_scene(resources, sceneValue, policyValue.live_layers);
        }
        const bool supported =
            scene_supported &&
            (!m_style_capabilities.scene.individual_windows ||
                m_hook_bridge.installed(HookBridge::Hook::Window)) &&
            (!replays_layers() || m_hook_bridge.installed(HookBridge::Hook::Layer));
        if (enabledValue && !supported && m_settings_changed) {
            HyprlandAPI::addNotification(m_handle,
                "[hyprimate] Selected workspace options require an unavailable native capture hook",
                CHyprColor(1.F, 0.35F, 0.2F, 1.F),
                10000.F);
        }
        if (m_lifecycle != lifecycle) {
            return;
        }
        m_effect_config.admit_turns = enabledValue && supported;
        // A shader-only setup can become disabled for new turns while a
        // previously admitted pair still needs its registry and capture policy.
        configure_style<Style>(
            settings.enabled && supported, policyValue.package_window_planes, resources);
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
    const auto resolveValue =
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
        const std::string name(requested_curve);
        bool known = false;
        using Selection = hyprimate::workspace::Transition::CurveSelection;
        if constexpr (requires {
                          {
                              resources.curves.resolve(name, resources.settings.prepared.duration)
                          } -> std::same_as<Selection>;
                      }) {
            auto selection = resources.curves.resolve(name, resources.settings.prepared.duration);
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
                              resources.curves.resolve(name, resources.settings.prepared.duration);
                          }) {
                if (auto curve =
                        resources.curves.resolve(name, resources.settings.prepared.duration)) {
                    if (m_lifecycle != lifecycle) {
                        return {};
                    }
                    m_invalid_curve.reset();
                    return curve;
                }
            }
            known = manager->bezierExists(name);
        }
        const bool knownValue = known;
        if (!knownValue && (!m_invalid_curve || *m_invalid_curve != name)) {
            HyprlandAPI::addNotification(m_handle,
                "[hyprimate] Unknown workspace curve '" + name +
                    (m_turns.curve() ? "'; retaining the last valid curve."
                                     : "'; using the native default curve."),
                CHyprColor(1.F, 0.35F, 0.2F, 1.F),
                10000.F);
            if (m_lifecycle != lifecycle) {
                return {};
            }
            m_invalid_curve = name;
        }
        if (!knownValue && m_turns.curve()) {
            return m_turns.curve();
        }
        std::string selected = name;
        if (!knownValue) {
            selected = manager->bezierExists("default") ? "default" : "linear";
        }
        const auto curveValue = manager->getBezier(selected);
        if (!curveValue) {
            return {};
        }
        if (knownValue) {
            m_invalid_curve.reset();
        }
        return [curveValue](double progress) {
            return static_cast<double>(curveValue->getYForPoint(static_cast<float>(progress)));
        };
    };
    const double duration =
        m_effect_config.policy.native_timing ? m_package_timing.duration : m_effect_config.duration;
    const double registryDuration = std::isfinite(duration) && duration > 0.0
                                        ? duration
                                        : (m_states.empty() ? 0.0 : m_turns.duration());
    m_turns.configure(enabled,
        static_cast<std::uint64_t>(Style::KIND),
        registryDuration,
        m_effect_config.policy.native_timing ? m_package_timing.curve
                                             : resources.settings.prepared.curve,
        m_settings_changed,
        resolveValue);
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

#pragma once

#include <algorithm>
#include <cmath>

#include <hyprland/src/desktop/rule/layerRule/LayerRuleApplicator.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/state/Fadeout.hpp>
#include <hyprland/src/desktop/state/FadingOutState.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>

#include "workspace/WorkspaceCapturePlan.hpp"

namespace hyprimate::workspace {

    // Fail-closed safety gates for capturing and replaying a workspace scene:
    // session lock, exclusive input, a composing input method, non-window
    // focus, protected (no-screenshare) content, invalid fadeouts, and a
    // retiring native HUD shell. The oracle is stateless and independent of
    // any mutable turn state; the single live input it cannot read itself --
    // whether the input method watcher currently sees composing UI -- is
    // supplied by the owner (see CWorkspaceAnimation::Impl) at query time.
    class WorkspaceSafetyOracle {
      public:
        struct NativeHudFacts {
            bool retiring_shell = false;
        };

        [[nodiscard]] CaptureSafetyFacts scene_facts(bool ime_composing) const {
            CaptureSafetyFacts facts;
            facts.session_available = g_pSessionLockManager != nullptr;
            facts.locked =
                g_pSessionLockManager != nullptr && g_pSessionLockManager->isSessionLocked();
            facts.input_available = g_pInputManager != nullptr;
            facts.exclusive_input =
                g_pInputManager != nullptr && !g_pInputManager->m_exclusiveKeyboardLSes.empty();
            facts.input_method = ime_composing;
            const auto FOCUS = Desktop::focusState();
            facts.non_window_focus =
                FOCUS != nullptr && FOCUS->surface() != nullptr && FOCUS->window() == nullptr;
            // Include inactive, unmapped and fading views: retained pixels can outlive
            // native screenshare masks at their original output coordinates.
            for (const auto &window : Desktop::windowState()->windows()) {
                facts.protected_content =
                    facts.protected_content ||
                    window->m_ruleApplicator->noScreenShare().valueOrDefault();
            }
            for (const auto &layer : Desktop::layerState()->layers()) {
                facts.protected_content = facts.protected_content ||
                                          layer->m_ruleApplicator->noScreenShare().valueOrDefault();
            }
            for (const auto &fadeout : Desktop::fadingOutState()->fadeouts()) {
                if (fadeout == nullptr || fadeout->monitor().lock() == nullptr) {
                    facts.invalid_fadeout = true;
                    continue;
                }
                const auto SOURCE = fadeout->source();
                facts.protected_content = facts.protected_content || SOURCE.noScreenShare;
                const auto FRAMEBUFFER = fadeout->framebuffer();
                facts.invalid_fadeout = facts.invalid_fadeout ||
                                        (SOURCE.type != Desktop::eFadeoutSource::WINDOW &&
                                            SOURCE.type != Desktop::eFadeoutSource::LAYER) ||
                                        FRAMEBUFFER == nullptr || !FRAMEBUFFER->isAllocated() ||
                                        FRAMEBUFFER->getTexture() == nullptr ||
                                        !std::isfinite(fadeout->alpha());
            }
            return facts;
        }

        [[nodiscard]] bool scene_safe(bool ime_composing) const {
            return capture_scene_safe(scene_facts(ime_composing));
        }

        [[nodiscard]] NativeHudFacts native_hud_facts(const PHLMONITOR &monitor) const {
            NativeHudFacts facts;
            for (const auto &fadeout : Desktop::fadingOutState()->fadeouts()) {
                facts.retiring_shell =
                    facts.retiring_shell ||
                    (fadeout != nullptr && fadeout->monitor().lock() == monitor &&
                        !fadeout->done() && fadeout->alpha() > 0.F &&
                        fadeout->source().type == Desktop::eFadeoutSource::LAYER &&
                        fadeout->plane() != Desktop::FADEOUT_PLANE_LAYER_BACKGROUND);
            }
            return facts;
        }

        [[nodiscard]] bool hud_safe(const PHLMONITOR &monitor) const {
            return capture_hud_safe(native_hud_facts(monitor).retiring_shell);
        }

        // Combined capture/replay gate: the scene must be safe, and the native
        // HUD must be safe whenever this capture replays it.
        [[nodiscard]] bool capture_safe(
            const PHLMONITOR &monitor, bool ime_composing, bool native_hud_replayed) const {
            return scene_safe(ime_composing) && (!native_hud_replayed || hud_safe(monitor));
        }

        [[nodiscard]] bool background_fadeout(const PHLMONITOR &monitor) const {
            return std::ranges::any_of(
                Desktop::fadingOutState()->fadeouts(), [&](const auto &fadeout) {
                    return fadeout && fadeout->monitor().lock() == monitor && !fadeout->done() &&
                           fadeout->alpha() > 0.F &&
                           fadeout->plane() == Desktop::FADEOUT_PLANE_LAYER_BACKGROUND;
                });
        }
    };

}  // namespace hyprimate::workspace

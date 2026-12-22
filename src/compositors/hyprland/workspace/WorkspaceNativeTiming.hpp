#pragma once

#include <string>
#include <string_view>

#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>

#include "compositors/hyprland/workspace/WorkspaceSpring.hpp"

namespace hyprimate::workspace {
    // Refresh at request admission or configuration, not in the output-frame loop.
    struct WorkspaceNativeTiming {
        double duration = 0;
        std::string curve;
        SP<Hyprutils::Animation::SSpringCurve> spring;
        SP<Hyprutils::Animation::CBezierCurve> bezier;
        double spring_duration = 0;
        Transition::Curve response;

        [[nodiscard]] const Transition::Curve &resolve(
            const std::string & /*name*/, double /*seconds*/) const {
            return response;
        }

        bool update() {
            static const auto ENABLED = CConfigValue<Config::INTEGER>("animations:enabled");
            const auto &tree = Config::animationTree();
            const auto node = tree ? tree->getAnimationPropertyConfig("workspacesIn") : nullptr;
            // Capture curve identity too: hl.curve can replace a curve under the same name.
            const auto values = node ? node->pValues.lock() : nullptr;
            const std::string &name = values ? values->internalBezier : curve;
            constexpr std::string_view prefix = "spring:";
            const bool isSpring = name.starts_with(prefix);
            const auto springValue = isSpring && Animation::mgr()
                                         ? Animation::mgr()->getSpring(name.substr(prefix.size()))
                                         : nullptr;
            const auto bezierValue =
                !isSpring && Animation::mgr() ? Animation::mgr()->getBezier(name) : nullptr;
            const bool replaced = spring != springValue || bezier != bezierValue;
            if (spring != springValue) {
                spring_duration = springValue ? spring_travel_seconds(*springValue) : 0;
                response =
                    springValue ? spring_curve(*springValue, spring_duration) : Transition::Curve{};
            }
            spring = springValue;
            bezier = bezierValue;
            double seconds = 0;
            if (*ENABLED != 0 && values && values->internalEnabled > 0) {
                seconds = springValue ? spring_duration : values->internalSpeed * .1;
            }
            const bool changed = duration != seconds || curve != name || replaced;
            duration = seconds;
            curve = name;
            return changed;
        }
    };
}  // namespace hyprimate::workspace

#pragma once

#include <array>
#include <optional>
#include <string>

#include "compositors/hyprland/window/shared/PackageWindowStyle.hpp"
#include "config_settings_generated.hpp"

struct SShaderModule : SPackageWindowBackend {
    using ResourceData = SPackageWindowBackend::ResourceData;
    using Request = SPackageWindowRequest;
    struct Resources : ResourceData {
        using AnimationPool = hyprimate::CSlotPool<hyprimate::animation::Slot<State>>;
        AnimationPool animations;
    };

    static constexpr auto KIND = hyprimate::config::Style::Shader;
    static constexpr bool SUPPORTS_OUTPUT_GEOMETRY_CHANGES = true;

    static constexpr bool strict_open_request(const State &state) noexcept {
        return !state.banks[static_cast<std::size_t>(hyprimate::shader::Event::Open)]
                    .configured_style;
    }
    static std::optional<hyprimate::animation::MotionKind> translated_resize_motion(
        const ResourceData &resources) noexcept {
        using hyprimate::animation::MotionKind;
        if (resources.configured_move.selected) return MotionKind::ConfiguredMove;
        if (resources.prepared[static_cast<std::size_t>(hyprimate::shader::Event::Move)]
                .translated_resize)
            return MotionKind::Move;
        return std::nullopt;
    }

    static std::array<Request, EVENT_COUNT> requests(const auto &config) {
        return {
            Request{config.open.effect, config.open.effectParameters, config.open.effectDuration},
            Request{
                config.close.effect, config.close.effectParameters, config.close.effectDuration},
            Request{config.move.shared.effect,
                config.move.shared.effectParameters,
                config.move.shared.effectDuration},
            Request{config.resize.shared.effect,
                config.resize.shared.effectParameters,
                config.resize.shared.effectDuration}};
    }
    // Explicit requests claim the event even when preparation or execution fails.
    static std::array<bool, EVENT_COUNT> event_overrides(const ResourceData &resources) noexcept {
        std::array<bool, EVENT_COUNT> overrides{};
        for (std::size_t i = 0; i < overrides.size(); ++i) {
            const auto &selection = resources.prepared[i];
            overrides[i] = selection.selected && (selection.program || !selection.request_valid);
        }
        return overrides;
    }
    static std::array<std::string, EVENT_COUNT> refresh(
        ResourceData &resources, std::array<Request, EVENT_COUNT> requests, bool force);
};

// Common style lifecycle surface: traits, the type-erased common interface,
// and the shared model implementing it over the resources state pool.
// Domain mixins chain over CommonWindowEffectModel through their Base
// template parameter and reach the protected surface it provides: the
// native port as m_native, the style resources as m_resources, and
// generation-checked typed state as state(handle) returning State& /
// const State&.
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>

#include "StyleContract.hpp"
#include "WindowAnimationEntry.hpp"
#include "WindowAnimationFacts.hpp"
#include "WindowNativeValues.hpp"

namespace hyprimate::animation {

    // Compile-time style traits the runtime needs without a style probe.
    // Every field carries the former facade default when the style declares
    // no such constant: draws_mapped_under_blur and exclusive_open stay
    // nullopt when absent (consumers map them with value_or(true) /
    // value_or(false) at their phase); all other booleans default to false.
    // FIXED_CLOSE_PLACEMENT and DRAWS_UNDER_BLUR are required constants.
    // tracks_mapped_publication is hook presence, not a constant: it mirrors
    // the facade, which set it from invalidate_mapped_publication validity.
    struct WindowEffectTraits {
        bool default_mapped_move = false;
        bool draws_under_blur = false;
        std::optional<bool> draws_mapped_under_blur;
        bool fixed_close_placement = false;
        bool public_mapped_only = false;
        bool public_close_only = false;
        bool preserve_on_reload = false;
        bool supports_output_geometry_changes = false;
        std::optional<bool> exclusive_open;
        bool native_protected_mapped = false;
        bool map_translated_resize_to_move = false;
        bool tracks_mapped_publication = false;
        bool screen_under_window = false;
        bool screen_before_windows = false;
        bool screen_after_windows = false;
    };

    // Type-erased style lifecycle shared by every effect backend. Domain
    // probes that need a live state live in the domain interfaces (mapped,
    // close, draw); this common surface owns start/end, the three phase
    // entry points, the optional mapped probes the orchestrator consults
    // directly, and the screen surface. Publication invalidation is noexcept;
    // ordinary style callbacks keep their exception propagation.
    class IWindowEffectCommon {
      public:
        virtual ~IWindowEffectCommon() = default;

        [[nodiscard]] virtual config::Style kind() const noexcept = 0;
        [[nodiscard]] virtual const WindowEffectTraits &traits() const noexcept = 0;
        [[nodiscard]] virtual bool contains(Handle handle) const = 0;
        // Starts a new state in the resources pool (Style::start) and returns
        // its handle. The slot is unpublished until the caller admits it.
        // Emplace-in-place preserves the historical semantics even when the
        // factory re-enters the pool.
        virtual Handle start(std::uint64_t seed) = 0;
        // Style::end for the handle, then pool erase. No-op when absent.
        virtual void end(Handle handle, End why) = 0;
        // Size of the pooled state (Style::State).
        [[nodiscard]] virtual std::size_t state_bytes() const noexcept = 0;
        virtual bool open(Handle handle, const Place &place, Effects &effects) = 0;
        virtual Frame advance(Handle handle, const Step &step, Effects &effects) = 0;
        virtual CloseStart close(Handle handle, const Place &place) = 0;
        // nullopt when the style declares no accepts_mapped_capture probe.
        [[nodiscard]] virtual std::optional<bool> accepts_mapped_capture(
            const Box &capture, double scale) const = 0;
        // nullopt when the style declares no mapped_blur_safe probe.
        [[nodiscard]] virtual std::optional<bool> mapped_blur_safe(Handle handle) const = 0;
        // False when the style declares no uses_drawn_open_close probe.
        [[nodiscard]] virtual bool uses_drawn_open_close(Handle handle) const = 0;
        virtual void revoke_mapped_worker(Handle handle) = 0;
        virtual void invalidate_mapped_publication(Handle handle) noexcept = 0;
        virtual bool authorize_projected_mapped(
            Handle handle, const ProjectedMappedFacts &facts) = 0;
        virtual void warm() = 0;
        // False when the style declares no uses_window_lifecycle probe.
        [[nodiscard]] virtual bool uses_window_lifecycle(Handle handle) const = 0;
        // True when the style implements the Screen contract (tick present).
        [[nodiscard]] virtual bool supports_screen() const = 0;
        // True when the Screen contract implements clear; reset selects the
        // optional clear independently of tick presence.
        [[nodiscard]] virtual bool supports_screen_clear() const noexcept = 0;
        [[nodiscard]] virtual bool screen_needs_frame(MonitorId monitor) const = 0;
        virtual void screen_tick(ScreenFacts &facts) = 0;
        virtual void screen_clear(std::optional<MonitorId> monitor) = 0;
        virtual void screen_under_window(const ScreenDraw<WindowCanvas> &draw) = 0;
        virtual void screen_before_windows(const ScreenDraw<WindowCanvas> &draw) = 0;
        virtual void screen_after_windows(const ScreenDraw<WindowCanvas> &draw) = 0;
    };

    // Implements the common interface and gives the domain adapters access
    // to native resources and generation-checked state.
    template <class Style, class Port, class Base>
    class CommonWindowEffectModel : public Base {
      public:
        CommonWindowEffectModel(Port &native, typename Style::Resources &resources)
            : m_native(native), m_resources(resources) {
        }
        CommonWindowEffectModel(const CommonWindowEffectModel &) = delete;
        CommonWindowEffectModel &operator=(const CommonWindowEffectModel &) = delete;
        CommonWindowEffectModel(CommonWindowEffectModel &&) = delete;
        CommonWindowEffectModel &operator=(CommonWindowEffectModel &&) = delete;

        [[nodiscard]] config::Style kind() const noexcept override {
            return Style::KIND;
        }

        [[nodiscard]] const WindowEffectTraits &traits() const noexcept override {
            return m_traits;
        }

        [[nodiscard]] bool contains(Handle handle) const override {
            return slot_or_null(handle) != nullptr;
        }

        Handle start(std::uint64_t seed) override {
            const auto slot = m_resources.animations.emplace(
                std::in_place, [&] { return Style::start(m_resources, seed); });
            return {Style::KIND, slot.index, slot.generation};
        }

        void end(Handle handle, End why) override {
            if (auto *slot = slot_or_null(handle)) {
                Style::end(slot->state, m_resources, why);
                m_resources.animations.erase({handle.index, handle.generation});
            }
        }

        [[nodiscard]] std::size_t state_bytes() const noexcept override {
            return sizeof(typename Style::State);
        }

        bool open(Handle handle, const Place &place, Effects &effects) override {
            return Style::open(state(handle), place, m_resources, effects);
        }

        Frame advance(Handle handle, const Step &step, Effects &effects) override {
            return Style::advance(state(handle), step, m_resources, effects);
        }

        CloseStart close(Handle handle, const Place &place) override {
            return Style::close(state(handle), place, m_resources);
        }

        [[nodiscard]] std::optional<bool> accepts_mapped_capture(
            const Box &capture, double scale) const override {
            if constexpr (requires { Style::accepts_mapped_capture(capture, scale); })
                return Style::accepts_mapped_capture(capture, scale);
            return std::nullopt;
        }

        [[nodiscard]] std::optional<bool> mapped_blur_safe(Handle handle) const override {
            if constexpr (requires { Style::mapped_blur_safe(state(handle)); })
                return Style::mapped_blur_safe(state(handle));
            return std::nullopt;
        }

        [[nodiscard]] bool uses_window_lifecycle(Handle handle) const override {
            if constexpr (requires { Style::uses_window_lifecycle(state(handle)); })
                return Style::uses_window_lifecycle(state(handle));
            return false;
        }

        [[nodiscard]] bool uses_drawn_open_close(Handle handle) const override {
            if constexpr (requires { Style::uses_drawn_open_close(state(handle)); })
                return Style::uses_drawn_open_close(state(handle));
            return false;
        }

        void revoke_mapped_worker(Handle handle) override {
            if constexpr (requires { Style::revoke_mapped_worker(state(handle), m_resources); })
                Style::revoke_mapped_worker(state(handle), m_resources);
        }

        void invalidate_mapped_publication(Handle handle) noexcept override {
            auto &state_ref = state(handle);
            if constexpr (requires {
                              Style::invalidate_mapped_publication(state_ref, m_resources);
                          }) {
                static_assert(
                    noexcept(Style::invalidate_mapped_publication(state_ref, m_resources)));
                Style::invalidate_mapped_publication(state_ref, m_resources);
            }
        }

        bool authorize_projected_mapped(Handle handle, const ProjectedMappedFacts &facts) override {
            return ::hyprimate::animation::authorize_projected_mapped<Style>(
                state(handle), m_resources, facts);
        }

        void warm() override {
            if constexpr (requires { Style::warm(m_resources); }) Style::warm(m_resources);
        }

        [[nodiscard]] bool supports_screen() const override {
            return ScreenTicks<Style, typename Style::Resources>;
        }

        [[nodiscard]] bool supports_screen_clear() const noexcept override {
            return ScreenClears<Style, typename Style::Resources>;
        }

        [[nodiscard]] bool screen_needs_frame(MonitorId monitor) const override {
            if constexpr (ScreenNeedsFrame<Style, typename Style::Resources>)
                return Style::Screen::needs_frame(m_resources, monitor);
            return false;
        }

        void screen_tick(ScreenFacts &facts) override {
            if constexpr (ScreenTicks<Style, typename Style::Resources>)
                Style::Screen::tick(m_resources, facts);
        }

        void screen_clear(std::optional<MonitorId> monitor) override {
            if constexpr (ScreenClears<Style, typename Style::Resources>)
                Style::Screen::clear(m_resources, monitor);
        }

        void screen_under_window(const ScreenDraw<WindowCanvas> &draw) override {
            using NativeDraw = ScreenDraw<typename Port::Canvas>;
            if constexpr (ScreenUnderWindow<Style, typename Style::Resources, NativeDraw>) {
                with_native_screen_draw<typename Port::Canvas>(
                    draw, [&](const NativeDraw &request) {
                        Style::Screen::under_window(m_resources, request);
                    });
            }
        }

        void screen_before_windows(const ScreenDraw<WindowCanvas> &draw) override {
            using NativeDraw = ScreenDraw<typename Port::Canvas>;
            if constexpr (ScreenBeforeWindows<Style, typename Style::Resources, NativeDraw>) {
                with_native_screen_draw<typename Port::Canvas>(
                    draw, [&](const NativeDraw &request) {
                        Style::Screen::before_windows(m_resources, request);
                    });
            }
        }

        void screen_after_windows(const ScreenDraw<WindowCanvas> &draw) override {
            using NativeDraw = ScreenDraw<typename Port::Canvas>;
            if constexpr (ScreenAfterWindows<Style, typename Style::Resources, NativeDraw>) {
                with_native_screen_draw<typename Port::Canvas>(
                    draw, [&](const NativeDraw &request) {
                        Style::Screen::after_windows(m_resources, request);
                    });
            }
        }

        // Refreshes the typed settings cache in place. Non-virtual: the
        // settings type is per-style, applied by the aggregate dispatcher.
        void update_settings(const typename Style::Settings &settings) {
            m_resources.update(settings, Style::prepare_settings);
        }

      protected:
        [[nodiscard]] Slot<typename Style::State> *slot_or_null(Handle handle) {
            return m_resources.animations.get({handle.index, handle.generation});
        }
        [[nodiscard]] const Slot<typename Style::State> *slot_or_null(Handle handle) const {
            return m_resources.animations.get({handle.index, handle.generation});
        }

        // Generation-checked state borrow. Called only from core-side
        // checked/pinned visits; a stale handle asserts in debug and aborts
        // deterministically in release.
        typename Style::State &state(Handle handle) {
            auto *slot = slot_or_null(handle);
            assert(slot != nullptr && "state(): live generation-checked handle required");
            if (slot == nullptr) std::abort();
            return slot->state;
        }
        const typename Style::State &state(Handle handle) const {
            const auto *slot = slot_or_null(handle);
            assert(slot != nullptr && "state(): live generation-checked handle required");
            if (slot == nullptr) std::abort();
            return slot->state;
        }

        Port &m_native;
        typename Style::Resources &m_resources;

      private:
        static WindowEffectTraits initial_traits() {
            WindowEffectTraits traits;
            if constexpr (requires { Style::DEFAULT_MAPPED_MOVE; })
                traits.default_mapped_move = Style::DEFAULT_MAPPED_MOVE;
            traits.draws_under_blur = Style::DRAWS_UNDER_BLUR;
            if constexpr (requires { Style::DRAWS_MAPPED_UNDER_BLUR; })
                traits.draws_mapped_under_blur = Style::DRAWS_MAPPED_UNDER_BLUR;
            traits.fixed_close_placement = Style::FIXED_CLOSE_PLACEMENT;
            if constexpr (requires { Style::PUBLIC_MAPPED_ONLY; })
                traits.public_mapped_only = Style::PUBLIC_MAPPED_ONLY;
            if constexpr (requires { Style::PUBLIC_CLOSE_ONLY; })
                traits.public_close_only = Style::PUBLIC_CLOSE_ONLY;
            if constexpr (requires { Style::PRESERVE_ON_RELOAD; })
                traits.preserve_on_reload = Style::PRESERVE_ON_RELOAD;
            if constexpr (requires { Style::SUPPORTS_OUTPUT_GEOMETRY_CHANGES; })
                traits.supports_output_geometry_changes = Style::SUPPORTS_OUTPUT_GEOMETRY_CHANGES;
            if constexpr (requires { Style::EXCLUSIVE_OPEN; })
                traits.exclusive_open = Style::EXCLUSIVE_OPEN;
            if constexpr (requires { Style::NATIVE_PROTECTED_MAPPED; })
                traits.native_protected_mapped = Style::NATIVE_PROTECTED_MAPPED;
            if constexpr (requires { Style::MAP_TRANSLATED_RESIZE_TO_MOVE; })
                traits.map_translated_resize_to_move = Style::MAP_TRANSLATED_RESIZE_TO_MOVE;
            traits.tracks_mapped_publication =
                requires(typename Style::State &state_ref, typename Style::Resources &res_ref) {
                    Style::invalidate_mapped_publication(state_ref, res_ref);
                };
            using NativeDraw = ScreenDraw<typename Port::Canvas>;
            traits.screen_under_window =
                ScreenUnderWindow<Style, typename Style::Resources, NativeDraw>;
            traits.screen_before_windows =
                ScreenBeforeWindows<Style, typename Style::Resources, NativeDraw>;
            traits.screen_after_windows =
                ScreenAfterWindows<Style, typename Style::Resources, NativeDraw>;
            return traits;
        }

        WindowEffectTraits m_traits{initial_traits()};
    };

}  // namespace hyprimate::animation

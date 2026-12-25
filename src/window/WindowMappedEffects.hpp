#pragma once

#include <functional>
#include <optional>

#include "WindowMappedAdmission.hpp"

namespace hyprimate::animation {
    class IWindowMappedEffects {
      public:
        virtual ~IWindowMappedEffects() = default;
        virtual std::optional<bool> supports_open_blur() = 0;
        // Blur is a lazy native probe; styles with no admission hook must not ask for it.
        virtual std::optional<bool> can_begin_motion(
            MotionKind kind, std::function_ref<bool()> blur_required) = 0;
        virtual std::optional<MotionKind> translated_resize_motion() = 0;
        virtual bool retain_during_motion(Handle handle, MotionKind kind) = 0;
        virtual MappedMotionSelectionProbe motion_selection(
            MotionKind kind, const std::optional<Motion> &motion) = 0;
        virtual std::optional<bool> can_handoff_motion(Handle handle,
            MotionKind kind,
            const std::optional<Motion> &motion,
            bool require_sample) = 0;
        virtual bool switches_motion_effect(Handle handle, MotionKind kind) = 0;
        virtual bool supports_begin_motion() const = 0;
        virtual bool begin_motion(Handle handle, const Place &place, MotionKind kind) = 0;
        virtual bool strict_open_request(Handle handle) = 0;
        virtual bool rebind_window_lifecycle(Handle handle, const Step &step) = 0;
        virtual bool requests_large_sweep(MotionKind kind) = 0;
        virtual bool retain_move_during_resize(Handle handle) = 0;
        virtual bool settles_open_alpha(Handle handle) = 0;
        virtual bool needs_visible_outputs() = 0;
        virtual std::optional<Frame> project_mapped(Handle handle, const Step &step) = 0;
        virtual bool stage_approved_mapped(Handle handle, const Step &step) = 0;
    };

    template <class Style, class Port, class Base>
    class WindowMappedEffectModel : public Base {
      public:
        using Base::Base;

        std::optional<bool> supports_open_blur() override {
            if constexpr (requires { Style::supports_open_blur(this->m_resources); })
                return Style::supports_open_blur(this->m_resources);
            return std::nullopt;
        }
        std::optional<bool> can_begin_motion(
            MotionKind kind, std::function_ref<bool()> blur_required) override {
            if constexpr (requires { Style::can_begin_motion(this->m_resources, kind, false); })
                return Style::can_begin_motion(this->m_resources, kind, blur_required());
            return std::nullopt;
        }
        std::optional<MotionKind> translated_resize_motion() override {
            const auto &resources = this->m_resources;
            if constexpr (requires { Style::translated_resize_motion(resources); }) {
                return Style::translated_resize_motion(resources);
            }
            return std::nullopt;
        }
        bool retain_during_motion(Handle handle, MotionKind kind) override {
            if constexpr (requires {
                              Style::retain_during_motion(
                                  this->state(handle), this->m_resources, kind);
                          })
                return Style::retain_during_motion(this->state(handle), this->m_resources, kind);
            return false;
        }
        MappedMotionSelectionProbe motion_selection(
            MotionKind kind, const std::optional<Motion> &motion) override {
            MappedMotionSelectionProbe probe;
            if constexpr (requires {
                              Style::is_window_lifecycle_selection(this->m_resources, kind);
                          })
                probe.lifecycle_selection =
                    Style::is_window_lifecycle_selection(this->m_resources, kind);
            if constexpr (requires {
                              Style::accepts_motion_sample(this->m_resources, kind, motion);
                          })
                probe.accepts_sample =
                    Style::accepts_motion_sample(this->m_resources, kind, motion);
            return probe;
        }
        std::optional<bool> can_handoff_motion(Handle handle,
            MotionKind kind,
            const std::optional<Motion> &motion,
            bool require_sample) override {
            if constexpr (requires {
                              Style::can_handoff_motion(
                                  this->state(handle), kind, motion, this->m_resources, true);
                          })
                return Style::can_handoff_motion(
                    this->state(handle), kind, motion, this->m_resources, require_sample);
            return std::nullopt;
        }
        bool switches_motion_effect(Handle handle, MotionKind kind) override {
            if constexpr (requires {
                              Style::switches_motion_effect(
                                  this->state(handle), this->m_resources, kind);
                          })
                return Style::switches_motion_effect(this->state(handle), this->m_resources, kind);
            return false;
        }
        bool supports_begin_motion() const override {
            return HAS_BEGIN_MOTION;
        }
        bool begin_motion(Handle handle, const Place &place, MotionKind kind) override {
            if constexpr (HAS_BEGIN_MOTION)
                return Style::begin_motion(this->state(handle), place, this->m_resources, kind);
            return false;
        }
        bool strict_open_request(Handle handle) override {
            if constexpr (requires { Style::strict_open_request(this->state(handle)); })
                return Style::strict_open_request(this->state(handle));
            return false;
        }
        bool rebind_window_lifecycle(Handle handle, const Step &step) override {
            if constexpr (requires { Style::rebind_window_lifecycle(this->state(handle), step); })
                return Style::rebind_window_lifecycle(this->state(handle), step);
            return false;
        }
        bool requests_large_sweep(MotionKind kind) override {
            if constexpr (requires { Style::requests_large_sweep(this->m_resources, kind); })
                return Style::requests_large_sweep(this->m_resources, kind);
            return false;
        }
        bool retain_move_during_resize(Handle handle) override {
            if constexpr (requires {
                              Style::retain_move_during_resize(
                                  this->state(handle), this->m_resources);
                          })
                return Style::retain_move_during_resize(this->state(handle), this->m_resources);
            return false;
        }
        bool settles_open_alpha(Handle handle) override {
            if constexpr (requires {
                              Style::settles_open_alpha(this->state(handle), this->m_resources);
                          })
                return Style::settles_open_alpha(this->state(handle), this->m_resources);
            return false;
        }
        bool needs_visible_outputs() override {
            if constexpr (requires { Style::needs_visible_outputs(this->m_resources); })
                return Style::needs_visible_outputs(this->m_resources);
            return false;
        }
        std::optional<Frame> project_mapped(Handle handle, const Step &step) override {
            if constexpr (requires {
                              Style::project_mapped(this->state(handle), step, this->m_resources);
                          })
                return Style::project_mapped(this->state(handle), step, this->m_resources);
            return std::nullopt;
        }
        bool stage_approved_mapped(Handle handle, const Step &step) override {
            if constexpr (requires { Style::stage_approved_mapped(this->state(handle), step); })
                return Style::stage_approved_mapped(this->state(handle), step);
            return true;
        }

      private:
        static constexpr bool HAS_BEGIN_MOTION =
            requires(WindowMappedEffectModel &model, Handle handle, MotionKind kind) {
                Style::begin_motion(model.state(handle), Place{}, model.m_resources, kind);
            };
    };
}  // namespace hyprimate::animation

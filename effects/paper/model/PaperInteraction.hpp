#pragma once

#include <array>
#include <cstdint>

#include "PaperSurface.hpp"
#include "window/WindowAnimationFacts.hpp"

namespace hyprimate {

    struct PaperInteractionParams {
        double stiffness = 0.75, inertia = 0.45, settle_damping = 0.8;
        struct Move {
            // Paper weight [0, 1]: 0 = light paper (curls easily), 1 = heavy cardstock (barely
            // curls)
            double weight = 0.45;
            // Table friction [0, 1]: 0 = slick (no rotation), 1 = high-grip table (strong rotation)
            double friction = 0.55;
        } move;
        struct Resize {
            double fold_intensity = 0.6, curl_intensity = 0.45, crease_density = 0.5;
        } resize;
    };

    // Fixed shared UV grid. Resize bends unit material tangents; movement slides the sheet
    // across a table with single-leading-edge curl and friction-driven yaw rotation.
    class PaperInteraction {
      public:
        struct ResponseSnapshot {
            double drive = 0, value = 0;
        };
        struct Snapshot {
            std::uint32_t version = 1;
            std::array<ResponseSnapshot, 4> grow{}, shrink{};
            Vec2 velocity{}, acceleration{};
            double theta = 0, omega = 0;
            Vec2 curl_world{}, curl_world_vel{};
            double brake_kick = 0, brake_kick_vel = 0;
            double hold_blend = 0;
            Vec2 pivot{}, grab_local{};
            double phase = 0;
            bool initialized = false;
            bool has_grab = false;
            bool was_held = false;
        };
        [[nodiscard]] Snapshot snapshot() const;
        static bool valid_snapshot(const Snapshot &);
        [[nodiscard]] bool restore(const Snapshot &);
        bool advance(PaperSurface &, const PaperInteractionParams &, const animation::Step &);
        // Samples the same piecewise-linear triangles uploaded by the renderer.
        // Precondition: surface is an interaction_mesh produced by this class.
        [[nodiscard]] static Vec3 sample(const PaperSurface &, Vec2 uv);

      private:
        static constexpr unsigned CELLS = 24;
        static constexpr unsigned SIDE = CELLS + 1;
        static constexpr unsigned COUNT = SIDE * SIDE;
        struct Response {
            double drive = 0, value = 0;
            void advance(double target, double rate, double seconds);
        };
        std::array<Response, 4> m_grow{}, m_shrink{};
        Vec2 m_velocity{}, m_acceleration{};
        double m_theta = 0, m_omega = 0;
        Vec2 m_curl_world{}, m_curl_world_vel{};
        double m_brake_kick = 0, m_brake_kick_vel = 0;
        double m_hold_blend = 0;
        Vec2 m_pivot{}, m_grab_local{};
        double m_phase = 0;
        bool m_initialized = false;
        bool m_has_grab = false;
        bool m_was_held = false;

        void mesh(PaperSurface &);
        void deform(PaperSurface &, const PaperInteractionParams &, Vec2 material);
    };
}  // namespace hyprimate

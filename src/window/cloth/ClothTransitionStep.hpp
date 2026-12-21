#pragma once

#include <array>
#include <optional>
#include <span>
#include <vector>

#include "window/cloth/ClothCommon.hpp"

namespace hyprimate::cloth_detail {
    inline constexpr int MAX_OBSTACLES = 32;

    // Simulated length and recorded frame count (frame 0 is the start pose) of one transition.
    [[nodiscard]] constexpr double transition_length(Transition kind) noexcept {
        return kind == Transition::Open ? OPEN_LENGTH : CLOSE_LENGTH;
    }
    [[nodiscard]] constexpr int transition_frames(Transition kind) noexcept {
        return static_cast<int>(transition_length(kind) / STEP_SECONDS + .5) + 1;
    }
    inline constexpr int MAX_TRANSITION_FRAMES =
        std::max(transition_frames(Transition::Open), transition_frames(Transition::Close));

    struct TransitionDrive {
        double flutter = 0, phase_a = 0, phase_b = 0, freq_a = 0;
    };

    // Gap between the window and the screen edge on `edge`, in sheet units along that axis
    // (window widths for Left/Right, window heights for Top/Bottom); zero when touching or past it.
    [[nodiscard]] double edge_gap(Box window, Box screen, Edge edge) noexcept;
    // Start pose and velocity of an Open entering from `edge` (off screen, beyond `gap`):
    // Top: pleated sheet falling onto the rod; Left/Right: flat sheet sliding in along the rod;
    // Bottom: sheet thrown up from below the screen.
    void open_start(Edge edge, double gap, SheetGrid &positions, SheetGrid &velocities) noexcept;
    [[nodiscard]] double scale_inherited_velocity(SheetGrid &velocity, double rate) noexcept;
    [[nodiscard]] TransitionDrive transition_drive(
        const ClothParams &params, std::uint64_t seed) noexcept;
    // Nearest obstacles, leaving clear the corridor between the window and `edge` that both an
    // Open (entering) and a Close (leaving) sheet travels through.
    void collect_obstacles(
        std::vector<Box> &out, std::span<const Box> obstacles, const Box &window, Edge edge);

    struct TransitionSample {
        cloth::Point position, velocity;
    };
    using TransitionFrame = std::array<TransitionSample, SHEET_GRID_VERTICES>;
    static_assert(sizeof(TransitionSample) == 6 * sizeof(float));

    // One fixed transition step, independent of recording storage, worker scheduling and playback.
    class TransitionStepper {
      public:
        // Scripted transition through `edge`; `gap` is edge_gap(window, screen, edge). An Open
        // starts from open_start(edge, gap, ...). A Close starts from any pose (rest, or a Move /
        // Open continuation): top-row vertices near the rod start hooked, the rest start free.
        // Steps simulate transition_length(kind) seconds over transition_frames(kind) frames.
        TransitionStepper(Transition kind,
            Edge edge,
            const SheetGrid &start,
            const SheetGrid &velocity,
            double gap,
            double max_initial_speed,
            TransitionDrive drive,
            std::span<const Box> obstacles);
        TransitionStepper(const TransitionStepper &) = delete;
        ~TransitionStepper() = default;
        TransitionStepper(TransitionStepper &&) = delete;
        TransitionStepper &operator=(TransitionStepper &&) = delete;
        TransitionStepper &operator=(const TransitionStepper &) = delete;

        [[nodiscard]] bool step(int frame) noexcept;
        [[nodiscard]] bool record(TransitionFrame &out) const noexcept;
        [[nodiscard]] bool outside(Box window, Box screen, Edge edge) const noexcept;
        [[nodiscard]] std::span<const cloth::Point> positions() const noexcept {
            return m_solver.positions();
        }
        [[nodiscard]] std::span<const cloth::Point> velocities() const noexcept {
            return m_solver.velocities();
        }

      private:
        // Script state; defined in ClothTransitionStep.cpp alongside the per-edge scripts.
        struct Hook {
            cloth::Point from{}, hold{}, hold_velocity{};
            double start = -1, seconds = 0;  // start < 0: not easing
            bool hooked = false, released = false;
        };
        void hook(int column, double time, double seconds) noexcept;
        void release(int column, cloth::Point kick, int depth) noexcept;
        void drive_vertex(std::size_t vertex, cloth::Point target) noexcept;
        [[nodiscard]] cloth::Point grip_target(double time) const noexcept;

        SheetGrid m_start, m_rest;
        cloth::Solver m_solver;
        std::array<cloth::Obstacle, MAX_OBSTACLES> m_boxes;
        cloth::StepSettings m_settings;
        std::array<double, GRID> m_gust_columns{};
        std::array<Hook, GRID> m_hooks{};
        std::array<std::uint16_t, GRID> m_rod_order{};
        std::size_t m_grip_vertex = 0;
        int m_grip_column = 0;
        cloth::Point m_grip_start{},
            m_top_velocity{};  // Close: shared inherited velocity for the hooked row
        TransitionDrive m_drive;
        Transition m_kind;
        Edge m_edge;
        double m_gap, m_length, m_max_initial_speed;
        float m_tangent_drag = 0;
        bool m_rod_active = false, m_arrived = false, m_hooked_any = false;
    };

    void sample_transition(std::span<const TransitionFrame> published,
        double time,
        SheetGrid &positions,
        SheetGrid &velocities) noexcept;
    void sample_transition(const TransitionFrame &before,
        const TransitionFrame &after,
        double time,
        SheetGrid &positions,
        SheetGrid &velocities) noexcept;
    void settle_open(
        SheetGrid &positions, SheetGrid &velocities, double time, double length) noexcept;
    [[nodiscard]] double transition_opacity(Transition kind,
        double time,
        double length,
        double initial_opacity,
        int outside_frame) noexcept;
}  // namespace hyprimate::cloth_detail

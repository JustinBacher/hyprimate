#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mdspan>

#include "shared/Core.hpp"
#include "window/liquid/LiquidMesh.hpp"

namespace hyprimate {
    namespace {

        using Field = std::array<Vec2, 81>;

        constexpr unsigned SIDE = 9;  // nodes per lattice side
        constexpr unsigned CELLS = 8;  // cells per lattice side
        using GridExtents = std::extents<std::size_t, SIDE, SIDE>;
        using ConstFieldView = std::mdspan<const Vec2, GridExtents, std::layout_left>;
        using FieldView = std::mdspan<Vec2, GridExtents, std::layout_left>;
        using ScalarView = std::mdspan<double, GridExtents, std::layout_left>;
        using ConstScalarView = std::mdspan<const double, GridExtents, std::layout_left>;

        // Tolerates floating-point drift so frame cadences that land exactly on a substep boundary
        // (for example 144 Hz frames summed to 0.5 s) take that substep rather than deferring it.
        constexpr double ACCUMULATOR_TOLERANCE = LIQUID_SUBSTEP_SECONDS * 1e-9;
        constexpr double MAX_FRAME_SECONDS = 0.05;
        constexpr unsigned MAX_SUBSTEPS_PER_ADVANCE = 12;

        // Liquid mode.
        // Body natural frequency (rad/s) at elasticity 0.5; elasticity scales it by 2^(elasticity -
        // 0.5).
        constexpr double LIQUID_BASE_OMEGA = 26.0;
        // Head springs are 4x body stiffness and critically damped, so the leading face grips.
        constexpr double LIQUID_HEAD_STIFFNESS_SCALE = 4.0;
        constexpr double LIQUID_SHEAR_STIFFNESS = 60.0;
        // Viscosity maps linearly onto shear-velocity damping: 4 at viscosity 0, 48 at viscosity 1.
        constexpr double LIQUID_SHEAR_DAMPING_MIN = 4.0;
        constexpr double LIQUID_SHEAR_DAMPING_RANGE = 44.0;
        // Pressure wave speed as a multiple of the shorter window side.
        constexpr double LIQUID_WAVE_SPEED_SCALE = 1.5;
        // Steady trailing lag in px at strength 1: lag = K * V^2 / (V + V0), V the window speed in
        // px/s. Quadratic for slow drags (gentle), about linear for fast ones.
        constexpr double LIQUID_LAG_SECONDS = 0.075;
        constexpr double LIQUID_LAG_SPEED = 600.0;
        // Trailing edge bows back at its middle: corners lag (1 - LIQUID_BOW_DEPTH) of the centre.
        constexpr double LIQUID_BOW_DEPTH = 0.5;
        // Trailing corners taper inward cross-axis by this fraction of the centre lag. The taper
        // and the bow both follow t^2, so the side edges sag into curves toward the tail instead of
        // sloping straight.
        constexpr double LIQUID_TAPER_RATIO = 0.18;
        // Grip relaxes toward its target with this time constant, so a stop releases the leading
        // face over ~100 ms.
        constexpr double LIQUID_GRIP_RELAX_SECONDS = 0.04;
        // Inertia gain, scaled by momentum: the leading face takes the smoothed deceleration as a
        // forward push at a stop.
        constexpr double LIQUID_STOP_KICK = 2.2;
        // Trailing edge share of the stop kick relative to the leading face, which sets the forward
        // surge.
        constexpr double LIQUID_STOP_TRAIL_RATIO = 1.0;
        // Time constant of the window-velocity estimate, so irregular position updates still read
        // as steady motion.
        constexpr double LIQUID_VELOCITY_SECONDS = 0.06;
        // Time constant of the slower velocity the inertia is differentiated from; averages
        // irregular frames further.
        constexpr double LIQUID_INERTIA_SECONDS = 0.15;
        // Smoothed speed (px/s) below which the head grip releases, so only a sustained stop frees
        // the leading face.
        constexpr double LIQUID_GRIP_QUIET_SPEED = 2.0;
        // Deceleration rate (1/s) relative to speed that counts as a landing and releases the grip
        // at once; a pure stop reads 1/LIQUID_VELOCITY_SECONDS, so steady drag ripple stays below
        // this.
        constexpr double LIQUID_GRIP_LANDING_RATE = 4.0;
        // Window speed cap in shorter sides per second, so a bad sample cannot launch the lattice.
        constexpr double LIQUID_MAX_SPEED_SCALE = 10.0;
        // Head grip ramps from 0 at this q (on the trailing side of the leading face) to 1 at q
        // = 1.
        constexpr double LIQUID_GRIP_START_Q = 0.25;

        // Per-motion variation spreads at variation 1; each factor takes an independent uniform
        // draw r in [-1, 1].
        constexpr double VARY_OMEGA_OCTAVES = 0.4;  // body frequency x 2^(0.4 r): -24% to +32%
        constexpr double VARY_DAMPING =
            0.35;  // underdamped ratio x (1 + 0.35 r), never above critical
        constexpr double VARY_LAG = 0.3;  // lag x (1 + 0.3 r)
        constexpr double VARY_BOW_DEPTH = 0.3;  // bow depth 0.5 + 0.3 r
        constexpr double VARY_TAPER = 0.6;  // taper x (1 + 0.6 r)
        constexpr double VARY_SKEW = 0.5;  // bow centre offset across the motion, in s units
        constexpr double VARY_LEAN = 0.25;  // sideways tail shear as a share of the lag
        constexpr double VARY_KICK = 0.4;  // stop kick x (1 + 0.4 r)
        constexpr double VARY_VELOCITY_SECONDS =
            0.35;  // velocity filter x (1 + 0.35 r): response latency 39-81 ms
        constexpr double MIN_DAMPING_RATIO = 0.1;

        constexpr double MAX_DISPLACEMENT_LIMIT = 120.0;
        constexpr double MAX_DISPLACEMENT_FRACTION = 0.2;
        constexpr double MIN_AREA_RATIO = 0.2;
        constexpr unsigned MAX_HALVINGS = 8;

        constexpr double QUIET_DISPLACEMENT = 0.15;
        constexpr double QUIET_VELOCITY = 2.0;
        constexpr unsigned QUIET_SUBSTEPS = 3;

        struct GridPoint {
            unsigned x;
            unsigned y;
        };

        bool is_finite(Vec2 value) noexcept {
            return std::isfinite(value.x) && std::isfinite(value.y);
        }

        bool is_valid_size(Vec2 size) noexcept {
            return is_finite(size) && size.x > 0.0 && size.y > 0.0;
        }

        // Finite parameters are clamped to [0, 1]. Nonfinite input is kept so Liquid can reject it
        // before integration, rather than being replaced by a fabricated default.
        double normalize_param(double value) noexcept {
            return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : value;
        }

        LiquidParams normalize_params(LiquidParams params) noexcept {
            params.viscosity = normalize_param(params.viscosity);
            params.elasticity = normalize_param(params.elasticity);
            params.momentum = normalize_param(params.momentum);
            params.variation = normalize_param(params.variation);
            return params;
        }

        bool has_finite_params(const LiquidParams &params) noexcept {
            return std::isfinite(params.viscosity) && std::isfinite(params.elasticity) &&
                   std::isfinite(params.momentum) && std::isfinite(params.variation);
        }

        // Damping ratio from momentum: 1 = critically damped (no overshoot). Momentum 0.5 gives a
        // trailing surge of about 20% of the lag after a stop; momentum 1 gives a larger, still
        // decaying surge.
        double damping_ratio(double momentum) noexcept {
            return momentum <= 0.5 ? 1.0 - (1.2 * momentum) : 0.4 - (0.4 * (momentum - 0.5));
        }

        // Displacement magnitude bound: a soft saturation with this scale replaces the old hard
        // clamp for Liquid.
        double displacement_limit(Vec2 size) noexcept {
            return std::min(
                MAX_DISPLACEMENT_LIMIT, MAX_DISPLACEMENT_FRACTION * std::min(size.x, size.y));
        }

        // Soft saturation of one displacement. Magnitudes up to 0.75 of the limit pass through
        // unchanged, so routine per-call constraint adds no damping and the response is independent
        // of call cadence. Above the knee the magnitude follows a tanh that is C1 at the knee and
        // approaches limit. The outward component of velocity is scaled by sech^2 of the tanh, the
        // derivative of the map above the knee, so saturation does not inject energy. Below the
        // knee nothing changes.
        struct SaturationRange {
            double magnitude;
            double limit;
        };

        void soft_saturate(Vec2 &displacement, Vec2 &velocity, SaturationRange range) noexcept {
            const double knee = 0.75 * range.limit;
            if (range.magnitude <= knee) {
                return;
            }
            const double span = range.limit - knee;
            const double curve = std::tanh((range.magnitude - knee) / span);
            const double mapped = knee + (span * curve);
            const double normalX = displacement.x / range.magnitude;
            const double normalY = displacement.y / range.magnitude;
            const double radialVelocity = (velocity.x * normalX) + (velocity.y * normalY);
            const double secH2 = 1.0 - (curve * curve);
            velocity.x -= (1.0 - secH2) * radialVelocity * normalX;
            velocity.y -= (1.0 - secH2) * radialVelocity * normalY;
            displacement = {.x = normalX * mapped, .y = normalY * mapped};
        }

        bool is_zero(const Field &field) noexcept {
            return !std::ranges::any_of(
                field, [](const Vec2 &position) { return position.x != 0.0 || position.y != 0.0; });
        }

        bool is_zero(Vec2 value) noexcept {
            return value.x == 0.0 && value.y == 0.0;
        }

        Vec2 rest_position(GridPoint point, Vec2 size) noexcept {
            return {.x = size.x * point.x / CELLS, .y = size.y * point.y / CELLS};
        }

        double signed_area(Vec2 first, Vec2 second, Vec2 third) noexcept {
            return 0.5 * (((second.x - first.x) * (third.y - first.y)) -
                             ((second.y - first.y) * (third.x - first.x)));
        }

        // Corners of the two triangles in the given cell, in renderer order.
        std::array<GridPoint, 3> triangle_corners(GridPoint cell, unsigned triangle) noexcept {
            if (triangle == 0) {
                return {
                    GridPoint{.x = cell.x, .y = cell.y},
                    GridPoint{.x = cell.x, .y = cell.y + 1},
                    GridPoint{.x = cell.x + 1, .y = cell.y},
                };
            }
            return {
                GridPoint{.x = cell.x + 1, .y = cell.y},
                GridPoint{.x = cell.x, .y = cell.y + 1},
                GridPoint{.x = cell.x + 1, .y = cell.y + 1},
            };
        }

        struct MotionFields {
            std::reference_wrapper<const Field> displacements;
            std::reference_wrapper<const Field> velocities;
        };

        bool is_quiet(MotionFields fields) noexcept {
            const Field &displacements = fields.displacements.get();
            const Field &velocities = fields.velocities.get();
            constexpr double maxDisplacemenT2 = QUIET_DISPLACEMENT * QUIET_DISPLACEMENT;
            constexpr double maxVelocitY2 = QUIET_VELOCITY * QUIET_VELOCITY;
            const auto *velocity_it = velocities.data();
            for (const Vec2 &displacement : displacements) {
                const Vec2 &velocity = *velocity_it++;
                if ((displacement.x * displacement.x) + (displacement.y * displacement.y) >=
                        maxDisplacemenT2 ||
                    (velocity.x * velocity.x) + (velocity.y * velocity.y) >= maxVelocitY2) {
                    return false;
                }
            }
            return true;
        }

        // Head grip for a lattice coordinate q in [-1, 1] (q = 1 is the leading face): 0 on the
        // body, rising smoothly to 1 at the leading face. Smoothstep keeps forces continuous across
        // the ramp.
        double head_grip(double coordinate) noexcept {
            return smoothstep(LIQUID_GRIP_START_Q, 1.0, coordinate);
        }

        // Derivative along one lattice line: central inside, one-sided at the two free edges.
        // `sample(index)` returns the scalar along the line; `spacing` is the lattice spacing.
        template <typename Sample>
        double line_slope(Sample sample, unsigned index, double spacing) noexcept {
            if (index == 0) {
                return (sample(1) - sample(0)) / spacing;
            }
            if (index == SIDE - 1) {
                return (sample(SIDE - 1) - sample(SIDE - 2)) / spacing;
            }
            return (sample(index + 1) - sample(index - 1)) / (2.0 * spacing);
        }

        // Second difference along one lattice line with mirror ghosts at the free edges.
        // The ghost takes the interior neighbour's value, so the edge node feels no outward pull.
        template <typename Sample>
        double line_laplacian(Sample sample, unsigned index) noexcept {
            const double left = (index == 0) ? sample(1) : sample(index - 1);
            const double right = (index == SIDE - 1) ? sample(SIDE - 2) : sample(index + 1);
            return left + right - (2.0 * sample(index));
        }

        struct LatticeColumn {
            unsigned value;
        };
        struct LatticeRow {
            unsigned value;
        };
        struct ShearWeightX {
            double value;
        };
        struct ShearWeightY {
            double value;
        };

        // Anisotropic index-space Laplacian of one Vec2 component; weights scale each axis.
        double shear_laplacian(ConstFieldView field,
            double Vec2::*component,
            LatticeColumn column,
            LatticeRow row,
            ShearWeightX weight_x,
            ShearWeightY weight_y) noexcept {
            const double laplaceX = line_laplacian(
                [&](unsigned index) { return field[index, row.value].*component; }, column.value);
            const double laplaceY = line_laplacian(
                [&](unsigned index) { return field[column.value, index].*component; }, row.value);
            return (weight_x.value * laplaceX) + (weight_y.value * laplaceY);
        }

        // Catmull-Rom cubic from start to end as fraction runs from 0 to 1.
        double catmull_rom(
            double before, double start, double end, double after, double fraction) noexcept {
            return start +
                   (0.5 * fraction *
                       (end - before +
                           (fraction *
                               ((2.0 * before) - (5.0 * start) + (4.0 * end) - after +
                                   (fraction * ((3.0 * (start - end)) + after - before))))));
        }

    }  // namespace

    LiquidMesh::LiquidMesh(LiquidParams params, std::uint64_t seed) noexcept
        : m_params(normalize_params(params)),
          m_shear_damping(
              LIQUID_SHEAR_DAMPING_MIN + (LIQUID_SHEAR_DAMPING_RANGE * m_params.viscosity)),
          m_rng(seed) {
        roll_character();
    }

    double LiquidMesh::draw_unit() noexcept {
        // Uniform in [-1, 1) from the top 53 bits of m_rng.
        return (2.0 * unit_draw(m_rng)) - 1.0;
    }

    void LiquidMesh::roll_character() noexcept {
        for (double &value : m_character) {
            value = draw_unit();
        }
        update_coefficients();
    }

    void LiquidMesh::set_params(LiquidParams params) noexcept {
        m_params = normalize_params(params);
        update_coefficients();
    }

    void LiquidMesh::update_coefficients() noexcept {
        m_shear_damping =
            LIQUID_SHEAR_DAMPING_MIN + (LIQUID_SHEAR_DAMPING_RANGE * m_params.viscosity);
        const double amount = std::isfinite(m_params.variation) ? m_params.variation : 0.0;
        std::array<double, 9> draws{};
        for (std::size_t i = 0; i < draws.size(); ++i) {
            draws.at(i) = amount * m_character.at(i);
        }

        const double omega =
            LIQUID_BASE_OMEGA *
            std::exp2(m_params.elasticity - 0.5 + (VARY_OMEGA_OCTAVES * std::get<0>(draws)));
        double zeta = damping_ratio(m_params.momentum);
        if (zeta < 1.0) {
            zeta = std::clamp(
                zeta * (1.0 + (VARY_DAMPING * std::get<1>(draws))), MIN_DAMPING_RATIO, 1.0);
        }
        m_body_stiffness = omega * omega;
        m_body_damping = 2.0 * zeta * omega;
        m_head_stiffness = LIQUID_HEAD_STIFFNESS_SCALE * m_body_stiffness;
        // Head is always critically damped, so its damping is 2 * sqrt(stiffness).
        m_head_damping = 2.0 * std::sqrt(m_head_stiffness);

        m_lag_gain = 1.0 + (VARY_LAG * std::get<2>(draws));
        m_bow_depth = LIQUID_BOW_DEPTH + (VARY_BOW_DEPTH * std::get<3>(draws));
        m_taper_ratio = LIQUID_TAPER_RATIO * (1.0 + (VARY_TAPER * std::get<4>(draws)));
        m_skew = VARY_SKEW * std::get<5>(draws);
        m_lean = VARY_LEAN * std::get<6>(draws);
        m_kick_gain = 1.0 + (VARY_KICK * std::get<7>(draws));
        m_velocity_seconds =
            LIQUID_VELOCITY_SECONDS * (1.0 + (VARY_VELOCITY_SECONDS * std::get<8>(draws)));
    }

    void LiquidMesh::reset() noexcept {
        m_displacements.fill(Vec2{});
        m_velocities.fill(Vec2{});
        m_grip.fill(0.0);
        m_pending_delta = {};
        m_window_velocity = {};
        m_smooth_delta = {};
        m_smooth_time = 0.0;
        m_inertia = {};
        m_slow_delta = {};
        m_slow_time = 0.0;
        m_slow_velocity = {};
        m_strength = 0.0;
        m_accumulator = 0.0;
        m_quiet_steps = 0;
    }

    void LiquidMesh::record_translation(Vec2 delta, Vec2 size, double strength) noexcept {
        // A nonfinite Liquid parameter has no defined response, so the field must not be excited.
        if (!is_finite(delta) || !is_valid_size(size) || !std::isfinite(strength) ||
            strength <= 0.0 || !has_finite_params(m_params)) {
            reset();
            return;
        }

        const double length = std::hypot(delta.x, delta.y);
        if (!std::isfinite(length)) {
            reset();
            return;
        }

        if (length > 0.0) {
            // Each movement from rest gets its own character, so meshes moved by the same delta
            // still differ.
            if (settled()) {
                roll_character();
            }
            m_pending_delta.x += delta.x;
            m_pending_delta.y += delta.y;
            m_strength = strength;
            m_quiet_steps = 0;
        }

        // Applies bounds and triangle protection to the field, including for zero delta.
        constrain(size);
    }

    // Liquid substep. The field d relaxes toward a steady lag field that depends
    // only on window velocity: the trailing edge bows back at its middle, the trailing corners
    // taper inward cross-axis, and the leading face carries no lag. Each node blends body and head
    // stiffness by its grip. Neighbour coupling (shear and pressure) smooths the field into one
    // continuous body. When motion stops the lag field returns to zero, so the trailing mass surges
    // forward and rings down. Divergence and every acceleration read only old state, so the update
    // is simultaneous.
    void LiquidMesh::integrate_liquid_substep(Vec2 size) noexcept {
        Field &displacements = m_displacements;
        Field &velocities = m_velocities;
        Field &accelerations = m_accelerations;
        const ConstFieldView field{displacements.data()};
        const ConstFieldView velocityField{velocities.data()};
        const FieldView accelerationField{accelerations.data()};
        const ScalarView divergence{m_divergence.data()};
        const ConstScalarView divergenceField{m_divergence.data()};
        const ScalarView gripField{m_grip.data()};

        const Vec2 spacing{.x = size.x / CELLS, .y = size.y / CELLS};
        // Scale each axis's shear so the tighter axis keeps the index-space stiffness and
        // the looser axis is weakened in proportion, giving comparable physical coupling.
        const double tighter = std::min(spacing.x, spacing.y);
        const double weightX = (tighter / spacing.x) * (tighter / spacing.x);
        const double weightY = (tighter / spacing.y) * (tighter / spacing.y);
        const double waveSpeed = LIQUID_WAVE_SPEED_SCALE * std::min(size.x, size.y);
        const double waveSpeeD2 = waveSpeed * waveSpeed;

        for (unsigned div_row = 0; div_row < SIDE; ++div_row) {
            for (unsigned div_col = 0; div_col < SIDE; ++div_col) {
                const double slopeX = line_slope(
                    [&](unsigned column) { return field[column, div_row].x; }, div_col, spacing.x);
                const double slopeY = line_slope(
                    [&](unsigned row) { return field[div_col, row].y; }, div_row, spacing.y);
                divergence[div_col, div_row] = slopeX + slopeY;
            }
        }

        // Lag magnitude in px: quadratic in speed for slow drags, about linear for fast ones.
        const double speed = std::hypot(m_window_velocity.x, m_window_velocity.y);
        const double lag = speed > 0.0 ? LIQUID_LAG_SECONDS * m_lag_gain * m_strength * speed *
                                             speed / (speed + LIQUID_LAG_SPEED)
                                       : 0.0;
        // With no motion the lag is zero, so the direction is unused and any unit vector serves.
        const double dirX = speed > 0.0 ? m_window_velocity.x / speed : 1.0;
        const double dirY = speed > 0.0 ? m_window_velocity.y / speed : 0.0;
        const double perpX = -dirY;
        const double perpY = dirX;
        // A unit direction has |dx| + |dy| >= 1, so this normalizer is always positive.
        const double normalizer = 0.5 * (std::abs(dirX) + std::abs(dirY));
        const double gripBlend =
            1.0 - std::exp(-LIQUID_SUBSTEP_SECONDS / LIQUID_GRIP_RELAX_SECONDS);
        const double shearDamping = m_shear_damping;
        // The bow's deepest point sits at s = m_skew; dividing by 1 + |skew| keeps the far corner's
        // lag at (1 - bow depth) of the deepest point, so a skewed bow never turns a trailing
        // corner forward.
        const double skewScale = 1.0 / (1.0 + std::abs(m_skew));
        // Landing: smoothed deceleration is a large share of speed, so the front releases at once
        // instead of waiting for the smoothed speed to fall through the quiet threshold.
        const bool landing =
            std::hypot(m_inertia.x, m_inertia.y) > LIQUID_GRIP_LANDING_RATE * speed;

        for (unsigned row = 0; row < SIDE; ++row) {
            for (unsigned col = 0; col < SIDE; ++col) {
                // Lattice position relative to the centre, in [-0.5, 0.5].
                const double latticeX = (static_cast<double>(col) / CELLS) - 0.5;
                const double latticeY = (static_cast<double>(row) / CELLS) - 0.5;
                // q: -1 at the trailing edge, +1 at the leading face. s: -1..1 across the motion.
                const double alongMotion =
                    std::clamp(((latticeX * dirX) + (latticeY * dirY)) / normalizer, -1.0, 1.0);
                const double acrossMotion =
                    std::clamp(((latticeX * perpX) + (latticeY * perpY)) / normalizer, -1.0, 1.0);
                // Grip relaxes toward head grip while moving and toward zero when still, so a stop
                // releases the front.
                gripField[col, row] +=
                    ((speed > LIQUID_GRIP_QUIET_SPEED && !landing ? head_grip(alongMotion) : 0.0) -
                        gripField[col, row]) *
                    gripBlend;
                const double grip = gripField[col, row];
                const double stiffness =
                    (m_body_stiffness * (1.0 - grip)) + (m_head_stiffness * grip);
                const double lead = std::max(alongMotion, 0.0);
                const double trail = std::max(-alongMotion, 0.0);
                // Inertia weights: the leading face carries the push forward and the trailing edge
                // a weaker share.
                const double kickWeight =
                    LIQUID_STOP_KICK * m_kick_gain * m_params.momentum *
                    ((lead * lead) + (LIQUID_STOP_TRAIL_RATIO * trail * trail));
                const double damping = (m_body_damping * (1.0 - grip)) + (m_head_damping * grip);

                // t: 1 at the trailing edge, 0 at the leading face. The trailing edge bows back at
                // its middle and the trailing corners taper cross-axis; both follow t^2 so the side
                // edges curve toward the tail. The character skews the bow off-centre and leans the
                // tail sideways (a shear along perp).
                const double tailBlend = 0.5 * (1.0 - alongMotion);
                const double tailBlendSquared = tailBlend * tailBlend;
                const double offset = (acrossMotion - m_skew) * skewScale;
                const double bow = tailBlendSquared * (1.0 - (m_bow_depth * offset * offset));
                const double taper =
                    lag * tailBlendSquared * ((m_taper_ratio * acrossMotion) + m_lean);
                const Vec2 lagField{
                    .x = -((lag * bow * dirX) + (taper * perpX)),
                    .y = -((lag * bow * dirY) + (taper * perpY)),
                };

                const double gradX = line_slope(
                    [&](unsigned column) { return divergenceField[column, row]; }, col, spacing.x);
                const double gradY = line_slope(
                    [&](unsigned index) { return divergenceField[col, index]; }, row, spacing.y);

                const double coupledX = (LIQUID_SHEAR_STIFFNESS * shear_laplacian(field,
                                                                      &Vec2::x,
                                                                      LatticeColumn{col},
                                                                      LatticeRow{row},
                                                                      ShearWeightX{weightX},
                                                                      ShearWeightY{weightY})) +
                                        (shearDamping * shear_laplacian(velocityField,
                                                            &Vec2::x,
                                                            LatticeColumn{col},
                                                            LatticeRow{row},
                                                            ShearWeightX{weightX},
                                                            ShearWeightY{weightY})) +
                                        (waveSpeeD2 * gradX);
                const double coupledY = (LIQUID_SHEAR_STIFFNESS * shear_laplacian(field,
                                                                      &Vec2::y,
                                                                      LatticeColumn{col},
                                                                      LatticeRow{row},
                                                                      ShearWeightX{weightX},
                                                                      ShearWeightY{weightY})) +
                                        (shearDamping * shear_laplacian(velocityField,
                                                            &Vec2::y,
                                                            LatticeColumn{col},
                                                            LatticeRow{row},
                                                            ShearWeightX{weightX},
                                                            ShearWeightY{weightY})) +
                                        (waveSpeeD2 * gradY);

                accelerationField[col, row] = {
                    .x = (-stiffness * (field[col, row].x - lagField.x)) -
                         (damping * velocityField[col, row].x) + coupledX +
                         (m_inertia.x * kickWeight),
                    .y = (-stiffness * (field[col, row].y - lagField.y)) -
                         (damping * velocityField[col, row].y) + coupledY +
                         (m_inertia.y * kickWeight),
                };
            }
        }
        // The pseudo-force decays exponentially across each tick, so its shape does not depend on
        // the tick length.
        const double inertiaDecay = std::exp(-LIQUID_SUBSTEP_SECONDS / LIQUID_INERTIA_SECONDS);
        m_inertia = {.x = m_inertia.x * inertiaDecay, .y = m_inertia.y * inertiaDecay};

        for (std::size_t i = 0; i < displacements.size(); ++i) {
            velocities.at(i).x += accelerations.at(i).x * LIQUID_SUBSTEP_SECONDS;
            velocities.at(i).y += accelerations.at(i).y * LIQUID_SUBSTEP_SECONDS;
            displacements.at(i).x += velocities.at(i).x * LIQUID_SUBSTEP_SECONDS;
            displacements.at(i).y += velocities.at(i).y * LIQUID_SUBSTEP_SECONDS;
        }
    }

    bool LiquidMesh::advance(double elapsed_seconds, Vec2 size) noexcept {
        if (!is_valid_size(size) || !std::isfinite(elapsed_seconds) ||
            elapsed_seconds > STALL_SECONDS || !has_finite_params(m_params)) {
            reset();
            return false;
        }

        // Window velocity is the ratio of exponentially weighted translation to weighted time, so
        // irregular or zero-delta frames average into the true speed instead of reading as a stop.
        // Its change between ticks gives the inertia pseudo-force: only deceleration or reversal
        // along the previous motion is carried forward.
        if (elapsed_seconds > 0.0) {
            const double decay = std::exp(-elapsed_seconds / m_velocity_seconds);
            m_smooth_delta = {
                .x = (m_smooth_delta.x * decay) + m_pending_delta.x,
                .y = (m_smooth_delta.y * decay) + m_pending_delta.y,
            };
            m_smooth_time = (m_smooth_time * decay) + elapsed_seconds;
            Vec2 velocity{
                .x = m_smooth_delta.x / m_smooth_time,
                .y = m_smooth_delta.y / m_smooth_time,
            };
            if (!is_finite(velocity)) {
                reset();
                return false;
            }
            const double speed = std::hypot(velocity.x, velocity.y);
            const double cap = LIQUID_MAX_SPEED_SCALE * std::min(size.x, size.y);
            if (speed > cap) {
                velocity.x *= cap / speed;
                velocity.y *= cap / speed;
            }
            // Slower velocity for the inertia: averaging over zero-delta frames keeps lumpy
            // arrivals from reading as deceleration, so only a real stop or reversal pushes the
            // leading face.
            const double slowDecay = std::exp(-elapsed_seconds / LIQUID_INERTIA_SECONDS);
            m_slow_delta = {
                .x = (m_slow_delta.x * slowDecay) + m_pending_delta.x,
                .y = (m_slow_delta.y * slowDecay) + m_pending_delta.y,
            };
            m_slow_time = (m_slow_time * slowDecay) + elapsed_seconds;
            Vec2 slow_velocity{
                .x = m_slow_delta.x / m_slow_time,
                .y = m_slow_delta.y / m_slow_time,
            };
            if (!is_finite(slow_velocity)) {
                reset();
                return false;
            }
            // Bound the estimate before differentiating and storing it, not just the lag speed.
            const double slowSpeed = std::hypot(slow_velocity.x, slow_velocity.y);
            if (slowSpeed > cap) {
                slow_velocity.x *= cap / slowSpeed;
                slow_velocity.y *= cap / slowSpeed;
            }
            // Raw deceleration along the previous slow motion; zero on acceleration or steady drag.
            Vec2 raw_decel{};
            const double previousSlowSpeed = std::hypot(m_slow_velocity.x, m_slow_velocity.y);
            if (previousSlowSpeed > 0.0) {
                const double dirX = m_slow_velocity.x / previousSlowSpeed;
                const double dirY = m_slow_velocity.y / previousSlowSpeed;
                const double dvx = (slow_velocity.x - m_slow_velocity.x) / elapsed_seconds;
                const double dvy = (slow_velocity.y - m_slow_velocity.y) / elapsed_seconds;
                const double decel = -((dvx * dirX) + (dvy * dirY));
                if (decel > 0.0) {
                    raw_decel = {.x = dirX * decel, .y = dirY * decel};
                }
            }
            m_slow_velocity = slow_velocity;
            // Tick-start rate of an exponential pseudo-force whose integral over this tick equals
            // the velocity change: R0 * tau * (1 - exp(-dt/tau)) = raw_decel * dt. Substeps decay
            // it, so cadence does not change the push.
            const double tickShape = -std::expm1(-elapsed_seconds / LIQUID_INERTIA_SECONDS);
            const double tickGain = elapsed_seconds / (LIQUID_INERTIA_SECONDS * tickShape);
            m_inertia = {.x = raw_decel.x * tickGain, .y = raw_decel.y * tickGain};
            m_window_velocity = velocity;
            m_pending_delta = {};
        }

        // Applies the current geometry's bounds even when no substep runs.
        if (!constrain(size)) {
            return false;
        }

        if (settled()) {
            m_accumulator = 0.0;
            m_quiet_steps = 0;
            return false;
        }

        m_accumulator += std::max(0.0, std::min(elapsed_seconds, MAX_FRAME_SECONDS));

        unsigned steps = 0;
        while (m_accumulator >= LIQUID_SUBSTEP_SECONDS - ACCUMULATOR_TOLERANCE) {
            if (steps == MAX_SUBSTEPS_PER_ADVANCE) {
                m_accumulator = 0.0;
                break;
            }
            m_accumulator -= LIQUID_SUBSTEP_SECONDS;
            ++steps;

            integrate_liquid_substep(size);

            if (!constrain(size)) {
                return false;
            }

            // The lattice may only sleep when the window is effectively still too: a driven
            // window keeps the mesh awake even while its steady lag is subpixel.
            const bool windowQuiet =
                (std::hypot(m_window_velocity.x, m_window_velocity.y) < QUIET_VELOCITY);
            const bool quiet = windowQuiet && is_quiet({.displacements = m_displacements,
                                                  .velocities = m_velocities});
            if (quiet) {
                if (++m_quiet_steps >= QUIET_SUBSTEPS) {
                    reset();
                    return false;
                }
            } else {
                m_quiet_steps = 0;
            }
        }

        return !settled();
    }

    bool LiquidMesh::settled() const noexcept {
        if (!is_zero(m_displacements) || !is_zero(m_velocities)) {
            return false;
        }
        return is_zero(m_window_velocity) && is_zero(m_pending_delta);
    }

    Vec2 LiquidMesh::sample_displacement(
        double horizontal_fraction, double vertical_fraction) const noexcept {
        if (!std::isfinite(horizontal_fraction) || !std::isfinite(vertical_fraction)) {
            return {};
        }

        const double gridX = std::clamp(horizontal_fraction, 0.0, 1.0) * CELLS;
        const double gridY = std::clamp(vertical_fraction, 0.0, 1.0) * CELLS;
        const int cellCount = static_cast<int>(CELLS);
        const int col = std::min(static_cast<int>(std::floor(gridX)), cellCount - 1);
        const int rowValue = std::min(static_cast<int>(std::floor(gridY)), cellCount - 1);
        const double fractionX = gridX - col;
        const double fractionY = gridY - rowValue;

        const ConstFieldView field{m_displacements.data()};
        // Node values with edge clamping, so the spline reproduces the boundary field.
        const auto node = [&](int column, int row) -> Vec2 {
            const unsigned clampedCol = static_cast<unsigned>(std::clamp(column, 0, cellCount));
            const unsigned clampedRow = static_cast<unsigned>(std::clamp(row, 0, cellCount));
            return field[clampedCol, clampedRow];
        };

        // Interpolate along x for the four rows around the sample, then along y.
        std::array<Vec2, 4> column{};
        int row_offset = 0;
        for (auto &sample : column) {
            const int rowIndex = rowValue - 1 + row_offset++;
            const Vec2 sampleBack = node(col - 1, rowIndex);
            const Vec2 sampleLeft = node(col, rowIndex);
            const Vec2 sampleRight = node(col + 1, rowIndex);
            const Vec2 sampleNext = node(col + 2, rowIndex);
            sample = {
                .x =
                    catmull_rom(sampleBack.x, sampleLeft.x, sampleRight.x, sampleNext.x, fractionX),
                .y =
                    catmull_rom(sampleBack.y, sampleLeft.y, sampleRight.y, sampleNext.y, fractionX),
            };
        }
        return {
            .x = catmull_rom(std::get<0>(column).x,
                std::get<1>(column).x,
                std::get<2>(column).x,
                std::get<3>(column).x,
                fractionY),
            .y = catmull_rom(std::get<0>(column).y,
                std::get<1>(column).y,
                std::get<2>(column).y,
                std::get<3>(column).y,
                fractionY),
        };
    }

    bool LiquidMesh::constrain(Vec2 size) noexcept {
        for (std::size_t i = 0; i < m_displacements.size(); ++i) {
            if (!is_finite(m_displacements.at(i)) || !is_finite(m_velocities.at(i))) {
                reset();
                return false;
            }
        }

        const double limitValue = displacement_limit(size);
        for (std::size_t i = 0; i < m_displacements.size(); ++i) {
            Vec2 &displacement = m_displacements.at(i);
            Vec2 &velocity = m_velocities.at(i);
            const double magnitudeValue = std::hypot(displacement.x, displacement.y);
            if (magnitudeValue > 0.0) {
                soft_saturate(
                    displacement, velocity, {.magnitude = magnitudeValue, .limit = limitValue});
            }
        }

        for (unsigned halvings = 0;; ++halvings) {
            if (valid_triangles(size)) {
                return true;
            }
            if (halvings == MAX_HALVINGS) {
                break;
            }
            for (std::size_t i = 0; i < m_displacements.size(); ++i) {
                m_displacements.at(i) = {
                    .x = m_displacements.at(i).x * 0.5,
                    .y = m_displacements.at(i).y * 0.5,
                };
                m_velocities.at(i) = {
                    .x = m_velocities.at(i).x * 0.5, .y = m_velocities.at(i).y * 0.5};
            }
        }

        reset();
        return false;
    }

    bool LiquidMesh::valid_triangles(Vec2 size) const noexcept {
        const ConstFieldView field{m_displacements.data()};
        for (unsigned cell_row = 0; cell_row < CELLS; ++cell_row) {
            for (unsigned cell_column = 0; cell_column < CELLS; ++cell_column) {
                for (unsigned triangle = 0; triangle < 2; ++triangle) {
                    const auto corners =
                        triangle_corners({.x = cell_column, .y = cell_row}, triangle);
                    std::array<Vec2, 3> rest{};
                    std::array<Vec2, 3> deformed{};
                    auto *rest_point = rest.data();
                    auto *deformed_point = deformed.data();
                    for (const GridPoint &corner : corners) {
                        *rest_point = rest_position(corner, size);
                        const Vec2 displacement = field[corner.x, corner.y];
                        *deformed_point = {
                            .x = rest_point->x + displacement.x,
                            .y = rest_point->y + displacement.y,
                        };
                        ++rest_point;
                        ++deformed_point;
                    }

                    // Rest orientation is the same sign for all triangles, so the ratio is positive
                    // while orientation is kept and negative or zero after a foldover or collapse.
                    const double restArea =
                        signed_area(std::get<0>(rest), std::get<1>(rest), std::get<2>(rest));
                    if (!std::isfinite(restArea) || restArea == 0.0) {
                        return false;
                    }
                    const double area = signed_area(
                        std::get<0>(deformed), std::get<1>(deformed), std::get<2>(deformed));
                    if (!(area / restArea >= MIN_AREA_RATIO)) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

}  // namespace hyprimate

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <optional>
#include <span>

#include "shared/Core.hpp"
#include "window/liquid/EdgeTransition.hpp"
#include "window/liquid/LiquidMesh.hpp"
#include "window/shared/EdgeFrame.hpp"

namespace hyprimate {
    namespace {

        constexpr double ACCUMULATOR_TOLERANCE = 1e-9;
        constexpr double REFERENCE_STRENGTH = 0.65;
        // Bead.
        constexpr double RADIUS_PER_SIDE = 0.14, RADIUS_MIN = 20.0, RADIUS_MAX = 80.0;
        constexpr double RADIUS_FIT = 0.95;  // r <= this fraction of the capture half-extents
        constexpr double HOVER_PER_PINCH = 1.25;  // nh = r + HOVER_PER_PINCH * Lp
        // Hop: the bead centre rises from behind the edge to its hover point.
        constexpr double HOP_OMEGA =
            22.0;  // rad/s at elasticity 0.5, scaled by 2^(elasticity - 0.5)
        constexpr double HOP_ZETA_STIFF = 0.8, HOP_ZETA_LOOSE = 0.45;  // momentum 0 / 1
        // Grow: the spreads take the bead to the window's extents (tangential first, then normal).
        constexpr double GROW_OMEGA = 15.0;  // rad/s at elasticity 0.5
        constexpr double GROW_ZETA_STIFF = 0.85, GROW_ZETA_LOOSE = 0.5;  // momentum 0 / 1
        constexpr double GROW_NORMAL_RATIO = 0.75;
        // Black edge liquid, scaled with the bead.
        constexpr double TUCK_PER_RADIUS = 0.35, TUCK_MIN = 5.0, TUCK_MAX = 20.0;
        constexpr double PINCH_PER_RADIUS = 1.1, PINCH_MIN = 16.0, PINCH_MAX = 72.0;
        constexpr double NECK_PER_RADIUS = 0.9, NECK_MIN = 12.0, NECK_MAX = 64.0;
        constexpr double CROSS_SKIRT_PER_TUCK = 2.5;
        // Recoil after the snap.
        constexpr double RECOIL_OMEGA = 28.0;
        constexpr double RECOIL_ZETA_STIFF = 0.6, RECOIL_ZETA_LOOSE = 0.2;
        constexpr double RECOIL_SKIRT_GROWTH = 0.6, RECOIL_SKIRT_SECONDS = 0.06,
                         RECOIL_PLATEAU_SECONDS = 0.03;
        // Snap fallbacks: hop at apex or at rest.
        constexpr double REST_HOP_PIXELS = 0.5, REST_HOP_PIXELS_PER_SECOND = 5.0;
        // Close.
        constexpr double CLOSE_SECONDS = 0.46;
        constexpr double SHRINK_END = 0.45;  // normal shrink ends here (fraction of the close)
        constexpr double SHRINK_TANGENT_START = 0.05, SHRINK_TANGENT_SPAN = 0.5;
        constexpr double DIVE_MARGIN =
            2.0;  // px beyond the bead's far side when the close completes
        constexpr double SPLASH_SECONDS =
            0.42;  // at elasticity 0.5; scaled by 2^(0.5 - elasticity)
        constexpr double SPLASH_PEAK_X = 0.22;  // impulse peak in normalised time
        constexpr double SPLASH_PER_RADIUS = 0.9;  // height at the peak, per radius
        constexpr double SPLASH_SKIRT = 0.55;  // skirt half-width per radius
        // Settling thresholds.
        constexpr double QUIET_PIXELS = 0.15, QUIET_PIXELS_PER_SECOND = 2.0;
        constexpr double QUIET_SPREAD = 1e-4,
                         QUIET_SPREAD_PER_SECOND =
                             1e-3;  // spreads are unitless; ~0.1 px on a 1000 px half-extent
        // Ceiling for the requested-duration settling probe in begin(): 10 simulated seconds at
        // the 240 Hz substep. The slowest natural settling (loosest elasticity/momentum) takes
        // only a few seconds, so normal trajectories keep their exact step count; the cap only
        // guarantees the probe terminates and m_total_steps cannot overflow.
        constexpr int REQUESTED_PROBE_MAX_STEPS = 2400;

        double lerp(double start, double end, double fraction) {
            return start + ((end - start) * fraction);
        }

        double ease_in_out_cubic(double progress) {
            progress = std::clamp(progress, 0.0, 1.0);
            return progress < 0.5 ? 4.0 * progress * progress * progress
                                  : 1.0 - (std::pow((-2.0 * progress) + 2.0, 3.0) / 2.0);
        }

        // Splash impulse in normalised time x: peaks at 1 when x = SPLASH_PEAK_X, is 0 outside (0,
        // 1) and ends at 0 at x = 1.
        double splash_impulse(double progress) {
            if (progress <= 0.0 || progress >= 1.0) {
                return 0.0;
            }
            const double peakRatio = progress / SPLASH_PEAK_X;
            return peakRatio * std::exp(1.0 - peakRatio) * (1.0 - smoothstep(0.7, 1.0, progress));
        }

        // Semi-implicit Euler toward `target`. Stable for omega * dt < 2; the largest omega used
        // (recoil, ~40 rad/s) gives omega * dt ~ 0.17 at 240 Hz substeps.
        template <typename S>
        void spring(S &state, double target, double omega, double zeta) {
            const double accel =
                (-omega * omega * (state.value - target)) - (2.0 * zeta * omega * state.velocity);
            state.velocity += accel * LIQUID_SUBSTEP_SECONDS;
            state.value += state.velocity * LIQUID_SUBSTEP_SECONDS;
        }

        bool valid_frame(const EdgeFrame &frame) {
            const std::array values = {
                frame.edge_distance,
                frame.capture_far,
                frame.body_near,
                frame.body_far,
                frame.body_t0,
                frame.body_t1,
            };
            for (const double value : values) {
                if (!std::isfinite(value)) {
                    return false;
                }
            }
            return frame.edge_distance > 0.0 && frame.capture_far > frame.edge_distance &&
                   frame.body_near >= 0.0 && frame.body_far > frame.body_near &&
                   frame.body_t1 > frame.body_t0;
        }

        // Radially homogeneous outline map in units of the capture half-extents. The rectangle
        // outline (max(|x|,|y|) = 1) is carried onto the superellipse of exponent n = 2 /
        // roundness; every ray from the centre maps onto itself, so the image cannot fold. `inv_n`
        // is 1/n. Callers pass the rectangle through unchanged (roundness below 2e-4).
        Vec2 outline(Vec2 point, double n, double inv_n) {
            const double absX = std::abs(point.x);
            const double absY = std::abs(point.y);
            const double rho = std::max(absX, absY);
            if (!(rho > 0.0)) {
                return point;
            }
            const double dirX = absX / rho;
            const double dirY = absY / rho;  // direction on the rectangle outline, max = 1
            const double outlineScale =
                std::pow(std::pow(dirX, n) + std::pow(dirY, n), inv_n);  // in [1, 2^(1/n)]
            return {.x = point.x / outlineScale, .y = point.y / outlineScale};
        }

    }  // namespace

    void EdgeTransition::begin(Transition kind,
        const EdgeFrame &frame,
        const TransitionParams &params,
        double strength,
        bool close_splash) noexcept {
        const bool continuing = kind == Transition::Close && m_phase == Phase::Opening;
        const EdgeTransition previous = *this;
        reset();
        const EdgeFrame &chosen = continuing ? previous.m_frame : frame;
        if (!valid_frame(chosen) || !std::isfinite(params.elasticity) ||
            !std::isfinite(params.momentum) || !std::isfinite(strength) || strength <= 0.0 ||
            (params.duration_ms != -1.0 &&
                (!std::isfinite(params.duration_ms) || params.duration_ms <= 0.0))) {
            return;
        }

        m_frame = chosen;
        const double elasticityValue = std::clamp(params.elasticity, 0.0, 1.0);
        const double momentumValue = std::clamp(params.momentum, 0.0, 1.0);
        m_half_n = m_frame.capture_far - m_frame.edge_distance;
        if (continuing) {
            // The Close continues from the interrupted open's bead: the bead's size, and the
            // liquid geometry derived from it, survive the new strength.
            m_radius = previous.m_radius;
        } else {
            const double strengthScale = std::clamp(strength / REFERENCE_STRENGTH, 0.25, 1.5);
            const double width =
                std::min(m_frame.body_t1 - m_frame.body_t0, std::numeric_limits<double>::max());
            const double depth = m_frame.body_far - m_frame.body_near;
            // The capture contains the body, so its tangential half-extent is at least width / 2;
            // using that bound keeps the bead inside both capture half-extents without needing the
            // capture size here.
            const double fit = RADIUS_FIT * std::min(m_half_n, 0.5 * width);
            m_radius = std::min(
                std::clamp(RADIUS_PER_SIDE * std::min(width, depth), RADIUS_MIN, RADIUS_MAX) *
                    strengthScale,
                fit);
        }
        m_tuck = std::clamp(TUCK_PER_RADIUS * m_radius, TUCK_MIN, TUCK_MAX);
        m_pinch = std::clamp(PINCH_PER_RADIUS * m_radius, PINCH_MIN, PINCH_MAX);
        m_neck_skirt = std::clamp(NECK_PER_RADIUS * m_radius, NECK_MIN, NECK_MAX);
        m_cross_skirt = CROSS_SKIRT_PER_TUCK * m_tuck;
        m_hover = m_radius + (HOVER_PER_PINCH * m_pinch);
        m_recoil_omega = RECOIL_OMEGA * std::exp2(elasticityValue - 0.5);
        m_recoil_zeta = lerp(RECOIL_ZETA_STIFF, RECOIL_ZETA_LOOSE, momentumValue);
        m_grow_omega = GROW_OMEGA * std::exp2(elasticityValue - 0.5);
        m_grow_zeta = lerp(GROW_ZETA_STIFF, GROW_ZETA_LOOSE, momentumValue);

        if (kind == Transition::Open) {
            m_hop_omega = HOP_OMEGA * std::exp2(elasticityValue - 0.5);
            m_hop_zeta = lerp(HOP_ZETA_STIFF, HOP_ZETA_LOOSE, momentumValue);
            m_hop = {.value = -m_radius, .velocity = 0.0};  // bead fully behind the edge
            m_nc = -m_radius;
            m_phase = Phase::Opening;
        } else {
            m_duration = CLOSE_SECONDS * std::exp2(0.5 - elasticityValue);
            m_close_momentum = momentumValue;
            m_close_splash = close_splash;
            m_splash_duration = SPLASH_SECONDS * std::exp2(0.5 - elasticityValue);
            m_nc0 = continuing ? previous.m_nc : m_frame.edge_distance;
            m_s_t0 = continuing ? previous.m_spread_t.value : 1.0;
            m_s_n0 = continuing ? previous.m_spread_n.value : 1.0;
            m_spread_t = {.value = m_s_t0, .velocity = 0.0};
            m_spread_n = {.value = m_s_n0, .velocity = 0.0};
            m_nc = m_nc0;
            if (continuing && previous.m_recoiling) {
                m_recoiling = true;
                m_recoil = previous.m_recoil;
                m_snap = previous.m_snap;
                m_recoil_time = previous.m_recoil_time;
            } else if (continuing && previous.m_profile.peak() > 0.0) {
                // Visible open liquid (neck or fillets) snaps into a recoil from its current
                // profile.
                start_recoil(std::get<0>(previous.m_profile.lobes));
            }
            m_phase = Phase::Closing;
        }
        m_taken = m_nc;
        m_taken_t = tangent_centre();
        refresh_profile();
        if (params.duration_ms > 0.0) {
            // The solver's endpoint depends on settling, and may include an inherited recoil.
            // Count the fixed steps once, then play that exact trajectory on the requested clock.
            // The probe is bounded twice over: REQUESTED_PROBE_MAX_STEPS caps the counted steps
            // (normal settling is far below it), and a probe state that leaves the finite domain
            // -- huge admitted frames can overflow the centre/spread arithmetic -- refuses the
            // transition instead of counting a non-convergent or non-finite trajectory. Refusal
            // resets to idle as for invalid input, so callers fall back to no edge transition.
            const auto probeFinite = [](const EdgeTransition &candidate) {
                const std::array values = {
                    candidate.m_nc,
                    candidate.tangent_centre(),
                    candidate.e_normal(),
                    candidate.near_side(),
                    candidate.far_side(),
                    candidate.m_hop.value,
                    candidate.m_hop.velocity,
                    candidate.m_spread_t.value,
                    candidate.m_spread_t.velocity,
                    candidate.m_spread_n.value,
                    candidate.m_spread_n.velocity,
                    candidate.m_recoil.value,
                    candidate.m_recoil.velocity,
                };
                for (const double valueValue : values) {
                    if (!std::isfinite(valueValue)) {
                        return false;
                    }
                }
                return true;
            };
            EdgeTransition probe = *this;
            while (probe.active()) {
                if (m_total_steps >= REQUESTED_PROBE_MAX_STEPS || !probeFinite(probe)) {
                    reset();
                    return;
                }
                probe.step_and_refresh();
                ++m_total_steps;
            }
            if (!probeFinite(probe)) {
                reset();
                return;
            }
            m_requested_ms = params.duration_ms;
        }
    }

    void EdgeTransition::reset() noexcept {
        *this = EdgeTransition{};
    }

    void EdgeTransition::abort() noexcept {
        const bool closing = m_phase == Phase::Closing;
        reset();
        if (closing) {
            m_phase = Phase::Closed;
        }
    }

    bool EdgeTransition::active() const noexcept {
        return m_phase == Phase::Opening || m_phase == Phase::Closing;
    }
    bool EdgeTransition::closed() const noexcept {
        return m_phase == Phase::Closed;
    }

    Vec2 EdgeTransition::bead_centre() const noexcept {
        if (!active()) {
            return {.x = 0.0, .y = 0.0};
        }
        const bool horizontal = runs_horizontally(m_frame.edge);
        const Vec2 inward = inward_normal(m_frame.edge);
        const Vec2 along = horizontal ? Vec2{.x = 1.0, .y = 0.0} : Vec2{.x = 0.0, .y = 1.0};
        const double tangentCentre = tangent_centre();
        const double normalCentre = m_nc - m_frame.edge_distance;
        return {
            .x = (along.x * tangentCentre) + (inward.x * normalCentre),
            .y = (along.y * tangentCentre) + (inward.y * normalCentre),
        };
    }

    Vec2 EdgeTransition::bead_half(Vec2 rest_size) const noexcept {
        const bool horizontal = runs_horizontally(m_frame.edge);
        const double halfT = 0.5 * (horizontal ? rest_size.x : rest_size.y);
        const double halfN = 0.5 * (horizontal ? rest_size.y : rest_size.x);
        if (!active()) {
            return {.x = 0.5 * rest_size.x, .y = 0.5 * rest_size.y};
        }
        const double extentT = m_radius + ((halfT - m_radius) * m_spread_t.value);
        const double extentN = m_radius + ((halfN - m_radius) * m_spread_n.value);
        return horizontal ? Vec2{.x = extentT, .y = extentN} : Vec2{.x = extentN, .y = extentT};
    }

    EdgeTransition::RestMap EdgeTransition::rest_map(Vec2 size) const noexcept {
        RestMap mapping;
        if (!active() || !std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0.0 ||
            size.y <= 0.0) {
            return mapping;
        }
        mapping.identity = false;
        const bool horizontalValue = runs_horizontally(m_frame.edge);
        mapping.horizontal = horizontalValue;
        mapping.along = horizontalValue ? Vec2{.x = 1.0, .y = 0.0} : Vec2{.x = 0.0, .y = 1.0};
        mapping.inward = inward_normal(m_frame.edge);
        mapping.half_t = 0.5 * (horizontalValue ? size.x : size.y);
        mapping.half_n = 0.5 * (horizontalValue ? size.y : size.x);

        const double spreadT = m_spread_t.value;
        const double spreadN = m_spread_n.value;
        const double roundness =
            std::pow(1.0 - std::clamp(std::min(spreadT, spreadN), 0.0, 1.0), 1.5);
        mapping.rectangle =
            !(roundness >= 2e-4);  // exponent > 1e4 is indistinguishable from a rectangle
        if (!mapping.rectangle) {
            mapping.exponent = 2.0 / roundness;
            mapping.inv_exponent = 1.0 / mapping.exponent;
        }

        const double centreT = std::midpoint(m_frame.body_t0, m_frame.body_t1);
        mapping.t_base = centreT * (1.0 - spreadT);
        mapping.t_scale = m_radius + ((mapping.half_t - m_radius) * spreadT);
        // The normal extent comes from `size`, like the tangential one: the frame's capture is
        // taken when the open begins, before decorations (shadow) report their extents, and a stale
        // extent leaves the window short of its rest box.
        mapping.n_base = m_nc - m_frame.edge_distance;
        mapping.n_scale = m_radius + ((mapping.half_n - m_radius) * spreadN);
        return mapping;
    }

    Vec2 EdgeTransition::RestMap::map(Vec2 from_centre) const noexcept {
        if (identity || !std::isfinite(from_centre.x) || !std::isfinite(from_centre.y)) {
            return from_centre;
        }
        // Rest point in units of the capture half-extents.
        const double restT = (horizontal ? from_centre.x : from_centre.y) / half_t;
        const double restN = ((from_centre.x * inward.x) + (from_centre.y * inward.y)) / half_n;
        const Vec2 shape = rectangle ? Vec2{.x = restT, .y = restN}
                                     : outline({.x = restT, .y = restN}, exponent, inv_exponent);
        const double tOut = t_base + (t_scale * shape.x);
        const double nOut = n_base + (n_scale * shape.y);
        return {
            .x = (along.x * tOut) + (inward.x * nOut),
            .y = (along.y * tOut) + (inward.y * nOut),
        };
    }

    Vec2 EdgeTransition::map(Vec2 from_centre, Vec2 size) const noexcept {
        return rest_map(size).map(from_centre);
    }

    Vec2 EdgeTransition::take_travel() noexcept {
        const bool keep = m_phase != Phase::Idle;  // Closed keeps the final substep's travel
        const double tangentCentre = tangent_centre();
        const double deltaT = keep ? tangentCentre - m_taken_t : 0.0;
        const double deltaN = keep ? m_nc - m_taken : 0.0;
        m_taken_t = tangentCentre;
        m_taken = m_nc;
        const bool horizontal = runs_horizontally(m_frame.edge);
        const Vec2 inward = inward_normal(m_frame.edge);
        const Vec2 along = horizontal ? Vec2{.x = 1.0, .y = 0.0} : Vec2{.x = 0.0, .y = 1.0};
        return {
            .x = (along.x * deltaT) + (inward.x * deltaN),
            .y = (along.y * deltaT) + (inward.y * deltaN),
        };
    }

    double EdgeTransition::tangent_centre() const noexcept {
        return std::midpoint(m_frame.body_t0, m_frame.body_t1) * (1.0 - m_spread_t.value);
    }

    double EdgeTransition::e_normal() const noexcept {
        return m_radius + ((m_half_n - m_radius) * m_spread_n.value);
    }

    double EdgeTransition::near_side() const noexcept {
        return m_nc - e_normal();
    }
    double EdgeTransition::far_side() const noexcept {
        return m_nc + e_normal();
    }

    bool EdgeTransition::advance(double elapsed_seconds) noexcept {
        if (!active()) {
            return false;
        }
        if (!std::isfinite(elapsed_seconds) || elapsed_seconds < 0.0 ||
            elapsed_seconds > STALL_SECONDS) {
            abort();
            return false;
        }
        if (m_requested_ms > 0.0) {
            m_elapsed_ms += elapsed_seconds * 1000.0;
            const int target =
                m_elapsed_ms >= m_requested_ms
                    ? m_total_steps
                    : std::min(m_total_steps - 1,
                          static_cast<int>((m_elapsed_ms / m_requested_ms) * m_total_steps +
                                           ACCUMULATOR_TOLERANCE));
            // Finishing an opening resets the counters along with the rest of the transition.
            while (active() && m_elapsed_steps < target) {
                ++m_elapsed_steps;
                step_and_refresh();
            }
            return active();
        }
        m_accumulator += elapsed_seconds;
        while (active() && m_accumulator >= LIQUID_SUBSTEP_SECONDS - ACCUMULATOR_TOLERANCE) {
            m_accumulator -= LIQUID_SUBSTEP_SECONDS;
            step_and_refresh();
        }
        return active();
    }

    void EdgeTransition::step_and_refresh() noexcept {
        step();
        refresh_profile();  // a snap starts from the profile one substep earlier
    }

    bool EdgeTransition::quiet() const noexcept {
        const bool hopQuiet = std::abs(m_hop.value - m_hover) < QUIET_PIXELS &&
                              std::abs(m_hop.velocity) < QUIET_PIXELS_PER_SECOND;
        const bool growQuiet = std::abs(m_spread_t.value - 1.0) < QUIET_SPREAD &&
                               std::abs(m_spread_t.velocity) < QUIET_SPREAD_PER_SECOND &&
                               std::abs(m_spread_n.value - 1.0) < QUIET_SPREAD &&
                               std::abs(m_spread_n.velocity) < QUIET_SPREAD_PER_SECOND;
        const bool liquidQuiet = m_recoiling && std::abs(m_recoil.value) < QUIET_PIXELS &&
                                 std::abs(m_recoil.velocity) < QUIET_PIXELS_PER_SECOND;
        return m_growing && hopQuiet && growQuiet && liquidQuiet;
    }

    void EdgeTransition::step() noexcept {
        if (m_phase == Phase::Opening) {
            const double before = m_hop.velocity;
            spring(m_hop, m_hover, m_hop_omega, m_hop_zeta);
            if (m_growing) {
                spring(m_spread_t, 1.0, m_grow_omega, m_grow_zeta);
                spring(m_spread_n, 1.0, m_grow_omega * GROW_NORMAL_RATIO, m_grow_zeta);
            }
            // The centre carries the normal spread's overshoot: it sits at the hop until the grow
            // starts.
            m_nc = m_hop.value + ((m_frame.edge_distance - m_hover) * m_spread_n.value);
            if (m_recoiling) {
                advance_recoil();
            } else if (near_side() >= 0.0) {
                const bool apex = before > 0.0 && m_hop.velocity <= 0.0;
                const bool resting = std::abs(m_hop.value - m_hover) < REST_HOP_PIXELS &&
                                     std::abs(m_hop.velocity) < REST_HOP_PIXELS_PER_SECOND;
                if (near_side() >= m_pinch || apex || resting) {
                    // m_profile still holds the attached profile from before this substep.
                    start_recoil(std::get<0>(m_profile.lobes));
                    m_growing = true;
                }
            }
            if (quiet()) {
                reset();
            }
            return;
        }

        if (!m_drained) {
            m_time += LIQUID_SUBSTEP_SECONDS;
            const double progress = std::min(m_time / m_duration, 1.0);
            // Shrink: the pill folds back into a circle, normal first, then tangential.
            m_spread_n.value = m_s_n0 * (1.0 - ease_in_out_cubic(progress / SHRINK_END));
            m_spread_t.value =
                m_s_t0 *
                (1.0 - ease_in_out_cubic((progress - SHRINK_TANGENT_START) / SHRINK_TANGENT_SPAN));
            // One continuous trajectory: shrinking must not stop the centre at a hover point.
            // Momentum advances the dive without introducing a second launch.
            const double square = progress * progress;
            const double cubic = square * progress;
            const double dive =
                m_close_momentum < 0.5
                    ? lerp(cubic, square, m_close_momentum * 2.0)
                    : lerp(square, (2.0 * square) - cubic, (m_close_momentum - 0.5) * 2.0);
            m_nc = lerp(m_nc0, -m_radius - DIVE_MARGIN, dive);
            if (m_recoiling) {
                advance_recoil();  // residual recoil from an interrupted opening keeps falling
            }
            if (m_time < m_duration - ACCUMULATOR_TOLERANCE) {
                return;
            }
            m_drained = true;
            m_splashing = m_close_splash;  // the splash starts with the next substep
        } else {
            if (m_recoiling) {
                advance_recoil();
            }
            if (m_splashing) {
                m_splash_time += LIQUID_SUBSTEP_SECONDS;
                m_splashing = m_splash_time < m_splash_duration - ACCUMULATOR_TOLERANCE;
            }
        }
        if (!m_splashing && recoil_settled()) {
            m_phase = Phase::Closed;
        }
    }

    EdgeTransition::Lobe EdgeTransition::live_lobe() const noexcept {
        const double nearSide = near_side();
        if (nearSide < 0.0) {
            // Crossing: fillets hug the bead where it passes through the edge. They ramp in as the
            // bead's far side breaks the surface.
            return {
                .height = m_tuck * smoothstep(0.0, 2.0 * m_tuck, far_side()),
                .plateau = m_radius,
                .skirt = m_cross_skirt,
            };
        }
        if (nearSide <= m_pinch) {
            // Attached: the tip stays tucked under the near side while the contact patch necks
            // down.
            const double pinchBlend = smoothstep(0.0, m_pinch, nearSide);
            return {
                .height = nearSide + m_tuck,
                .plateau = m_radius * (1.0 - pinchBlend),
                .skirt = lerp(m_cross_skirt, m_neck_skirt, pinchBlend),
            };
        }
        return {};
    }

    EdgeTransition::Lobe EdgeTransition::recoil_lobe() const noexcept {
        const double recoilTime = m_recoil_time;
        return {
            .height = std::max(0.0, m_recoil.value),
            .plateau = m_snap.plateau * std::exp(-recoilTime / RECOIL_PLATEAU_SECONDS),
            .skirt =
                m_snap.skirt * (1.0 + (RECOIL_SKIRT_GROWTH *
                                          (1.0 - std::exp(-recoilTime / RECOIL_SKIRT_SECONDS)))),
        };
    }

    EdgeTransition::Lobe EdgeTransition::splash_lobe() const noexcept {
        const double progress = m_splash_time / m_splash_duration;
        return {
            .height = SPLASH_PER_RADIUS * m_radius * splash_impulse(progress),
            .plateau = 0.0,
            .skirt = SPLASH_SKIRT * m_radius,
        };
    }

    void EdgeTransition::refresh_profile() noexcept {
        m_profile = {};
        if (!active()) {
            return;
        }
        // Open liquid (attached neck or crossing fillets) until the snap; the recoil after a snap
        // (or an interrupted open's residual during a close); the splash once a close has drained.
        if (m_phase == Phase::Opening && !m_recoiling) {
            m_profile.add(live_lobe());
        }
        if (m_recoiling) {
            m_profile.add(recoil_lobe());
        }
        if (m_phase == Phase::Closing && m_drained && m_splashing) {
            m_profile.add(splash_lobe());
        }
    }

    void EdgeTransition::start_recoil(const Lobe &snap) noexcept {
        m_snap = snap;
        m_recoil = {.value = snap.height, .velocity = 0.0};
        m_recoil_time = 0.0;
        m_recoiling = true;
    }

    bool EdgeTransition::recoil_settled() const noexcept {
        return !m_recoiling || (std::abs(m_recoil.value) < QUIET_PIXELS &&
                                   std::abs(m_recoil.velocity) < QUIET_PIXELS_PER_SECOND);
    }

    void EdgeTransition::advance_recoil() noexcept {
        m_recoil_time += LIQUID_SUBSTEP_SECONDS;
        spring(m_recoil, 0.0, m_recoil_omega, m_recoil_zeta);
    }

    double EdgeTransition::meniscus(double tangent) const noexcept {
        const double centre = std::midpoint(m_frame.body_t0, m_frame.body_t1);
        double peak_height = 0.0;
        for (const Lobe &lobe : m_profile.lobes) {
            if (!(lobe.height > 0.0)) {
                continue;
            }
            const double skirtDistance = std::abs(tangent - centre) - lobe.plateau;
            if (skirtDistance <= 0.0) {
                peak_height = std::max(peak_height, lobe.height);
                continue;
            }
            const double skirtFraction = skirtDistance / lobe.skirt;
            if (skirtFraction >= 1.0) {
                continue;
            }
            const double skirtWeight = 1.0 - (skirtFraction * skirtFraction);
            peak_height = std::max(peak_height,
                lobe.height * skirtWeight * skirtWeight);  // tangent to the edge at the skirt's
                                                           // foot, like the bar's concave flanks
        }
        return peak_height;
    }

    double EdgeTransition::meniscus_low() const noexcept {
        const double centre = std::midpoint(m_frame.body_t0, m_frame.body_t1);
        double low = centre;
        bool any = false;
        for (const Lobe &lobe : m_profile.lobes) {
            if (!(lobe.height > 0.0)) {
                continue;
            }
            const double lowEdge = centre - lobe.plateau - lobe.skirt;
            low = any ? std::min(low, lowEdge) : lowEdge;
            any = true;
        }
        return low;
    }

    double EdgeTransition::meniscus_high() const noexcept {
        const double centre = std::midpoint(m_frame.body_t0, m_frame.body_t1);
        double high = centre;
        bool any = false;
        for (const Lobe &lobe : m_profile.lobes) {
            if (!(lobe.height > 0.0)) {
                continue;
            }
            const double highEdge = centre + lobe.plateau + lobe.skirt;
            high = any ? std::max(high, highEdge) : highEdge;
            any = true;
        }
        return high;
    }

    double EdgeTransition::meniscus_peak() const noexcept {
        return m_profile.peak();
    }

}  // namespace hyprimate

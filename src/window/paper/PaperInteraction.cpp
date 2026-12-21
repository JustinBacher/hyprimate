#include <algorithm>
#include <cassert>
#include <cmath>

#include "PaperInteraction.hpp"
#include "window/paper/PaperMath.hpp"

namespace hyprimate {
    namespace {
        constexpr double PI = 3.14159265358979323846;
        double unit(double value) {
            return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0;
        }
        double bounded(double value, double limit = 12.0) {
            return std::isfinite(value) ? std::clamp(value, -limit, limit) : 0;
        }
        double square(double value) {
            return value * value;
        }
        double sat(double x, double scale) {
            if (x <= 0.0) return 0.0;
            return x / (scale + x);
        }
        double tanh_pos(double x) {
            if (x <= 0.0) return 0.0;
            if (x >= 20.0) return 1.0;
            const double e = paper::math::exp(-2.0 * x);
            return (1.0 - e) / (1.0 + e);
        }
        double displacement(double value) {
            // Suppress final native-coordinate rounding, not slow sustained
            // movement: 30 px/s at 240 Hz is outside this dead band.
            return value * smoothstep(0.02, 0.10, std::abs(value));
        }
        double common_motion(double first, double second, bool resizing) {
            if (!resizing) return (first + second) * 0.5;
            if (first * second <= 0) return 0;
            return std::abs(first) < std::abs(second) ? first : second;
        }
        double constrain(PaperPoint &first,
            PaperPoint &second,
            double length,
            bool first_fixed,
            bool second_fixed) {
            if (first_fixed && second_fixed) return 0;
            const Vec3 delta{second.position.x - first.position.x,
                second.position.y - first.position.y,
                second.position.z - first.position.z};
            const double actual = std::sqrt(square(delta.x) + square(delta.y) + square(delta.z));
            if (actual <= 1e-12) return 0;
            const double error = std::abs(actual / length - 1);
            if (error < 0.0001) return error;
            const double correction = (1 - length / actual) / (first_fixed || second_fixed ? 1 : 2);
            if (!first_fixed) {
                first.position.x += delta.x * correction;
                first.position.y += delta.y * correction;
                first.position.z += delta.z * correction;
                first.position.z = std::max(0.0, first.position.z);
            }
            if (!second_fixed) {
                second.position.x -= delta.x * correction;
                second.position.y -= delta.y * correction;
                second.position.z -= delta.z * correction;
                second.position.z = std::max(0.0, second.position.z);
            }
            return error;
        }
        template <std::size_t Count>
        void integrate(const std::array<double, Count> &angles,
            std::array<Vec2, Count + 1> &curve,
            double span) {
            constexpr std::size_t centre = Count / 2;
            const double segment = span / Count;
            curve[centre] = {};
            for (std::size_t index = centre; index < Count; ++index)
                curve[index + 1] = {curve[index].x + segment * paper::math::cos(angles[index]),
                    curve[index].y + segment * paper::math::sin(angles[index])};
            for (std::size_t index = centre; index > 0; --index)
                curve[index - 1] = {curve[index].x - segment * paper::math::cos(angles[index - 1]),
                    curve[index].y - segment * paper::math::sin(angles[index - 1])};
        }
        template <std::size_t Count>
        void resize_angles(std::array<double, Count> &angles,
            double grow_left,
            double grow_right,
            double shrink_left,
            double shrink_right,
            double density,
            double segment,
            double thickness) {
            constexpr unsigned half = Count / 2;
            const unsigned cycles = 1 + static_cast<unsigned>(std::round(2 * density));
            const unsigned pleat_cells = cycles * 4;
            for (unsigned side = 0; side < 2; ++side) {
                const double grow = side == 0 ? grow_left : grow_right;
                const double shrink = side == 0 ? shrink_left : shrink_right;
                const double curl = 1.15 * grow / (0.25 + grow);
                const double peak = 2.8 * shrink / (0.12 + shrink);
                // Returning layers stop above the occluded material, not on it.
                const double descent = paper::math::asin(std::max(0.0,
                    paper::math::sin(peak) -
                        std::min(paper::math::sin(peak) * 0.15, thickness / (2 * segment))));
                for (unsigned outward = 0; outward < half; ++outward) {
                    const unsigned index = side == 0 ? half - 1 - outward : half + outward;
                    const unsigned distance = half - 1 - outward;
                    double angle = 0;
                    if (distance < 6)
                        angle += curl * square((6.0 - distance - 0.5) / 6) / (1 + 100 * shrink);
                    if (distance < pleat_cells) {
                        const unsigned phase = (pleat_cells - 1 - distance) % 4;
                        angle += phase < 2 ? peak : -descent;
                    }
                    angles[index] = (side == 0 ? -1 : 1) * std::clamp(angle, -2.8, 2.8);
                }
            }
        }
        // Exact inextensible 1D cylindrical bend integral along a leading curl strip
        // (6-point Gauss-Legendre quadrature). Returns (inward_pull <= 0, lift_z >= 0).
        Vec2 bend_integral(double s, double length, double max_angle, double power) {
            if (s <= 1e-7 || length <= 1e-7 || max_angle <= 1e-6) return {0.0, 0.0};
            const double u = std::clamp(s / length, 0.0, 1.0);
            const double ang = 2.55 * tanh_pos(max_angle / 2.55);
            static constexpr std::array<double, 6> NODES{0.03376524289842399,
                0.16939530676686774,
                0.38069040695840155,
                0.61930959304159845,
                0.83060469323313226,
                0.96623475710157601};
            static constexpr std::array<double, 6> WEIGHTS{0.08566224618958517,
                0.18038078652406930,
                0.23395696728634552,
                0.23395696728634552,
                0.18038078652406930,
                0.08566224618958517};
            double dx = 0.0, dz = 0.0;
            for (std::size_t i = 0; i < 6; ++i) {
                const double t = u * NODES[i];
                const double phi = ang * paper::math::pow(t, power);
                dx += WEIGHTS[i] * (paper::math::cos(phi) - 1.0);
                dz += WEIGHTS[i] * paper::math::sin(phi);
            }
            return {dx * s, dz * s};
        }
    }  // namespace

    void PaperInteraction::Response::advance(double target, double rate, double seconds) {
        // Exact two cascaded first-order responses. A released load approaches
        // zero without the overshoot of a spring or frame-dependent Euler steps.
        const double decay = paper::math::exp(-rate * seconds);
        value = target + (value - target + (drive - target) * rate * seconds) * decay;
        drive = target + (drive - target) * decay;
        if (target == 0 && std::max(std::abs(drive), std::abs(value)) < 1e-6) drive = value = 0;
    }

    PaperInteraction::Snapshot PaperInteraction::snapshot() const {
        Snapshot state;
        const auto copy = [](const auto &source, auto &destination) {
            for (std::size_t i = 0; i < source.size(); ++i)
                destination[i] = {source[i].drive, source[i].value};
        };
        copy(m_grow, state.grow);
        copy(m_shrink, state.shrink);
        state.velocity = m_velocity;
        state.acceleration = m_acceleration;
        state.theta = m_theta;
        state.omega = m_omega;
        state.curl_world = m_curl_world;
        state.curl_world_vel = m_curl_world_vel;
        state.brake_kick = m_brake_kick;
        state.brake_kick_vel = m_brake_kick_vel;
        state.hold_blend = m_hold_blend;
        state.pivot = m_pivot;
        state.grab_local = m_grab_local;
        state.phase = m_phase;
        state.initialized = m_initialized;
        state.has_grab = m_has_grab;
        state.was_held = m_was_held;
        return state;
    }

    bool PaperInteraction::valid_snapshot(const Snapshot &state) {
        const auto ok = [](double v, double limit) {
            return std::isfinite(v) && std::abs(v) <= limit;
        };
        const auto valid_responses = [&](const auto &values) {
            for (const auto &value : values)
                if (!ok(value.drive, 6.0) || !ok(value.value, 6.0)) return false;
            return true;
        };
        return state.version == 1 && valid_responses(state.grow) && valid_responses(state.shrink) &&
               ok(state.velocity.x, 20.0) && ok(state.velocity.y, 20.0) &&
               ok(state.acceleration.x, 80.0) && ok(state.acceleration.y, 80.0) &&
               ok(state.theta, 1.0) && ok(state.omega, 40.0) && ok(state.curl_world.x, 12.0) &&
               ok(state.curl_world.y, 12.0) && ok(state.curl_world_vel.x, 120.0) &&
               ok(state.curl_world_vel.y, 120.0) && std::isfinite(state.brake_kick) &&
               state.brake_kick >= 0.0 && state.brake_kick <= 12.0 &&
               ok(state.brake_kick_vel, 120.0) && std::isfinite(state.hold_blend) &&
               state.hold_blend >= 0.0 && state.hold_blend <= 1.0 && ok(state.pivot.x, 16.0) &&
               ok(state.pivot.y, 16.0) && ok(state.grab_local.x, 16.0) &&
               ok(state.grab_local.y, 16.0) && std::isfinite(state.phase) && state.phase >= 0.0 &&
               state.phase < 2 * PI;
    }

    bool PaperInteraction::restore(const Snapshot &state) {
        if (!valid_snapshot(state)) return false;
        const auto copy = [](const auto &source, auto &destination) {
            for (std::size_t i = 0; i < source.size(); ++i) {
                destination[i].drive = source[i].drive;
                destination[i].value = source[i].value;
            }
        };
        copy(state.grow, m_grow);
        copy(state.shrink, m_shrink);
        m_velocity = state.velocity;
        m_acceleration = state.acceleration;
        m_theta = state.theta;
        m_omega = state.omega;
        m_curl_world = state.curl_world;
        m_curl_world_vel = state.curl_world_vel;
        m_brake_kick = state.brake_kick;
        m_brake_kick_vel = state.brake_kick_vel;
        m_hold_blend = state.hold_blend;
        m_pivot = state.pivot;
        m_grab_local = state.grab_local;
        m_phase = state.phase;
        m_initialized = state.initialized;
        m_has_grab = state.has_grab;
        m_was_held = state.was_held;
        return true;
    }

    void PaperInteraction::mesh(PaperSurface &surface) {
        surface.interaction_mesh = true;
        surface.points.resize(COUNT);
        surface.faces.resize(CELLS * CELLS * 2);
        for (unsigned y = 0; y < SIDE; ++y)
            for (unsigned x = 0; x < SIDE; ++x)
                surface.points[y * SIDE + x].uv = {
                    static_cast<double>(x) / CELLS, static_cast<double>(y) / CELLS};
        for (unsigned y = 0; y < CELLS; ++y)
            for (unsigned x = 0; x < CELLS; ++x) {
                const auto a = y * SIDE + x, b = a + 1, c = a + SIDE, d = c + 1;
                const auto face = (y * CELLS + x) * 2;
                surface.faces[face] = {{a, b, d}, {}};
                surface.faces[face + 1] = {{a, d, c}, {}};
            }
    }

    bool PaperInteraction::advance(
        PaperSurface &surface, const PaperInteractionParams &params, const animation::Step &step) {
        const auto &motion = step.motion;
        Box current = is_usable(step.body) ? step.body : step.capture;
        if (motion) {
            if (is_usable(motion->body))
                current = motion->body;
            else if (is_usable(motion->capture))
                current = motion->capture;
        }
        if (!is_usable(current)) return false;
        if (!m_initialized || surface.points.size() != COUNT ||
            surface.faces.size() != CELLS * CELLS * 2) {
            mesh(surface);
            m_initialized = true;
        }
        const Box capture = is_usable(step.capture) ? step.capture : current;
        surface.size = {capture.w, capture.h};
        const double length = std::sqrt(capture.w) * std::sqrt(capture.h);
        const Vec2 material{capture.w / length, capture.h / length};

        double measured =
            motion && std::isfinite(motion->sample_seconds) && motion->sample_seconds > 0
                ? motion->sample_seconds
                : step.elapsed;
        if (!std::isfinite(measured) || measured < 0) measured = 0;
        double seconds = std::isfinite(step.elapsed) && step.elapsed > 0 ? step.elapsed : measured;
        // An idle desktop may have a long first sample. Keep its conservative
        // measured velocity; bound only the integration interval. A true active
        // stall releases loads and dissipates continuously, never hard-resets.
        seconds = std::clamp(seconds, 0.0, 0.05);

        Vec2 raw_vel{};
        std::array<double, 4> outward{};
        if (motion && !step.stalled && measured > 0) {
            const Box previous =
                is_usable(motion->from_body) ? motion->from_body : motion->from_capture;
            if (is_usable(previous)) {
                const double scale = std::sqrt(current.w) * std::sqrt(current.h);
                const double left = displacement(current.x - previous.x) / (scale * measured);
                const double right = displacement(current.x + current.w - previous.x - previous.w) /
                                     (scale * measured);
                const double top = displacement(current.y - previous.y) / (scale * measured);
                const double bottom =
                    displacement(current.y + current.h - previous.y - previous.h) /
                    (scale * measured);
                const double common_x = common_motion(left, right, current.w != previous.w);
                const double common_y = common_motion(top, bottom, current.h != previous.h);
                raw_vel = {bounded(common_x, 12.0), bounded(common_y, 12.0)};
                outward = {bounded(common_x - left, 6.0),
                    bounded(right - common_x, 6.0),
                    bounded(common_y - top, 6.0),
                    bounded(bottom - common_y, 6.0)};
            }
        }

        // Resize response (preserved unchanged)
        const double resize_rate =
            (12 + 24 * unit(params.settle_damping)) / (0.7 + 0.9 * unit(params.inertia));
        double resize_activity = 0;
        const auto respond = [&](Response &response, double target, double rate) {
            response.advance(target, rate, seconds);
            resize_activity =
                std::max({resize_activity, std::abs(response.drive), std::abs(response.value)});
        };
        for (unsigned edge = 0; edge < 4; ++edge) {
            respond(m_grow[edge], std::max(0.0, outward[edge]), resize_rate);
            respond(m_shrink[edge], std::max(0.0, -outward[edge]), resize_rate);
        }

        // Latch local grab position on mouse-drag start (pointer stays in event-entry
        // coordinates across the drag while body translates across the desktop).
        const bool held = step.held && !step.stalled;
        if (held && step.pointer && std::isfinite(step.pointer->x) &&
            std::isfinite(step.pointer->y)) {
            if (!m_was_held || !m_has_grab) {
                const Box ref =
                    motion && is_usable(motion->from_body) ? motion->from_body : current;
                const double gu = std::clamp((step.pointer->x - ref.x) / ref.w, 0.0, 1.0);
                const double gv = std::clamp((step.pointer->y - ref.y) / ref.h, 0.0, 1.0);
                m_grab_local = {(gu - 0.5) * material.x, (gv - 0.5) * material.y};
                m_has_grab = true;
            }
        }
        m_was_held = held;

        const double weight = unit(params.move.weight);
        const double friction = unit(params.move.friction);
        const double flex = paper::math::pow(1.0 - 0.90 * weight, 1.15);
        const double fric = friction <= 0.0 ? 0.0 : paper::math::pow(friction, 0.85);

        const bool raw_moving = paper::math::hypot(raw_vel.x, raw_vel.y) > 0.0;
        const auto current_move_activity = [&]() {
            return std::max({std::abs(m_velocity.x),
                std::abs(m_velocity.y),
                std::abs(m_acceleration.x) * 0.05,
                std::abs(m_acceleration.y) * 0.05,
                std::abs(m_theta),
                std::abs(m_omega) * 0.1,
                std::abs(m_curl_world.x),
                std::abs(m_curl_world.y),
                std::abs(m_curl_world_vel.x) * 0.05,
                std::abs(m_curl_world_vel.y) * 0.05,
                std::abs(m_brake_kick),
                std::abs(m_brake_kick_vel) * 0.05});
        };

        // Advance table-slide movement physics only when moving or settling residual movement.
        if (seconds > 0.0 && (raw_moving || current_move_activity() > 0.0)) {
            const std::uint64_t seed = step.event_seed != 0 ? step.event_seed : 1ULL;
            const double seed_sign = ((seed & 1ULL) == 0ULL) ? 1.0 : -1.0;
            const double seed_mag =
                0.78 + 0.44 * static_cast<double>((seed >> 1) & 0xFFULL) / 255.0;

            constexpr int SUBSTEPS = 4;
            const double h_dt = seconds / SUBSTEPS;

            for (int sub = 0; sub < SUBSTEPS; ++sub) {
                const double v_alpha = 1.0 - paper::math::exp(-34.0 * h_dt);
                const Vec2 prev_v = m_velocity;
                m_velocity.x += (raw_vel.x - m_velocity.x) * v_alpha;
                m_velocity.y += (raw_vel.y - m_velocity.y) * v_alpha;

                const Vec2 inst_accel{bounded((m_velocity.x - prev_v.x) / h_dt, 40.0),
                    bounded((m_velocity.y - prev_v.y) / h_dt, 40.0)};
                const double a_alpha = 1.0 - paper::math::exp(-22.0 * h_dt);
                m_acceleration.x += (inst_accel.x - m_acceleration.x) * a_alpha;
                m_acceleration.y += (inst_accel.y - m_acceleration.y) * a_alpha;

                const double speed = paper::math::hypot(m_velocity.x, m_velocity.y);
                const double accel_mag = paper::math::hypot(m_acceleration.x, m_acceleration.y);

                const double hold_target = (held && m_has_grab) ? 1.0 : 0.0;
                const double hold_rate = held ? 26.0 : 11.0;
                m_hold_blend +=
                    (hold_target - m_hold_blend) * (1.0 - paper::math::exp(-hold_rate * h_dt));

                if (m_has_grab) {
                    const double pv_rate = held ? 28.0 : 2.5;
                    const Vec2 pv_target = held ? m_grab_local : Vec2{0.0, 0.0};
                    const double pv_alpha = 1.0 - paper::math::exp(-pv_rate * h_dt);
                    m_pivot.x += (pv_target.x - m_pivot.x) * pv_alpha;
                    m_pivot.y += (pv_target.y - m_pivot.y) * pv_alpha;
                } else {
                    m_pivot = {0.0, 0.0};
                }

                // 1. In-plane yaw rotation driven by table friction, grab offset, and turns
                const double c_th = paper::math::cos(m_theta);
                const double s_th = paper::math::sin(m_theta);
                double torque = 0.0;
                if (fric > 0.0) {
                    if (held && m_has_grab) {
                        const double rx = c_th * m_grab_local.x - s_th * m_grab_local.y;
                        const double ry = s_th * m_grab_local.x + c_th * m_grab_local.y;
                        const double cross_v = rx * m_velocity.y - ry * m_velocity.x;
                        torque += 17.5 * fric * (cross_v / (1.0 + 0.22 * speed));
                        const double cross_a = rx * m_acceleration.y - ry * m_acceleration.x;
                        torque +=
                            1.65 * (0.25 + 0.75 * fric) * (cross_a / (1.0 + 0.09 * accel_mag));
                    } else if (speed > 1e-4 || accel_mag > 1e-3) {
                        const double v_eff = speed / (1.0 + 0.35 * speed);
                        const double dir_bias =
                            (m_velocity.x * 0.85 - m_velocity.y * 0.52) / std::max(0.35, speed);
                        torque += 2.8 * fric * seed_sign * seed_mag * dir_bias * v_eff;
                        const double decel_bias =
                            (m_acceleration.x * 0.65 - m_acceleration.y * 0.45) /
                            (1.0 + 0.15 * accel_mag);
                        torque += 0.55 * fric * seed_sign * decel_bias;
                    }
                    const double turn_cross =
                        m_velocity.x * m_acceleration.y - m_velocity.y * m_acceleration.x;
                    torque +=
                        2.4 * fric * std::clamp(turn_cross / (0.65 + speed * speed), -4.5, 4.5);
                }

                const double moving_factor = std::clamp(speed / 1.4, 0.0, 1.0);
                const double k_restore = held ? (20.0 - 11.5 * moving_factor * (0.4 + 0.6 * fric))
                                              : (28.0 - 6.0 * moving_factor);
                const double c_damp = 6.2 + 5.0 * fric + (held ? 0.0 : 2.8);
                const double max_rad = (28.0 + 12.0 * fric) * PI / 180.0;
                const double norm_th = m_theta / max_rad;
                const double wall = k_restore * m_theta * (1.0 + 1.4 * norm_th * norm_th);

                const double alpha_ang = torque - wall - c_damp * m_omega;
                m_omega = bounded(m_omega + alpha_ang * h_dt, 35.0);
                m_theta = std::clamp(m_theta + m_omega * h_dt, -0.68, 0.68);

                // 2. Single world-space leading-edge curl momentum vector
                Vec2 target_curl{0.0, 0.0};
                if (speed > 1e-4) {
                    const double mag = flex * 3.15 * sat(speed, 0.65);
                    target_curl = {(m_velocity.x / speed) * mag, (m_velocity.y / speed) * mag};
                }

                double brake_target = 0.0;
                const double curl_mag_now = paper::math::hypot(m_curl_world.x, m_curl_world.y);
                if (speed > 0.12 && curl_mag_now > 0.02) {
                    const double decel = -(m_acceleration.x * (m_velocity.x / speed) +
                                           m_acceleration.y * (m_velocity.y / speed));
                    if (decel > 0.0) {
                        brake_target = flex * 1.15 * sat(decel, 4.0) * sat(speed, 0.5);
                    }
                }

                const double wn = 15.5 - 4.8 * flex;
                constexpr double ZETA = 1.04;
                const double ax_c = wn * wn * (target_curl.x - m_curl_world.x) -
                                    2.0 * ZETA * wn * m_curl_world_vel.x;
                const double ay_c = wn * wn * (target_curl.y - m_curl_world.y) -
                                    2.0 * ZETA * wn * m_curl_world_vel.y;
                m_curl_world_vel.x = bounded(m_curl_world_vel.x + ax_c * h_dt, 100.0);
                m_curl_world_vel.y = bounded(m_curl_world_vel.y + ay_c * h_dt, 100.0);
                m_curl_world.x = bounded(m_curl_world.x + m_curl_world_vel.x * h_dt, 10.0);
                m_curl_world.y = bounded(m_curl_world.y + m_curl_world_vel.y * h_dt, 10.0);

                const double wn_b = 14.0 - 3.5 * flex;
                const double zeta_b = 0.88 - 0.18 * flex;
                const double ab = wn_b * wn_b * (brake_target - m_brake_kick) -
                                  2.0 * zeta_b * wn_b * m_brake_kick_vel;
                m_brake_kick_vel = bounded(m_brake_kick_vel + ab * h_dt, 100.0);
                m_brake_kick = std::clamp(m_brake_kick + m_brake_kick_vel * h_dt, 0.0, 10.0);
                if (m_brake_kick <= 0.0 && m_brake_kick_vel < 0.0) m_brake_kick_vel = 0.0;

                if (speed > 0.15) {
                    m_phase = std::fmod(m_phase + h_dt * (9.5 + 3.5 * speed), 2.0 * PI);
                    if (m_phase < 0.0) m_phase += 2.0 * PI;
                }
            }
        }

        double move_activity = current_move_activity();
        if (!raw_moving && move_activity < 5e-4) {
            m_velocity = {};
            m_acceleration = {};
            m_theta = 0.0;
            m_omega = 0.0;
            m_curl_world = {};
            m_curl_world_vel = {};
            m_brake_kick = 0.0;
            m_brake_kick_vel = 0.0;
            if (!held) {
                m_hold_blend = 0.0;
                m_pivot = {};
                m_grab_local = {};
                m_has_grab = false;
            }
            move_activity = 0.0;
        }

        deform(surface, params, material);
        return std::max(resize_activity, move_activity) > 0.0;
    }

    void PaperInteraction::deform(
        PaperSurface &surface, const PaperInteractionParams &params, Vec2 material) {
        std::array<double, CELLS> horizontal{}, vertical{};
        std::array<double, 4> grow{}, shrink{};
        const double flexibility = 1 - 0.6 * unit(params.stiffness);
        double resizing = 0;
        for (unsigned edge = 0; edge < 4; ++edge) {
            grow[edge] = m_grow[edge].value * unit(params.resize.curl_intensity) * flexibility;
            shrink[edge] = m_shrink[edge].value * unit(params.resize.fold_intensity) * flexibility;
            resizing = std::max({resizing, grow[edge], shrink[edge]});
        }
        const double dx = material.x / CELLS, dy = material.y / CELLS;
        const double density = unit(params.resize.crease_density);
        resize_angles(
            horizontal, grow[0], grow[1], shrink[0], shrink[1], density, dx, surface.thickness);
        resize_angles(
            vertical, grow[2], grow[3], shrink[2], shrink[3], density, dy, surface.thickness);

        const auto peak_angle = [](const auto &angles) {
            double peak = 0;
            for (const double angle : angles) peak = std::max(peak, std::abs(angle));
            return peak;
        };
        const double ax = peak_angle(horizontal), ay = peak_angle(vertical);
        const double budget = 0.012 * (dx / dy + dy / dx);
        if (ax * ay > budget) {
            const double ratio = budget / (ax * ay);
            const double preference = smoothstep(-0.22, 0.02, (ax - ay) / (ax + ay));
            const double y_scale = paper::math::pow(ratio, preference);
            for (double &angle : horizontal) angle *= ratio / y_scale;
            for (double &angle : vertical) angle *= y_scale;
        }
        std::array<Vec2, SIDE> resize_x{}, resize_y{};
        integrate(horizontal, resize_x, material.x);
        integrate(vertical, resize_y, material.y);

        // Rotate world curl vector into paper-local frame so yaw shifts the leading edge.
        const double c_th = paper::math::cos(m_theta);
        const double s_th = paper::math::sin(m_theta);
        const Vec2 c_loc{c_th * m_curl_world.x + s_th * m_curl_world.y,
            -s_th * m_curl_world.x + c_th * m_curl_world.y};
        const double base_mag = paper::math::hypot(c_loc.x, c_loc.y);
        const double flex = paper::math::pow(1.0 - 0.90 * unit(params.move.weight), 1.15);

        Vec2 lead_dir{1.0, 0.0};
        double total_curl = 0.0;
        if (base_mag > 1e-5) {
            lead_dir = {c_loc.x / base_mag, c_loc.y / base_mag};
            const double flutter_amp = std::max(0.0, flex - 0.55) * 0.16;
            const double flutter = 1.0 + flutter_amp * paper::math::sin(m_phase);
            total_curl = (base_mag + m_brake_kick) * flutter;
        }
        const bool has_curl = total_curl > 1e-5;
        const bool has_rot = std::abs(m_theta) > 1e-7;

        const double p_max =
            std::abs(lead_dir.x) * (material.x * 0.5) + std::abs(lead_dir.y) * (material.y * 0.5);
        const double perp_max = std::max(1e-4,
            std::abs(lead_dir.y) * (material.x * 0.5) + std::abs(lead_dir.x) * (material.y * 0.5));
        const double diag_factor = 2.0 * std::abs(lead_dir.x * lead_dir.y);
        const double base_depth = (0.28 + 0.18 * diag_factor) * (0.72 + 0.55 * flex);
        const double curl_depth = std::min(p_max * 1.15, base_depth * (2.0 * p_max));

        const double finger_sigma2 = 2.0 * 0.22 * 0.22;
        const auto press_mask = [&](double px, double py) -> double {
            if (m_hold_blend <= 1e-4) return 1.0;
            const double fx = px - m_grab_local.x;
            const double fy = py - m_grab_local.y;
            const double g = paper::math::exp(-(fx * fx + fy * fy) / finger_sigma2);
            return 1.0 - m_hold_blend * 0.97 * g;
        };

        std::array<bool, COUNT> fixed{};
        bool needs_projection = false;
        for (unsigned row = 0; row < SIDE; ++row) {
            for (unsigned column = 0; column < SIDE; ++column) {
                const unsigned index = row * SIDE + column;
                auto &point = surface.points[index];
                double x = resize_x[column].x;
                double y = resize_y[row].x;
                double z = resize_x[column].y + resize_y[row].y;

                const double x0 = (point.uv.x - 0.5) * material.x;
                const double y0 = (point.uv.y - 0.5) * material.y;

                if (has_curl && curl_depth > 1e-5) {
                    const double proj = x0 * lead_dir.x + y0 * lead_dir.y;
                    const double u_in = p_max - proj;
                    if (u_in < curl_depth) {
                        const double s = curl_depth - u_in;
                        const double perp = (-x0 * lead_dir.y + y0 * lead_dir.x) / perp_max;
                        const double corner_boost =
                            1.0 + (1.0 - diag_factor) * 0.24 * std::min(1.0, perp * perp);
                        const double front_x = x0 + u_in * lead_dir.x;
                        const double front_y = y0 + u_in * lead_dir.y;
                        const double pm =
                            std::min(press_mask(x0, y0), press_mask(front_x, front_y));
                        const double ang = total_curl * corner_boost * pm;
                        const Vec2 b = bend_integral(s, curl_depth, ang, 1.14);
                        x += b.x * lead_dir.x;
                        y += b.x * lead_dir.y;
                        z += b.y;
                        needs_projection = true;
                    }
                }

                z = std::max(0.0, z);
                point.position = {x, y, z};
                fixed[index] =
                    std::abs(z) < 1e-12 && std::abs(x - x0) < 1e-12 && std::abs(y - y0) < 1e-12;
            }
        }

        // Preserve inextensibility whenever non-uniform curl (finger press, corner boost,
        // or combined resize + move) bends neighboring strips differently.
        if (needs_projection) {
            const double diagonal = paper::math::hypot(dx, dy);
            for (unsigned iteration = 0; iteration < 256; ++iteration) {
                double error = 0;
                for (unsigned index = 0; index < COUNT; ++index) {
                    const unsigned current = iteration % 2 == 0 ? index : COUNT - 1 - index;
                    const unsigned column = current % SIDE, row = current / SIDE;
                    const auto project = [&](unsigned other, double length) {
                        error = std::max(error,
                            constrain(surface.points[current],
                                surface.points[other],
                                length,
                                fixed[current],
                                fixed[other]));
                    };
                    if (column < CELLS) project(current + 1, dx);
                    if (row < CELLS) project(current + SIDE, dy);
                    if (column < CELLS && row < CELLS) project(current + SIDE + 1, diagonal);
                }
                if (error < 0.005) break;
            }
        }

        // Rigid in-plane yaw rotation about pivot (cursor when held); exact isometry.
        double highest = 0;
        for (auto &point : surface.points) {
            point.position.z = std::max(0.0, point.position.z);
            if (has_rot) {
                const double rx = point.position.x - m_pivot.x;
                const double ry = point.position.y - m_pivot.y;
                point.position.x = m_pivot.x + c_th * rx - s_th * ry;
                point.position.y = m_pivot.y + s_th * rx + c_th * ry;
            }
            point.contact = point.position.z < surface.thickness * 0.25;
            highest = std::max(highest, point.position.z);
        }

        surface.shadow_strength = unit((has_curl ? 14.0 : 12.0) * highest);
        const float crease = static_cast<float>(std::min(0.9, resizing));
        for (auto &face : surface.faces) face.crease = {crease, crease, crease};
    }

    Vec3 PaperInteraction::sample(const PaperSurface &surface, Vec2 uv) {
        assert(surface.interaction_mesh && surface.points.size() == COUNT);
        assert(std::isfinite(uv.x) && std::isfinite(uv.y));
        const double horizontal = std::clamp(uv.x, 0.0, 1.0) * CELLS;
        const double vertical = std::clamp(uv.y, 0.0, 1.0) * CELLS;
        const auto column = std::min(static_cast<unsigned>(horizontal), CELLS - 1);
        const auto row = std::min(static_cast<unsigned>(vertical), CELLS - 1);
        const double fraction_x = horizontal - column, fraction_y = vertical - row;
        const unsigned index = row * SIDE + column;
        const auto &first = surface.points[index].position;
        const auto &diagonal = surface.points[index + SIDE + 1].position;
        const auto &other = surface.points[index + (fraction_y <= fraction_x ? 1 : SIDE)].position;
        const double first_weight = 1 - std::max(fraction_x, fraction_y);
        const double diagonal_weight = std::min(fraction_x, fraction_y);
        const double other_weight = std::abs(fraction_x - fraction_y);
        return {first.x * first_weight + diagonal.x * diagonal_weight + other.x * other_weight,
            first.y * first_weight + diagonal.y * diagonal_weight + other.y * other_weight,
            first.z * first_weight + diagonal.z * diagonal_weight + other.z * other_weight};
    }
}  // namespace hyprimate

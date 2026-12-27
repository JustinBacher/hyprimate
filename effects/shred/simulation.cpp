#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "hyprimate_window_v1.h"
#include "parameter_indices.hpp"

namespace {
    constexpr std::size_t MAX_STRIPS = 64;
    constexpr double PI = std::numbers::pi;
    constexpr double FIXED_STEP = 1.0 / 120.0;
    constexpr double MAX_FRAME_DT = 0.05;
    constexpr double MAX_WIN_SPEED = 3200.0;

    enum class Mode : std::uint8_t { Idle, Open, Close, Move };

    struct Quat {
        float x = 0.0F;
        float y = 0.0F;
        float z = 0.0F;
        float w = 1.0F;
    };

    struct alignas(16) StripGpu {
        float box[4]{};  // x0, y0, x1, y1 (window local px)
        float place[4]{};  // cx, cy, z, alpha
        float quat[4]{};  // qx, qy, qz, qw
        float bend[4]{};  // longCurl, crossCurl, flutterAmp, flutterPhase
        float cut[4]{};  // cutFront, peelPx, seamStrength, shading
        float meta[4]{};  // edgeLeftWeight, edgeRightWeight, viewW, viewH
    };
    static_assert(sizeof(StripGpu) == 96, "StripGpu stride mismatch");

    struct StripTrait {
        double u0 = 0.0;
        double u1 = 1.0;
        double delay = 0.0;  // 0..1
        double wave_delay = 0.0;  // 0..1
        double drift = 0.0;  // -1..1
        double fall_mult = 1.0;  // 0.78..1.28 (also drag/buoyancy variance)
        double pitch_amp = 0.0;  // rad
        double yaw_amp = 0.0;  // rad
        double roll_amp = 0.0;  // rad
        double long_curl = 0.0;  // -1..1
        double flutter_freq = 1.0;  // 0.65..1.5
        double phase = 0.0;  // 0..2pi
        double z_layer = 0.0;  // -1..1
        double alt = 1.0;  // -1 or +1
    };

    struct StripPhys {
        double dx = 0.0, dy = 0.0, dz = 0.0;
        double vx = 0.0, vy = 0.0, vz = 0.0;
        double pitch = 0.0, yaw = 0.0, roll = 0.0;
        double wp = 0.0, wy = 0.0, wr = 0.0;
        double curl = 0.0, vcurl = 0.0;
        double phase = 0.0;
    };

    struct StripPose {
        double dx = 0.0, dy = 0.0, dz = 0.0;
        double pitch = 0.0, yaw = 0.0, roll = 0.0;
        double long_curl = 0.0, cross_curl = 0.0;
        double flutter_amp = 0.0, flutter_phase = 0.0;
        double cut_front = 1.0, peel_px = 0.0, seam = 0.0, alpha = 1.0;
    };

    struct StripCarry {
        double dx = 0.0, dy = 0.0, dz = 0.0;
        double pitch = 0.0, yaw = 0.0, roll = 0.0;
        double curl = 0.0;
    };

    struct Config {
        std::int32_t strips = 24;
        double spread = 0.6;
        double curl = 0.65;
        double shading = 0.7;
        double gravity = 1.0;
    };

    struct State {
        Config cfg{};
        Mode mode = Mode::Idle;
        std::array<StripTrait, MAX_STRIPS> traits{};
        std::array<StripPhys, MAX_STRIPS> phys{};
        std::array<StripCarry, MAX_STRIPS> close_carry{};
        std::array<StripGpu, MAX_STRIPS> gpu{};
        std::int32_t trait_count = 0;
        bool has_traits = false;
        bool has_close_carry = false;
        std::uint64_t event_seed = 0;
        double width = 1.0;
        double height = 1.0;
        double screen_x = 0.0;
        double screen_y = 0.0;
        double screen_w = 1920.0;
        double screen_h = 1080.0;
        double capture_x = 0.0;
        double capture_y = 0.0;
        double duration = 0.85;
        double elapsed = 0.0;
        // Move/drag physics state
        double win_vx = 0.0;
        double win_vy = 0.0;
        double pending_dx = 0.0;
        double pending_dy = 0.0;
        double pending_sample_s = 0.0;
        double accum = 0.0;
        double float_env = 0.0;
        double seam_env = 0.0;
        double idle_s = 0.0;
        double grab_u = 0.5;
        bool has_grab = false;
        bool move_held = false;
        bool movement_enabled = true;
        bool begun = false;
        bool complete = false;
    };

    State g_state;

    double clamp01(double v) {
        return std::clamp(v, 0.0, 1.0);
    }

    double smoothstep(double e0, double e1, double x) {
        const double t = clamp01((x - e0) / std::max(e1 - e0, 1e-6));
        return t * t * (3.0 - (2.0 * t));
    }

    double soft_clamp(double v, double limit) {
        return std::clamp(v, -limit, limit);
    }

    std::uint64_t splitmix64(std::uint64_t &state) {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }

    double rand_unit(std::uint64_t &state) {
        return double(splitmix64(state) >> 11) * (1.0 / 9007199254740992.0);
    }

    double rand_signed(std::uint64_t &state) {
        return (2.0 * rand_unit(state)) - 1.0;
    }

    Quat quat_from_euler(double pitch, double yaw, double roll) {
        const double cp = std::cos(pitch * 0.5);
        const double sp = std::sin(pitch * 0.5);
        const double cy = std::cos(yaw * 0.5);
        const double sy = std::sin(yaw * 0.5);
        const double cr = std::cos(roll * 0.5);
        const double sr = std::sin(roll * 0.5);
        // Intrinsic Z * Y * X composition
        const double w = (cr * cp * cy) + (sr * sp * sy);
        const double x = (cr * sp * cy) - (sr * cp * sy);
        const double y = (cr * cp * sy) + (sr * sp * cy);
        const double z = (sr * cp * cy) - (cr * sp * sy);
        return {float(x), float(y), float(z), float(w)};
    }

    bool read_float(std::uint32_t index, double &out) {
        HyprimateParameterV1 p{};
        if (hyprimate_parameter(index, &p) != 0 || p.type != HyprimateFloat) return false;
        const double v = std::bit_cast<float>(p.words[0]);
        if (!std::isfinite(v)) return false;
        out = v;
        return true;
    }

    bool read_int(std::uint32_t index, std::int32_t &out) {
        HyprimateParameterV1 p{};
        if (hyprimate_parameter(index, &p) != 0 || p.type != HyprimateInt) return false;
        out = std::bit_cast<std::int32_t>(p.words[0]);
        return true;
    }

    int write_int(std::uint32_t index, std::uint32_t value) {
        const HyprimateParameterV1 p{HyprimateInt, 0, {value, 0, 0, 0}};
        return hyprimate_set_parameter(index, &p);
    }

    bool read_config(Config &cfg) {
        std::int32_t strips = 24;
        if (!read_int(PARAM_STRIPS, strips) || !read_float(PARAM_SPREAD, cfg.spread) ||
            !read_float(PARAM_CURL, cfg.curl) || !read_float(PARAM_SHADING, cfg.shading) ||
            !read_float(PARAM_GRAVITY, cfg.gravity)) {
            return false;
        }
        cfg.strips = std::clamp(strips, 8, static_cast<std::int32_t>(MAX_STRIPS));
        cfg.spread = std::clamp(cfg.spread, 0.0, 1.0);
        cfg.curl = std::clamp(cfg.curl, 0.0, 1.0);
        cfg.shading = std::clamp(cfg.shading, 0.0, 1.0);
        cfg.gravity = std::clamp(cfg.gravity, 0.2, 2.5);
        return true;
    }

    void build_traits(std::uint64_t seed, std::int32_t count) {
        std::uint64_t rng = seed ^ 0x517cc1b727220a95ULL;
        std::array<double, MAX_STRIPS> weights{};
        double total = 0.0;
        for (std::int32_t i = 0; i < count; ++i) {
            weights[i] = 1.0 + (0.12 * rand_signed(rng));
            total += weights[i];
        }
        double cursor = 0.0;
        for (std::int32_t i = 0; i < count; ++i) {
            auto &tr = g_state.traits[i];
            tr.u0 = cursor;
            cursor = (i == count - 1) ? 1.0 : cursor + (weights[i] / total);
            tr.u1 = cursor;
            const double uMid = 0.5 * (tr.u0 + tr.u1);
            const double distCenter = std::abs(uMid - 0.5) * 2.0;  // 0 center, 1 edge
            tr.alt = (i % 2 == 0) ? -1.0 : 1.0;
            tr.delay = std::clamp((0.45 * distCenter) + (0.55 * rand_unit(rng)), 0.0, 1.0);
            tr.wave_delay =
                std::clamp((0.50 * (1.0 - distCenter)) + (0.50 * rand_unit(rng)), 0.0, 1.0);
            tr.drift = rand_signed(rng);
            tr.fall_mult = 0.78 + (0.50 * rand_unit(rng));
            tr.pitch_amp = rand_signed(rng) * (0.45 + (0.55 * rand_unit(rng)));
            const double yawSign = (rand_unit(rng) < 0.5) ? -1.0 : 1.0;
            tr.yaw_amp = yawSign * (0.55 + (1.15 * rand_unit(rng)));
            tr.roll_amp = rand_signed(rng) * (0.28 + (0.45 * rand_unit(rng)));
            const double curlSign = (rand_unit(rng) < 0.5) ? -1.0 : 1.0;
            tr.long_curl = curlSign * (0.55 + (0.45 * rand_unit(rng)));
            tr.flutter_freq = 0.65 + (0.85 * rand_unit(rng));
            tr.phase = rand_unit(rng) * 2.0 * PI;
            tr.z_layer = rand_signed(rng);
        }
        g_state.trait_count = count;
        g_state.has_traits = true;
    }

    void capture_geometry(const HyprimateWindowObservationV1 &o) {
        const double *cap = (g_state.mode == Mode::Open) ? o.rest_capture : o.capture;
        const double w = (std::isfinite(cap[2]) && cap[2] > 1.0) ? cap[2] : o.capture[2];
        const double h = (std::isfinite(cap[3]) && cap[3] > 1.0) ? cap[3] : o.capture[3];
        g_state.capture_x = std::isfinite(cap[0]) ? cap[0] : o.capture[0];
        g_state.capture_y = std::isfinite(cap[1]) ? cap[1] : o.capture[1];
        g_state.width = std::max(w, 1.0);
        g_state.height = std::max(h, 1.0);
        if (std::isfinite(o.screen[2]) && o.screen[2] > 1.0 && std::isfinite(o.screen[3]) &&
            o.screen[3] > 1.0) {
            g_state.screen_x = o.screen[0];
            g_state.screen_y = o.screen[1];
            g_state.screen_w = o.screen[2];
            g_state.screen_h = o.screen[3];
        } else {
            g_state.screen_x = g_state.capture_x - 320.0;
            g_state.screen_y = g_state.capture_y - 240.0;
            g_state.screen_w = g_state.width + 640.0;
            g_state.screen_h = g_state.height + 640.0;
        }
    }

    void reset_phys() {
        for (std::size_t i = 0; i < MAX_STRIPS; ++i) {
            auto &p = g_state.phys[i];
            p = StripPhys{};
            p.phase = g_state.traits[i].phase;
        }
        g_state.win_vx = 0.0;
        g_state.win_vy = 0.0;
        g_state.pending_dx = 0.0;
        g_state.pending_dy = 0.0;
        g_state.pending_sample_s = 0.0;
        g_state.accum = 0.0;
        g_state.float_env = 0.0;
        g_state.seam_env = 0.0;
        g_state.idle_s = 0.0;
        g_state.has_grab = false;
        g_state.move_held = false;
    }

    StripPose eval_open_strip(const StripTrait &tr, double lat, double t) {
        StripPose s{};
        const double W = g_state.width;
        const double H = g_state.height;
        const double spread = g_state.cfg.spread;
        const double curl = g_state.cfg.curl;
        const double gravity = g_state.cfg.gravity;

        const double tStart = 0.20 * tr.wave_delay;
        const double tEnd = std::min(0.95, tStart + 0.74);
        const double p = clamp01((t - tStart) / std::max(tEnd - tStart, 0.20));
        const double ease = 1.0 - std::pow(1.0 - p, 3.2);
        const double inv = 1.0 - ease;
        const double settle = std::sin(p * PI) * std::pow(inv, 1.4);
        const double curlScale = 0.25 + (0.75 * curl);

        s.dy = H * (0.48 + (0.42 * tr.fall_mult)) * (0.55 + (0.45 * gravity)) * inv;
        s.dx =
            ((lat * W * 0.75) + (tr.alt * 72.0) + (tr.drift * 78.0)) * spread * std::pow(inv, 1.15);
        s.dz = (tr.z_layer * 130.0 * inv) + (26.0 * settle * tr.alt);

        s.pitch = tr.pitch_amp * 1.10 * inv * curlScale;
        s.yaw = tr.yaw_amp * 1.65 * inv * curlScale;
        s.roll = ((tr.roll_amp * 0.65) + (tr.alt * 0.22 * spread)) * inv;

        s.long_curl = (24.0 + (44.0 * curl)) * tr.long_curl * inv;
        s.cross_curl = (4.0 + (10.0 * curl)) * tr.alt * inv;
        s.flutter_amp = (5.0 + (22.0 * curl)) * inv;
        s.flutter_phase = tr.phase + (t * (5.0 + (2.5 * tr.flutter_freq)));
        s.cut_front = 1.0;
        s.seam = 1.0 - smoothstep(0.76, 0.96, t);
        s.alpha = smoothstep(0.0, 0.14, p);
        return s;
    }

    double strip_looseness(double uMid) {
        const double dist =
            g_state.has_grab ? std::abs(uMid - g_state.grab_u) : (std::abs(uMid - 0.5) * 1.4);
        return 0.48 + (0.72 * clamp01(dist * 1.35));
    }

    void step_move_substep(double stepDx, double stepDy, double dt) {
        const std::int32_t count = g_state.cfg.strips;
        const double W = g_state.width;
        const double H = g_state.height;
        const double spreadS = 0.20 + (0.80 * g_state.cfg.spread);
        const double curlS = 0.15 + (0.85 * g_state.cfg.curl);
        const double gravS = 0.55 + (0.45 * g_state.cfg.gravity);
        const double sqrtGrav = std::sqrt(gravS);

        const double tvx = soft_clamp(stepDx / dt, MAX_WIN_SPEED);
        const double tvy = soft_clamp(stepDy / dt, MAX_WIN_SPEED);
        const double vBlend = 1.0 - std::exp(-dt / 0.065);
        g_state.win_vx += (tvx - g_state.win_vx) * vBlend;
        g_state.win_vy += (tvy - g_state.win_vy) * vBlend;
        if (std::hypot(g_state.win_vx, g_state.win_vy) < 0.5 && std::hypot(tvx, tvy) < 0.5) {
            g_state.win_vx = 0.0;
            g_state.win_vy = 0.0;
        }

        const double speed = std::hypot(g_state.win_vx, g_state.win_vy);
        const double speedN = clamp01(speed / 1400.0);
        const bool moving = (speed > 12.0) || (std::hypot(stepDx, stepDy) > 0.2);
        const bool held = g_state.move_held && g_state.movement_enabled;
        const bool active = held || moving;

        double floatTarget = 0.0;
        double seamTarget = 0.0;
        if (g_state.movement_enabled) {
            const double moveEnv = smoothstep(10.0, 260.0, speed);
            floatTarget = std::max(moveEnv, held ? 0.62 : 0.0);
            seamTarget = std::max(floatTarget, held ? 0.60 : 0.0);
        }

        const double floatTau = (floatTarget > g_state.float_env) ? 0.08 : 0.19;
        const double seamTau = (seamTarget > g_state.seam_env) ? 0.06 : 0.17;
        g_state.float_env += (floatTarget - g_state.float_env) * (1.0 - std::exp(-dt / floatTau));
        g_state.seam_env += (seamTarget - g_state.seam_env) * (1.0 - std::exp(-dt / seamTau));
        if (floatTarget == 0.0 && g_state.float_env < 0.002) g_state.float_env = 0.0;
        if (seamTarget == 0.0 && g_state.seam_env < 0.002) g_state.seam_env = 0.0;

        const double maxOffX = std::min((W * 0.65) + 160.0, 420.0);
        const double maxOffY = std::min((H * 0.65) + 160.0, 420.0);
        const double maxOffZ = 160.0;

        double maxPos = 0.0;
        double maxVel = 0.0;
        double maxAng = 0.0;
        double maxCurl = 0.0;

        for (std::int32_t i = 0; i < count; ++i) {
            const auto &tr = g_state.traits[i];
            auto &p = g_state.phys[i];
            const double uMid = 0.5 * (tr.u0 + tr.u1);
            const double lat = uMid - 0.5;
            const double loose = strip_looseness(uMid);
            const double massVar = 0.65 + (0.55 * (tr.fall_mult - 0.78));  // ~0.65..0.93

            // Direct trailing lag so strips immediately peel behind fast drags in local coords.
            if (g_state.movement_enabled && (stepDx != 0.0 || stepDy != 0.0)) {
                const double lagGain = (0.06 + (0.10 * loose)) * massVar * spreadS;
                p.dx = soft_clamp(p.dx - (stepDx * lagGain), maxOffX);
                p.dy = soft_clamp(p.dy - (stepDy * lagGain), maxOffY);
            }

            // Advance per-strip floating phase faster when airspeed increases.
            p.phase += dt * (3.2 + (2.8 * tr.flutter_freq) + (6.5 * speedN));

            // Floating equilibrium: lifted hover, lateral fan, depth layers, and slipstream lag.
            const double env = g_state.float_env;
            const double bobY = std::sin(p.phase * 0.95) * (12.0 + (20.0 * curlS)) * env * loose;
            const double swayX = std::cos(p.phase * 0.72) * (6.0 + (10.0 * spreadS)) * env * loose;
            const double hoverY =
                (-6.0 - (18.0 * (tr.fall_mult - 0.78))) * env * loose * (0.65 + (0.35 * spreadS));
            const double fanX = ((lat * W * 0.14) + (tr.alt * 14.0) + (tr.drift * 18.0)) * spreadS *
                                env * (0.65 + (0.35 * loose));
            const double verticalFan =
                lat * std::min(std::abs(g_state.win_vy) * 0.08, 90.0) * spreadS;
            const double dragLagX = -(g_state.win_vx * 0.085) * loose * massVar * spreadS;
            const double dragLagY = -(g_state.win_vy * 0.085) * loose * massVar * spreadS;

            const double tx = soft_clamp(fanX + verticalFan + swayX + dragLagX, maxOffX);
            const double ty = soft_clamp(hoverY + bobY + dragLagY, maxOffY);
            const double tz =
                soft_clamp(((tr.z_layer * 52.0) + (tr.alt * 20.0 * std::sin(p.phase * 0.80))) *
                               spreadS * env * (0.70 + (0.30 * loose)),
                    maxOffZ);

            const double omega = active ? (7.2 - (1.8 * clamp01(loose - 0.45))) * sqrtGrav
                                        : (10.5 - (1.2 * clamp01(loose - 0.45))) * sqrtGrav;
            const double zeta = active ? 0.58 : 0.78;
            const double k = omega * omega;
            const double c = 2.0 * zeta * omega;

            // Semi-implicit Euler spring-damper for floating translation.
            p.vx += ((k * (tx - p.dx)) - (c * p.vx)) * dt;
            p.vy += ((k * (ty - p.dy)) - (c * p.vy)) * dt;
            p.vz += ((k * (tz - p.dz)) - (c * p.vz)) * dt;
            p.dx = soft_clamp(p.dx + (p.vx * dt), maxOffX);
            p.dy = soft_clamp(p.dy + (p.vy * dt), maxOffY);
            p.dz = soft_clamp(p.dz + (p.vz * dt), maxOffZ);

            // 3D tilt responding to airspeed and floating buoyancy.
            const double tPitch = soft_clamp(
                (((-g_state.win_vy / 1500.0) * 0.68) + (std::sin(p.phase * 1.1) * 0.16 * env) +
                    (tr.pitch_amp * 0.22 * env)) *
                    curlS * loose,
                0.95);
            const double tYaw =
                soft_clamp((((g_state.win_vx / 1400.0) * 0.45) + (tr.yaw_amp * 0.36 * env) +
                               (std::cos(p.phase * 0.85) * 0.18 * env)) *
                               curlS * loose,
                    1.05);
            const double tRoll = soft_clamp((((-g_state.win_vx / 1600.0) * 0.38) +
                                                (((lat * 0.22) + (tr.roll_amp * 0.25)) * env) +
                                                (tr.alt * 0.08 * spreadS * env)) *
                                                (0.4 + (0.6 * curlS)) * loose,
                0.95);

            const double angOmega = (active ? 8.2 : 11.2) * sqrtGrav;
            const double angK = angOmega * angOmega;
            const double angC = 2.0 * (active ? 0.56 : 0.78) * angOmega;

            p.wp += ((angK * (tPitch - p.pitch)) - (angC * p.wp)) * dt;
            p.wy += ((angK * (tYaw - p.yaw)) - (angC * p.wy)) * dt;
            p.wr += ((angK * (tRoll - p.roll)) - (angC * p.wr)) * dt;
            p.pitch = soft_clamp(p.pitch + (p.wp * dt), 1.25);
            p.yaw = soft_clamp(p.yaw + (p.wy * dt), 1.35);
            p.roll = soft_clamp(p.roll + (p.wr * dt), 1.25);

            // Longitudinal curl spring.
            const double tCurl = (12.0 + (34.0 * curlS)) * tr.long_curl * env *
                                 (0.55 + (0.45 * speedN) + (0.25 * std::sin(p.phase * 0.6)));
            const double curlOmega = (active ? 7.8 : 10.8) * sqrtGrav;
            const double curlK = curlOmega * curlOmega;
            const double curlC = 2.0 * (active ? 0.60 : 0.80) * curlOmega;
            p.vcurl += ((curlK * (tCurl - p.curl)) - (curlC * p.vcurl)) * dt;
            p.curl = soft_clamp(p.curl + (p.vcurl * dt), 95.0);

            maxPos = std::max(maxPos, std::hypot(p.dx, p.dy, p.dz * 0.5));
            maxVel = std::max(maxVel, std::hypot(p.vx, p.vy, p.vz * 0.5));
            maxAng = std::max({maxAng, std::abs(p.pitch), std::abs(p.yaw), std::abs(p.roll)});
            maxCurl = std::max(maxCurl, std::abs(p.curl));
        }

        if (!active) {
            g_state.idle_s += dt;
            const bool settled = g_state.idle_s > 0.12 && g_state.float_env < 0.015 &&
                                 g_state.seam_env < 0.015 && maxPos < 0.60 && maxVel < 4.5 &&
                                 maxAng < 0.012 && maxCurl < 0.45;
            if (settled || g_state.idle_s > 1.50) {
                g_state.complete = true;
                g_state.float_env = 0.0;
                g_state.seam_env = 0.0;
            }
        } else {
            g_state.idle_s = 0.0;
        }
    }
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    g_state = State{};
    return read_config(g_state.cfg) ? 0 : -1;
}

extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o) != 0) return -1;

    const bool entry = (o.flags & HyprimateWindowEventEntry) != 0;
    const bool movementEnabled = (o.flags & HyprimateWindowMovementEnabled) != 0;
    const bool workspaceMoving = (o.flags & HyprimateWindowWorkspaceMoving) != 0;
    const bool isMoveEvent = (o.event == HyprimateMove);
    const bool isOpenEvent = (o.event == HyprimateOpen);

    if (entry || !g_state.begun) {
        const Mode prevMode = g_state.mode;
        const bool prevComplete = g_state.complete;
        const std::int32_t prevCount = g_state.trait_count;
        const double prevOpenT =
            (g_state.duration > 0.01) ? clamp01(g_state.elapsed / g_state.duration) : 1.0;

        if (!read_config(g_state.cfg)) return -1;
        g_state.event_seed = o.event_seed ? o.event_seed : o.acquisition_seed;
        g_state.complete = false;
        g_state.has_close_carry = false;

        if (isMoveEvent) {
            g_state.mode = Mode::Move;
            capture_geometry(o);
            const bool keepOpenTraits = (prevMode == Mode::Open) && !prevComplete &&
                                        g_state.has_traits && (prevCount == g_state.cfg.strips);
            if (!keepOpenTraits) {
                build_traits(g_state.event_seed, g_state.cfg.strips);
                reset_phys();
            } else {
                reset_phys();
                for (std::int32_t i = 0; i < g_state.cfg.strips; ++i) {
                    const auto &tr = g_state.traits[i];
                    const double lat = 0.5 * (tr.u0 + tr.u1) - 0.5;
                    const StripPose s = eval_open_strip(tr, lat, prevOpenT);
                    auto &p = g_state.phys[i];
                    p.dx = s.dx;
                    p.dy = s.dy;
                    p.dz = s.dz;
                    p.pitch = s.pitch;
                    p.yaw = s.yaw;
                    p.roll = s.roll;
                    p.curl = s.long_curl;
                    p.phase = s.flutter_phase;
                }
                g_state.float_env = 1.0 - smoothstep(0.65, 1.0, prevOpenT);
                g_state.seam_env = 1.0 - smoothstep(0.76, 0.96, prevOpenT);
            }
        } else {
            const bool fromActiveMove = (prevMode == Mode::Move) && !prevComplete && !isOpenEvent &&
                                        g_state.has_traits && (prevCount == g_state.cfg.strips);
            g_state.mode = isOpenEvent ? Mode::Open : Mode::Close;
            g_state.elapsed = 0.0;
            g_state.duration =
                (std::isfinite(o.requested_duration_s) && o.requested_duration_s > 0.01)
                    ? o.requested_duration_s
                    : (isOpenEvent ? 0.75 : 0.90);
            capture_geometry(o);
            if (fromActiveMove) {
                for (std::int32_t i = 0; i < g_state.cfg.strips; ++i) {
                    const auto &p = g_state.phys[i];
                    g_state.close_carry[i] = {p.dx, p.dy, p.dz, p.pitch, p.yaw, p.roll, p.curl};
                }
                g_state.has_close_carry = true;
            } else {
                build_traits(g_state.event_seed, g_state.cfg.strips);
            }
            reset_phys();
        }
        g_state.begun = true;
    }

    if (g_state.mode == Mode::Move) {
        capture_geometry(o);
        g_state.movement_enabled = movementEnabled && !workspaceMoving;
        g_state.move_held = g_state.movement_enabled && ((o.flags & HyprimateWindowMoveHeld) != 0);
        if (g_state.move_held && (o.flags & HyprimateWindowPointerValid)) {
            double cur[2]{};
            if (hyprimate_window_local_cursor(&o, cur)) {
                g_state.grab_u = std::clamp(cur[0] / std::max(g_state.width, 1.0), -0.25, 1.25);
                g_state.has_grab = true;
            }
        }
        if (g_state.movement_enabled && (o.motion_flags & HyprimateWindowMotionSample) &&
            (o.motion_flags & HyprimateWindowTranslated)) {
            double mdx = o.motion_capture[0] - o.motion_from_capture[0];
            double mdy = o.motion_capture[1] - o.motion_from_capture[1];
            if (std::isfinite(mdx) && std::isfinite(mdy)) {
                const double dist = std::hypot(mdx, mdy);
                if (dist > 400.0) {
                    const double s = 400.0 / dist;
                    mdx *= s;
                    mdy *= s;
                }
                g_state.pending_dx += mdx;
                g_state.pending_dy += mdy;
                if (std::isfinite(o.sample_s) && o.sample_s > 0.0) {
                    g_state.pending_sample_s += std::min(o.sample_s, 0.1);
                }
            }
        }

        const double dtIn = (!entry && std::isfinite(o.delta_s) && o.delta_s > 0.0)
                                ? std::min(o.delta_s, MAX_FRAME_DT)
                                : 0.0;
        if (dtIn > 0.0) {
            g_state.accum += dtIn;
            while (g_state.accum + 1e-10 >= FIXED_STEP && !g_state.complete) {
                const double frac = std::min(FIXED_STEP / g_state.accum, 1.0);
                const double stepDx = g_state.pending_dx * frac;
                const double stepDy = g_state.pending_dy * frac;
                g_state.pending_dx -= stepDx;
                g_state.pending_dy -= stepDy;
                if (std::hypot(g_state.pending_dx, g_state.pending_dy) < 1e-6) {
                    g_state.pending_dx = 0.0;
                    g_state.pending_dy = 0.0;
                }
                g_state.accum = std::max(0.0, g_state.accum - FIXED_STEP);
                step_move_substep(stepDx, stepDy, FIXED_STEP);
            }
            g_state.pending_sample_s = 0.0;
        } else if (entry && g_state.movement_enabled) {
            // Seed motion immediately on entry frame so drags respond without a 1-frame dead zone.
            const double sampleDt = (g_state.pending_sample_s > 1e-4)
                                        ? std::clamp(g_state.pending_sample_s, FIXED_STEP, 0.05)
                                        : (1.0 / 60.0);
            if (std::hypot(g_state.pending_dx, g_state.pending_dy) > 0.0 || g_state.move_held) {
                const double stepDx = g_state.pending_dx;
                const double stepDy = g_state.pending_dy;
                g_state.pending_dx = 0.0;
                g_state.pending_dy = 0.0;
                g_state.pending_sample_s = 0.0;
                step_move_substep(stepDx, stepDy, sampleDt);
            }
        }
    } else if (!entry) {
        if (std::isfinite(o.delta_s) && o.delta_s > 0.0) {
            g_state.elapsed += std::min(o.delta_s, 0.1);
        }
        if (g_state.elapsed >= g_state.duration) {
            g_state.complete = true;
        }
    }

    HyprimateWindowStepResultV1 result{};
    result.status = g_state.complete ? HyprimateWindowComplete : HyprimateWindowDraw;
    if (result.status == HyprimateWindowDraw && entry && g_state.mode == Mode::Open) {
        result.action = HyprimateWindowDrive;
        std::copy(std::begin(o.goal_body), std::end(o.goal_body), result.body);
    }
    return hyprimate_window_step_result(&result);
}

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!g_state.begun || hyprimate_window_observation(&o) != 0) return -1;

    const std::int32_t count = g_state.cfg.strips;
    const double W = g_state.width;
    const double H = g_state.height;
    const double t = (g_state.mode == Mode::Move)
                         ? g_state.float_env
                         : clamp01(g_state.elapsed / std::max(g_state.duration, 0.01));
    const double spread = g_state.cfg.spread;
    const double curl = g_state.cfg.curl;
    const double shading = g_state.cfg.shading;
    const double gravity = g_state.cfg.gravity;
    const double bottomReach =
        std::max((g_state.screen_y + g_state.screen_h) - g_state.capture_y, H) + (H * 0.45);
    const double persp = std::max(std::max(W, H) * 1.45, 900.0);
    const double speedN = clamp01(std::hypot(g_state.win_vx, g_state.win_vy) / 1400.0);
    const double curlS = 0.15 + (0.85 * curl);

    double rawMinX = 0.0;
    double rawMinY = 0.0;
    double rawMaxX = W;
    double rawMaxY = H;

    for (std::int32_t i = 0; i < count; ++i) {
        const auto &tr = g_state.traits[i];
        const double x0 = tr.u0 * W;
        const double x1 = tr.u1 * W;
        const double sw = std::max(x1 - x0, 1.0);
        const double restCx = 0.5 * (x0 + x1);
        const double restCy = 0.5 * H;
        const double uMid = restCx / W;
        const double lat = uMid - 0.5;  // -0.5..+0.5

        StripPose s{};
        if (g_state.mode == Mode::Close) {
            // CLOSE: slice upward from bottom, peel apart & curl, then drop and tumble away.
            const double cutStart = 0.06 * tr.delay;
            const double cutEnd = cutStart + 0.30;
            s.cut_front = smoothstep(cutStart, cutEnd, t);
            const double fallStart = cutStart + 0.14;
            const double uFall = clamp01((t - fallStart) / std::max(1.0 - fallStart, 0.25));
            const double detach = smoothstep(0.0, 0.22, uFall);
            const double curlScale = 0.25 + (0.75 * curl);

            s.peel_px =
                tr.alt * (10.0 + (22.0 * spread)) * std::sin(s.cut_front * PI) * (1.0 - detach);
            s.dy = bottomReach * (0.20 * uFall + 0.80 * uFall * uFall) * (0.55 + 0.45 * gravity) *
                   tr.fall_mult;
            s.dx = ((lat * W * 0.52) + (tr.alt * 50.0) + (tr.drift * 65.0)) * spread *
                   std::pow(uFall, 1.15);
            s.dz = ((tr.z_layer * 95.0) + (tr.alt * 42.0 * std::sin(uFall * PI))) *
                   (0.35 + (0.65 * spread)) * smoothstep(0.0, 0.25, uFall);

            s.pitch =
                ((tr.pitch_amp * 1.45 * uFall) + (0.24 * std::sin((uFall * 7.5) + tr.phase))) *
                curlScale * detach;
            s.yaw = ((tr.yaw_amp * 1.95 * uFall) + (0.32 * std::cos((uFall * 6.0) + tr.phase))) *
                    curlScale * detach;
            s.roll = ((tr.roll_amp * 0.75 * uFall) + (tr.alt * 0.18 * spread * uFall)) * detach;

            const double bendEnv = std::max(s.cut_front * 0.55, uFall);
            s.long_curl = (26.0 + (48.0 * curl)) * tr.long_curl * bendEnv;
            s.cross_curl = (4.0 + (10.0 * curl)) * tr.alt * bendEnv;
            s.flutter_amp = (5.0 + (25.0 * curl)) * ((0.35 * s.cut_front) + (0.65 * uFall));
            s.flutter_phase = tr.phase + (t * (4.5 + (3.0 * tr.flutter_freq)));
            s.seam = 1.0;
            s.alpha = 1.0 - smoothstep(0.84, 1.0, uFall);

            if (g_state.has_close_carry) {
                const double carry = 1.0 - smoothstep(0.0, 0.28, t);
                const auto &c = g_state.close_carry[i];
                s.dx += c.dx * carry;
                s.dy += c.dy * carry;
                s.dz += c.dz * carry;
                s.pitch += c.pitch * carry;
                s.yaw += c.yaw * carry;
                s.roll += c.roll * carry;
                s.long_curl += c.curl * carry;
            }
        } else if (g_state.mode == Mode::Open) {
            // OPEN: scattered paper strips rise, gather, unwind, and fuse into a flat sheet.
            s = eval_open_strip(tr, lat, t);
        } else {
            // MOVE / DRAG: strips peel apart and float independently through the air stream.
            const auto &p = g_state.phys[i];
            const double loose = strip_looseness(uMid);
            s.dx = p.dx;
            s.dy = p.dy;
            s.dz = p.dz;
            s.pitch = p.pitch;
            s.yaw = p.yaw;
            s.roll = p.roll;
            s.long_curl = p.curl;
            s.cross_curl = p.curl * 0.20 * tr.alt;
            s.flutter_amp =
                (4.0 + (18.0 * curlS)) * g_state.float_env * (0.50 + (0.50 * speedN)) * loose;
            s.flutter_phase = p.phase;
            s.cut_front = 1.0;
            s.peel_px = 0.0;
            s.seam = g_state.seam_env;
            s.alpha = 1.0;
        }

        const double cx = restCx + s.dx;
        const double cy = restCy + s.dy;
        const Quat q = quat_from_euler(s.pitch, s.yaw, s.roll);

        auto &out = g_state.gpu[i];
        out.box[0] = float(x0);
        out.box[1] = float(0.0);
        out.box[2] = float(x1);
        out.box[3] = float(H);
        out.place[0] = float(cx);
        out.place[1] = float(cy);
        out.place[2] = float(s.dz);
        out.place[3] = float(s.alpha);
        out.quat[0] = q.x;
        out.quat[1] = q.y;
        out.quat[2] = q.z;
        out.quat[3] = q.w;
        out.bend[0] = float(s.long_curl);
        out.bend[1] = float(s.cross_curl);
        out.bend[2] = float(s.flutter_amp);
        out.bend[3] = float(s.flutter_phase);
        out.cut[0] = float(s.cut_front);
        out.cut[1] = float(s.peel_px);
        out.cut[2] = float(s.seam);
        out.cut[3] = float(shading);
        out.meta[0] = (i == 0) ? 0.0F : 1.0F;
        out.meta[1] = (i == count - 1) ? 0.0F : 1.0F;
        out.meta[2] = float(W);
        out.meta[3] = float(H);

        // Project conservative strip bounds (accounting for perspective and curl).
        const double wScale = 1.0 / std::max((persp - s.dz) / persp, 0.25);
        const double halfDiag = 0.55 * std::hypot(sw + std::abs(s.peel_px), H) +
                                std::abs(s.long_curl) + std::abs(s.flutter_amp) + 32.0;
        const double sx = (0.5 * W) + ((cx - (0.5 * W)) * wScale);
        const double sy = (0.5 * H) + ((cy - (0.5 * H)) * wScale);
        rawMinX = std::min(rawMinX, sx - (halfDiag * wScale));
        rawMaxX = std::max(rawMaxX, sx + (halfDiag * wScale));
        rawMinY = std::min(rawMinY, sy - (halfDiag * wScale));
        rawMaxY = std::max(rawMaxY, sy + (halfDiag * wScale));
    }

    // Back-to-front ordering keeps translucent AA cut edges clean on overlapping strips.
    std::sort(g_state.gpu.begin(),
        g_state.gpu.begin() + count,
        [](const StripGpu &a, const StripGpu &b) { return a.place[2] < b.place[2]; });

    const double padScr = (g_state.mode == Mode::Move) ? 240.0 : 180.0;
    const double scrRelX = g_state.screen_x - g_state.capture_x;
    const double scrRelY = g_state.screen_y - g_state.capture_y;
    const double minX = std::min(0.0, std::max(scrRelX - padScr, rawMinX));
    const double minY = std::min(0.0, std::max(scrRelY - padScr, rawMinY));
    const double maxX = std::max(W, std::min(scrRelX + g_state.screen_w + padScr, rawMaxX));
    const double maxY = std::max(H, std::min(scrRelY + g_state.screen_h + padScr, rawMaxY));

    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = minX;
    pose.bounds[1] = minY;
    pose.bounds[2] = std::max(maxX - minX, W);
    pose.bounds[3] = std::max(maxY - minY, H);
    pose.progress = float(t);

    const std::uint32_t bytes = static_cast<std::uint32_t>(count) * sizeof(StripGpu);
    return hyprimate_window_stage_output(0, g_state.gpu.data(), bytes) ||
           write_int(PASS_PROJECT_STRIP_COUNT, static_cast<std::uint32_t>(count)) ||
           hyprimate_window_pose_result(&pose);
}

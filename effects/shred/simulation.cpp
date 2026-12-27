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
        double fall_mult = 1.0;  // 0.78..1.28
        double pitch_amp = 0.0;  // rad
        double yaw_amp = 0.0;  // rad
        double roll_amp = 0.0;  // rad
        double long_curl = 0.0;  // -1..1
        double flutter_freq = 1.0;  // 0.6..1.5
        double phase = 0.0;  // 0..2pi
        double z_layer = 0.0;  // -1..1
        double alt = 1.0;  // -1 or +1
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
        std::array<StripTrait, MAX_STRIPS> traits{};
        std::array<StripGpu, MAX_STRIPS> gpu{};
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
        bool is_open = false;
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
            const double distCenter = std::abs(uMid - 0.5) * 2.0;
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
    }

    void capture_geometry(const HyprimateWindowObservationV1 &o) {
        const double *cap = g_state.is_open ? o.rest_capture : o.capture;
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
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    g_state = State{};
    return read_config(g_state.cfg) ? 0 : -1;
}

extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o) != 0) return -1;

    const bool entry = (o.flags & HyprimateWindowEventEntry) != 0;
    if (entry || !g_state.begun) {
        if (!read_config(g_state.cfg)) return -1;
        g_state.is_open = (o.event == HyprimateOpen);
        g_state.event_seed = o.event_seed ? o.event_seed : o.acquisition_seed;
        g_state.elapsed = 0.0;
        g_state.complete = false;
        g_state.duration = (std::isfinite(o.requested_duration_s) && o.requested_duration_s > 0.01)
                               ? o.requested_duration_s
                               : (g_state.is_open ? 0.75 : 0.90);
        capture_geometry(o);
        build_traits(g_state.event_seed, g_state.cfg.strips);
        g_state.begun = true;
    } else {
        if (std::isfinite(o.delta_s) && o.delta_s > 0.0) {
            g_state.elapsed += std::min(o.delta_s, 0.1);
        }
        if (g_state.elapsed >= g_state.duration) {
            g_state.complete = true;
        }
    }

    HyprimateWindowStepResultV1 result{};
    result.status = g_state.complete ? HyprimateWindowComplete : HyprimateWindowDraw;
    if (result.status == HyprimateWindowDraw && entry && g_state.is_open) {
        result.action = HyprimateWindowDrive;
        std::copy(std::begin(o.goal_body), std::end(o.goal_body), result.body);
    }
    return hyprimate_window_step_result(&result);
}

extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!g_state.begun || hyprimate_window_observation(&o) != 0) return -1;

    const std::int32_t count = g_state.cfg.strips;
    const double width = g_state.width;
    const double height = g_state.height;
    const double t = clamp01(g_state.elapsed / std::max(g_state.duration, 0.01));
    const double spread = g_state.cfg.spread;
    const double curl = g_state.cfg.curl;
    const double shading = g_state.cfg.shading;
    const double gravity = g_state.cfg.gravity;
    const double bottomReach =
        std::max((g_state.screen_y + g_state.screen_h) - g_state.capture_y, height) +
        (height * 0.45);
    const double persp = std::max(std::max(width, height) * 1.45, 900.0);

    double rawMinX = 0.0;
    double rawMinY = 0.0;
    double rawMaxX = width;
    double rawMaxY = height;

    for (std::int32_t i = 0; i < count; ++i) {
        const auto &tr = g_state.traits[i];
        const double x0 = tr.u0 * width;
        const double x1 = tr.u1 * width;
        const double sw = std::max(x1 - x0, 1.0);
        const double restCx = 0.5 * (x0 + x1);
        const double restCy = 0.5 * height;
        const double lat = (restCx / width) - 0.5;

        double dx = 0.0;
        double dy = 0.0;
        double dz = 0.0;
        double pitch = 0.0;
        double yaw = 0.0;
        double roll = 0.0;
        double longCurl = 0.0;
        double crossCurl = 0.0;
        double flutterAmp = 0.0;
        double flutterPhase = 0.0;
        double cutFront = 1.0;
        double peelPx = 0.0;
        double seam = 0.0;
        double alpha = 1.0;

        if (!g_state.is_open) {
            // CLOSE: slice upward from bottom, peel apart & curl, then drop and tumble away.
            const double cutStart = 0.06 * tr.delay;
            const double cutEnd = cutStart + 0.30;
            cutFront = smoothstep(cutStart, cutEnd, t);
            const double fallStart = cutStart + 0.14;
            const double uFall = clamp01((t - fallStart) / std::max(1.0 - fallStart, 0.25));
            const double detach = smoothstep(0.0, 0.22, uFall);
            const double curlScale = 0.25 + (0.75 * curl);

            peelPx = tr.alt * (10.0 + (22.0 * spread)) * std::sin(cutFront * PI) * (1.0 - detach);
            dy = bottomReach * ((0.20 * uFall) + (0.80 * uFall * uFall)) *
                 (0.55 + (0.45 * gravity)) * tr.fall_mult;
            dx = ((lat * width * 0.52) + (tr.alt * 50.0) + (tr.drift * 65.0)) * spread *
                 std::pow(uFall, 1.15);
            dz = ((tr.z_layer * 95.0) + (tr.alt * 42.0 * std::sin(uFall * PI))) *
                 (0.35 + (0.65 * spread)) * smoothstep(0.0, 0.25, uFall);

            pitch = ((tr.pitch_amp * 1.45 * uFall) + (0.24 * std::sin((uFall * 7.5) + tr.phase))) *
                    curlScale * detach;
            yaw = ((tr.yaw_amp * 1.95 * uFall) + (0.32 * std::cos((uFall * 6.0) + tr.phase))) *
                  curlScale * detach;
            roll = ((tr.roll_amp * 0.75 * uFall) + (tr.alt * 0.18 * spread * uFall)) * detach;

            const double bendEnv = std::max(cutFront * 0.55, uFall);
            longCurl = (26.0 + (48.0 * curl)) * tr.long_curl * bendEnv;
            crossCurl = (4.0 + (10.0 * curl)) * tr.alt * bendEnv;
            flutterAmp = (5.0 + (25.0 * curl)) * ((0.35 * cutFront) + (0.65 * uFall));
            flutterPhase = tr.phase + (t * (4.5 + (3.0 * tr.flutter_freq)));
            seam = 1.0;
            alpha = 1.0 - smoothstep(0.84, 1.0, uFall);
        } else {
            // OPEN: scattered paper strips rise, gather, unwind, and fuse into a flat sheet.
            const double tStart = 0.20 * tr.wave_delay;
            const double tEnd = std::min(0.95, tStart + 0.74);
            const double p = clamp01((t - tStart) / std::max(tEnd - tStart, 0.20));
            const double ease = 1.0 - std::pow(1.0 - p, 3.2);
            const double inv = 1.0 - ease;
            const double settle = std::sin(p * PI) * std::pow(inv, 1.4);
            const double curlScale = 0.25 + (0.75 * curl);

            dy = height * (0.48 + (0.42 * tr.fall_mult)) * (0.55 + (0.45 * gravity)) * inv;
            dx = ((lat * width * 0.75) + (tr.alt * 72.0) + (tr.drift * 78.0)) * spread *
                 std::pow(inv, 1.15);
            dz = (tr.z_layer * 130.0 * inv) + (26.0 * settle * tr.alt);

            pitch = tr.pitch_amp * 1.10 * inv * curlScale;
            yaw = tr.yaw_amp * 1.65 * inv * curlScale;
            roll = ((tr.roll_amp * 0.65) + (tr.alt * 0.22 * spread)) * inv;

            longCurl = (24.0 + (44.0 * curl)) * tr.long_curl * inv;
            crossCurl = (4.0 + (10.0 * curl)) * tr.alt * inv;
            flutterAmp = (5.0 + (22.0 * curl)) * inv;
            flutterPhase = tr.phase + (t * (5.0 + (2.5 * tr.flutter_freq)));
            cutFront = 1.0;
            seam = 1.0 - smoothstep(0.76, 0.96, t);
            alpha = smoothstep(0.0, 0.14, p);
        }

        const double cx = restCx + dx;
        const double cy = restCy + dy;
        const Quat q = quat_from_euler(pitch, yaw, roll);

        auto &out = g_state.gpu[i];
        out.box[0] = float(x0);
        out.box[1] = 0.0F;
        out.box[2] = float(x1);
        out.box[3] = float(height);
        out.place[0] = float(cx);
        out.place[1] = float(cy);
        out.place[2] = float(dz);
        out.place[3] = float(alpha);
        out.quat[0] = q.x;
        out.quat[1] = q.y;
        out.quat[2] = q.z;
        out.quat[3] = q.w;
        out.bend[0] = float(longCurl);
        out.bend[1] = float(crossCurl);
        out.bend[2] = float(flutterAmp);
        out.bend[3] = float(flutterPhase);
        out.cut[0] = float(cutFront);
        out.cut[1] = float(peelPx);
        out.cut[2] = float(seam);
        out.cut[3] = float(shading);
        out.meta[0] = (i == 0) ? 0.0F : 1.0F;
        out.meta[1] = (i == count - 1) ? 0.0F : 1.0F;
        out.meta[2] = float(width);
        out.meta[3] = float(height);

        const double wScale = 1.0 / std::max((persp - dz) / persp, 0.25);
        const double halfDiag = (0.55 * std::hypot(sw + std::abs(peelPx), height)) +
                                std::abs(longCurl) + std::abs(flutterAmp) + 32.0;
        const double sx = (0.5 * width) + ((cx - (0.5 * width)) * wScale);
        const double sy = (0.5 * height) + ((cy - (0.5 * height)) * wScale);
        rawMinX = std::min(rawMinX, sx - (halfDiag * wScale));
        rawMaxX = std::max(rawMaxX, sx + (halfDiag * wScale));
        rawMinY = std::min(rawMinY, sy - (halfDiag * wScale));
        rawMaxY = std::max(rawMaxY, sy + (halfDiag * wScale));
    }

    std::sort(g_state.gpu.begin(),
        g_state.gpu.begin() + count,
        [](const StripGpu &a, const StripGpu &b) { return a.place[2] < b.place[2]; });

    const double scrRelX = g_state.screen_x - g_state.capture_x;
    const double scrRelY = g_state.screen_y - g_state.capture_y;
    const double minX = std::min(0.0, std::max(scrRelX - 180.0, rawMinX));
    const double minY = std::min(0.0, std::max(scrRelY - 180.0, rawMinY));
    const double maxX = std::max(width, std::min(scrRelX + g_state.screen_w + 180.0, rawMaxX));
    const double maxY = std::max(height, std::min(scrRelY + g_state.screen_h + 180.0, rawMaxY));

    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0] = minX;
    pose.bounds[1] = minY;
    pose.bounds[2] = std::max(maxX - minX, width);
    pose.bounds[3] = std::max(maxY - minY, height);
    pose.progress = float(t);

    const std::uint32_t bytes = static_cast<std::uint32_t>(count) * sizeof(StripGpu);
    return hyprimate_window_stage_output(0, g_state.gpu.data(), bytes) ||
           write_int(PASS_PROJECT_STRIP_COUNT, static_cast<std::uint32_t>(count)) ||
           hyprimate_window_pose_result(&pose);
}

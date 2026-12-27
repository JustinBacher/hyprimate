// Offscreen package verification for bundled Smoke: manifest contract, stationary Close
// stability, CPU Smoke oracle lifecycle/bounds/timing parity, solver pass and allocation
// discipline, missed-Project Replay byte-identity, independent owner isolation, and reviewed
// golden PNG verification across Mesa llvmpipe GLES 3.0 and hardware GPUs.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "GlHarness.hpp"
#include "GoldenImage.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "window/shared/EdgeFrame.hpp"
#include "window/smoke/Smoke.hpp"

#ifndef HYPRIMATE_GOLDEN_DIR
#error "Smoke package tests require HYPRIMATE_GOLDEN_DIR"
#endif

namespace {
    namespace s = hyprimate::shader;
    using hyprimate::Box;
    using hyprimate::Smoke;
    using hyprimate::SmokeFrame;
    using hyprimate::SmokeParams;
    using hyprimate::SmokeRoute;
    using hyprimate::Vec2;

    constexpr unsigned CANVAS_W = 1024;
    constexpr unsigned CANVAS_H = 512;
    constexpr unsigned STAT_W = 512;
    constexpr unsigned STAT_H = 288;
    constexpr unsigned SRC_W = 160;
    constexpr unsigned SRC_H = 120;
    constexpr std::uint64_t ACQUISITION_SEED = 5;
    constexpr double FRAME_SECONDS = 1.0 / 60.0;
    constexpr double OPEN_SECONDS = 1.4;
    constexpr double CLOSE_SECONDS = 1.6;
    constexpr double BOUNDS_TOLERANCE = 1.0e-4;
    constexpr double TIME_TOLERANCE = 1.0e-4;

    using Pixel = std::array<unsigned char, 4>;
    using Image = std::vector<Pixel>;

    [[noreturn]] void fail(std::string message) {
        throw std::runtime_error(std::move(message));
    }

    void require(bool condition, std::string message) {
        if (!condition) fail(std::move(message));
    }

    void put_box(double (&destination)[4], const Box &box) {
        destination[0] = box.x;
        destination[1] = box.y;
        destination[2] = box.w;
        destination[3] = box.h;
    }

    Box read_box(const double (&source)[4]) {
        return {.x = source[0], .y = source[1], .w = source[2], .h = source[3]};
    }

    Box native_capture_bounds(const Box &model_bounds) {
        return {.x = model_bounds.x - 2,
            .y = model_bounds.y - 2,
            .w = model_bounds.w + 4,
            .h = model_bounds.h + 4};
    }

    Box absolute_box(const Box &source, const Box &local) {
        return {.x = source.x + local.x, .y = source.y + local.y, .w = local.w, .h = local.h};
    }

    bool close(double a, double b, double tolerance = BOUNDS_TOLERANCE) {
        return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tolerance;
    }

    void compare_box(const double (&wire)[4],
        const Box &expected_box,
        std::string_view what,
        std::uint64_t tick) {
        const std::array expected{expected_box.x, expected_box.y, expected_box.w, expected_box.h};
        for (std::size_t i = 0; i < expected.size(); ++i) {
            if (!close(wire[i], expected[i])) {
                fail("bounds mismatch at tick " + std::to_string(tick) + " (" + std::string(what) +
                     " lane " + std::to_string(i) + "): expected=" + std::to_string(expected[i]) +
                     " actual=" + std::to_string(wire[i]));
            }
        }
    }

    bool is_llvmpipe() {
        const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        return renderer != nullptr &&
               std::string_view(renderer).find("llvmpipe") != std::string_view::npos;
    }

    Image source_image(unsigned width, unsigned height) {
        Image pixels(static_cast<std::size_t>(width) * height);
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                pixels[static_cast<std::size_t>(y) * width + x] = {
                    static_cast<unsigned char>(30 + x),
                    static_cast<unsigned char>(20 + y),
                    static_cast<unsigned char>(x < width / 2 ? 180 : 35),
                    255};
            }
        }
        return pixels;
    }

    struct SourceTexture {
        GLuint id = 0;
        unsigned width = 0;
        unsigned height = 0;
        SourceTexture() {
            glGenTextures(1, &id);
            require(id != 0, "cannot allocate Smoke source texture");
            glBindTexture(GL_TEXTURE_2D, id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        ~SourceTexture() {
            if (id) glDeleteTextures(1, &id);
        }
        SourceTexture(const SourceTexture &) = delete;
        SourceTexture &operator=(const SourceTexture &) = delete;
        void upload(const Image &pixels, unsigned w, unsigned h) {
            width = w;
            height = h;
            glBindTexture(GL_TEXTURE_2D, id);
            glTexImage2D(GL_TEXTURE_2D,
                0,
                GL_RGBA8,
                static_cast<GLsizei>(w),
                static_cast<GLsizei>(h),
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                pixels.data());
        }
        [[nodiscard]] s::Source view() const {
            return {.texture = id, .width = width, .height = height};
        }
    };

    struct OutputTarget {
        GLuint texture = 0;
        GLuint framebuffer = 0;
        unsigned width = 0, height = 0;
        OutputTarget(unsigned w, unsigned h) : width(w), height(h) {
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexStorage2D(GL_TEXTURE_2D,
                1,
                GL_RGBA8,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height));
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                "cannot create Smoke RGBA8 output target");
        }
        ~OutputTarget() {
            if (framebuffer) glDeleteFramebuffers(1, &framebuffer);
            if (texture) glDeleteTextures(1, &texture);
        }
        OutputTarget(const OutputTarget &) = delete;
        OutputTarget &operator=(const OutputTarget &) = delete;
        void clear() const {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        void read(Image &frame) const {
            frame.resize(static_cast<std::size_t>(width) * height);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glReadPixels(0,
                0,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height),
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                frame.data());
        }
    };

    const s::Value &parameter(
        const s::Package &package, const s::Values &values, std::string_view name) {
        const auto found = std::ranges::find(package.parameters, name, &s::Parameter::name);
        require(
            found != package.parameters.end(), "missing package parameter: " + std::string(name));
        const auto index = static_cast<std::size_t>(found - package.parameters.begin());
        require(index < values.size(), "missing parameter value: " + std::string(name));
        return values[index];
    }

    double scalar(const s::Package &package, const s::Values &values, std::string_view name) {
        const auto &value = parameter(package, values, name);
        require(value.type == s::ValueType::Float, std::string(name) + " is not a float");
        return value.numbers[0];
    }

    SmokeParams movement_parameters(const s::Package &package, const s::Values &values) {
        SmokeParams result;
        result.strength = scalar(package, values, "cfg_strength");
        result.turbulence = scalar(package, values, "cfg_turbulence");
        result.trail = scalar(package, values, "cfg_trail");
        result.trail_length = scalar(package, values, "cfg_trail_length");
        const double lifetimeMs = scalar(package, values, "cfg_trail_lifetime");
        result.trail_lifetime = lifetimeMs > 0 ? std::max(0.1, lifetimeMs / 1000.0) : 0;
        result.trail_thickness = scalar(package, values, "cfg_trail_thickness");
        result.reform = scalar(package, values, "cfg_reform");
        result.settle_speed = scalar(package, values, "cfg_settle_speed");
        result.mass = scalar(package, values, "cfg_mass");
        result.roundness = scalar(package, values, "cfg_roundness");
        result.density = scalar(package, values, "cfg_density");
        result.variation = scalar(package, values, "cfg_variation");
        result.drag_follow = scalar(package, values, "cfg_drag_follow");
        const auto &color = parameter(package, values, "cfg_color");
        require(color.type == s::ValueType::Vec4, "cfg_color is not a vec4");
        const auto channel = [&](std::size_t lane) {
            return static_cast<std::uint32_t>(std::clamp(
                std::lround(static_cast<double>(color.numbers[lane]) * 255.0), 0L, 255L));
        };
        result.color = (channel(3) << 24) | (channel(0) << 16) | (channel(1) << 8) | channel(2);
        return result;
    }

    void validate_package_contract(const s::Package &package, unsigned pressure_iterations) {
        require(package.window_lifecycle.has_value(), "package is not a window-lifecycle effect");
        require(package.supports(s::Event::Open) && package.supports(s::Event::Move) &&
                    package.supports(s::Event::Resize) && package.supports(s::Event::Close),
            "package must support Open, Move, Resize, and Close");
        const auto &lifecycle = *package.window_lifecycle;
        require(
            lifecycle.close_placement == s::WindowClosePlacement::Fixed && lifecycle.close_edge &&
                lifecycle.close_edge->bounds == s::WindowEdgeBounds::Screen &&
                lifecycle.close_edge->fallback == s::WindowEdge::Bottom &&
                lifecycle.close_edge->side == s::WindowCloseSide::Auto &&
                lifecycle.close_edge->preferred_parameter &&
                *lifecycle.close_edge->preferred_parameter < package.parameters.size() &&
                package.parameters[*lifecycle.close_edge->preferred_parameter].name ==
                    "direction" &&
                package.parameters[*lifecycle.close_edge->preferred_parameter].initial.integer ==
                    -1,
            "package close policy is not fixed Bottom-on-screen via default direction fallback");
        require(
            lifecycle.open_edge && lifecycle.open_edge->bounds == s::WindowEdgeBounds::Screen &&
                lifecycle.open_edge->preferred_parameter &&
                *lifecycle.open_edge->preferred_parameter < package.parameters.size() &&
                package.parameters[*lifecycle.open_edge->preferred_parameter].name == "direction" &&
                package.parameters[*lifecycle.open_edge->preferred_parameter].initial.type ==
                    s::ValueType::Int &&
                package.parameters[*lifecycle.open_edge->preferred_parameter].initial.integer == -1,
            "package Open policy is not screen-relative with default Inside direction");
        for (const auto &[passName, samplerName] :
            std::array<std::pair<std::string_view, std::string_view>, 2>{
                {{"dye", "u_window"}, {"composite", "u_window"}}}) {
            const auto pass = std::ranges::find(package.passes, passName, &s::Pass::name);
            require(pass != package.passes.end(), "missing pass: " + std::string(passName));
            const auto binding = std::ranges::find(pass->inputs, samplerName, &s::Binding::name);
            require(
                binding != pass->inputs.end() && binding->resource.kind == s::ResourceKind::Source,
                std::string(passName) + " must bind u_window to Source");
        }
        const std::array<std::pair<std::string_view, unsigned>, 6> solverSchedule{{{"velocity", 1},
            {"divergence", 1},
            {"pressure", pressure_iterations},
            {"project", 1},
            {"advect", 1},
            {"dye", 1}}};
        std::size_t next = 0;
        for (const auto &pass : package.passes) {
            if (pass.phase != s::Phase::Update || !pass.cpu.empty() || !pass.kernel.empty())
                continue;
            require(next < solverSchedule.size() && pass.name == solverSchedule[next].first &&
                        pass.iterations == solverSchedule[next].second && !pass.compute,
                "GPU solver schedule mismatch at pass " + pass.name);
            ++next;
        }
        require(next == solverSchedule.size(), "package is missing a Smoke solver pass");
    }

    s::Target package_target(const Box &source_box, const OutputTarget &output) {
        s::Target target{};
        target.framebuffer = output.framebuffer;
        target.texture = output.texture;
        target.width = output.width;
        target.height = output.height;
        target.domain = {static_cast<float>(-source_box.x / source_box.w),
            static_cast<float>(-source_box.y / source_box.h),
            static_cast<float>(output.width / source_box.w),
            static_cast<float>(output.height / source_box.h)};
        target.clear_before_render = true;
        target.physical_placement = s::PhysicalPlacement{{0.F, 0.F},
            {static_cast<float>(source_box.x),
                static_cast<float>(source_box.y),
                static_cast<float>(source_box.w),
                static_cast<float>(source_box.h)}};
        return target;
    }

    struct RenderDelta {
        std::uint64_t draws = 0;
        std::uint64_t update_passes = 0;
        std::uint64_t allocations = 0;
        s::Statistics stats{};
    };

    RenderDelta render_package(s::Instance &instance,
        const s::Source &source,
        const Box &source_box,
        const OutputTarget &output,
        Image &pixels,
        s::WindowDrawMode mode,
        std::uint64_t tick,
        std::string &error) {
        output.clear();
        const auto before = instance.statistics();
        error.clear();
        require(
            instance.render_window(source, package_target(source_box, output), mode, tick, error),
            "render_window failed at tick " + std::to_string(tick) + ": " + error);
        const auto after = instance.statistics();
        output.read(pixels);
        return {after.draws - before.draws,
            after.update_passes - before.update_passes,
            after.allocations - before.allocations,
            after};
    }

    struct AlphaCoverage {
        std::uint64_t sum = 0;
        std::uint64_t nonzero = 0;
    };

    AlphaCoverage outside_source_alpha(
        const Image &pixels, unsigned w, unsigned h, const Box &source) {
        AlphaCoverage result;
        for (unsigned y = 0; y < h; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                if (x >= source.x && x < source.x + source.w && y >= source.y &&
                    y < source.y + source.h)
                    continue;
                const unsigned alpha = pixels[static_cast<std::size_t>(y) * w + x][3];
                result.sum += alpha;
                result.nonzero += alpha != 0;
            }
        }
        return result;
    }

    struct SmokeGoldenVerifier {
        std::filesystem::path dir;
        bool software = false;
        bool update = false;
        std::set<std::string> verified;

        void check(const std::string &stem,
            unsigned width,
            unsigned height,
            const Image &candidate,
            std::size_t min_nonzero = 200) {
            require(!verified.contains(stem), "duplicate Smoke golden checkpoint: " + stem);
            const auto *bytes = reinterpret_cast<const std::uint8_t *>(candidate.data());
            std::size_t nonzero = 0;
            for (const auto &px : candidate) nonzero += px[3] != 0;
            require(nonzero >= min_nonzero,
                "golden " + stem + " has insufficient coverage: " + std::to_string(nonzero));

            const auto path = dir / (stem + ".png");
            if (update) {
                std::string error;
                require(golden_image::save_rgba_png(path, width, height, bytes, error),
                    "golden save " + stem + ": " + error);
                std::printf(
                    "UPDATED golden %s -> %s (%ux%u)\n", stem.c_str(), path.c_str(), width, height);
                verified.insert(stem);
                return;
            }

            if (software) {
                // Deterministic Mesa llvmpipe GLES 3.0 exact pixel gate.
                const golden_image::Tolerance exact{1, 0.01, 1, 0, false};
                require(golden_image::verify_or_update(
                            path, width, height, bytes, exact, false, stem.c_str()),
                    "exact llvmpipe golden mismatch for " + stem);
                verified.insert(stem);
                return;
            }

            // Hardware GPU gate for iterative FP16 Navier-Stokes fluid solver:
            // Empirically calibrated against NVIDIA RTX 2070 SUPER GLES 3.2 vs Mesa llvmpipe
            // GLES 3.0 (measured worst across all 10 checkpoints: mean=0.2425/255, active
            // Pearson r=0.9890, alpha-mass rel err=1.69%, centroid shift=1.41 px).
            unsigned refW = 0, refH = 0;
            std::vector<std::uint8_t> ref;
            std::string error;
            require(golden_image::load_rgba_png(path, refW, refH, ref, error),
                "golden load " + stem + ": " + error);
            require(refW == width && refH == height, "golden dimension mismatch for " + stem);

            const std::size_t n = static_cast<std::size_t>(width) * height;
            double totalAbs = 0.0;
            double refAlphaSum = 0.0, candAlphaSum = 0.0;
            double refCx = 0.0, refCy = 0.0, candCx = 0.0, candCy = 0.0;
            double sumX = 0.0, sumY = 0.0, sumXX = 0.0, sumYY = 0.0, sumXY = 0.0;
            std::size_t activeChannels = 0;
            int maxDelta = 0;

            for (std::size_t i = 0; i < n; ++i) {
                const unsigned x = static_cast<unsigned>(i % width);
                const unsigned y = static_cast<unsigned>(i / width);
                const std::size_t base = i * 4;
                const bool active = ref[base + 3] != 0 || bytes[base + 3] != 0;
                const double ra = ref[base + 3];
                const double ca = bytes[base + 3];
                refAlphaSum += ra;
                candAlphaSum += ca;
                refCx += x * ra;
                refCy += y * ra;
                candCx += x * ca;
                candCy += y * ca;
                for (std::size_t c = 0; c < 4; ++c) {
                    const double r = ref[base + c];
                    const double v = bytes[base + c];
                    const int d = std::abs(static_cast<int>(r) - static_cast<int>(v));
                    maxDelta = std::max(maxDelta, d);
                    totalAbs += d;
                    if (active) {
                        sumX += r;
                        sumY += v;
                        sumXX += r * r;
                        sumYY += v * v;
                        sumXY += r * v;
                        ++activeChannels;
                    }
                }
            }
            const double meanDelta = totalAbs / (4.0 * static_cast<double>(n));
            const double alphaRelErr =
                refAlphaSum > 0.0 ? std::abs(candAlphaSum - refAlphaSum) / refAlphaSum : 0.0;
            const double centroidShift =
                (refAlphaSum > 0.0 && candAlphaSum > 0.0)
                    ? std::hypot(candCx / candAlphaSum - refCx / refAlphaSum,
                          candCy / candAlphaSum - refCy / refAlphaSum)
                    : 0.0;
            double corr = 1.0;
            if (activeChannels > 1) {
                const double m = static_cast<double>(activeChannels);
                const double num = m * sumXY - sumX * sumY;
                const double den =
                    std::sqrt(std::max(0.0, (m * sumXX - sumX * sumX) * (m * sumYY - sumY * sumY)));
                corr = den > 0.0 ? num / den : 1.0;
            }

            const bool ok =
                meanDelta <= 0.35 && corr >= 0.97 && alphaRelErr <= 0.05 && centroidShift <= 3.0;
            const char *verbose = std::getenv("HYPRIMATE_GOLDEN_VERBOSE");
            if (!ok || (verbose != nullptr && verbose[0] != '\0' && verbose[0] != '0')) {
                std::fprintf(ok ? stdout : stderr,
                    "golden %s [%s]: mean=%.4f (<=0.35) corr=%.5f (>=0.97) alpha_rel=%.2f%% "
                    "(<=5%%) centroid=%.2fpx (<=3.0) raw_max=%d\n",
                    stem.c_str(),
                    ok ? "PASS" : "FAIL",
                    meanDelta,
                    corr,
                    alphaRelErr * 100.0,
                    centroidShift,
                    maxDelta);
            }
            require(ok, "hardware Smoke golden mismatch for " + stem);
            verified.insert(stem);
        }
    };

    HyprimateWindowObservationV1 make_observation(std::uint64_t tick,
        s::Event event,
        std::uint32_t previous_event,
        std::uint32_t flags,
        double delta,
        double elapsed,
        const Box &box,
        const Box &goal,
        const Box &screen,
        const std::optional<std::pair<Box, Box>> &motion,
        std::uint64_t event_seed,
        const std::optional<hyprimate::EdgeFrame> &edge,
        double requested_duration = CLOSE_SECONDS) {
        HyprimateWindowObservationV1 wire{};
        wire.tick = tick;
        wire.acquisition_seed = ACQUISITION_SEED;
        wire.event_seed = event_seed;
        wire.event = static_cast<std::uint32_t>(event);
        wire.previous_event = previous_event;
        wire.phase = HyprimateWindowObserve;
        wire.flags = flags;
        wire.delta_s = delta;
        wire.event_elapsed_s = elapsed;
        wire.requested_duration_s = requested_duration;
        wire.scale = 1;
        put_box(wire.body, box);
        put_box(wire.capture, box);
        put_box(wire.goal_body, goal);
        put_box(wire.rest_capture, box);
        put_box(wire.screen, screen);
        put_box(wire.work_area, screen);
        if (motion) {
            wire.motion_flags = HyprimateWindowMotionSample;
            if (!close(motion->first.x, motion->second.x) ||
                !close(motion->first.y, motion->second.y))
                wire.motion_flags |= HyprimateWindowTranslated;
            if (!close(motion->first.w, motion->second.w) ||
                !close(motion->first.h, motion->second.h))
                wire.motion_flags |= HyprimateWindowResized;
            if ((wire.motion_flags & (HyprimateWindowTranslated | HyprimateWindowResized)) != 0)
                wire.motion_flags |= HyprimateWindowCaptureChanged;
            put_box(wire.motion_from_body, motion->first);
            put_box(wire.motion_from_capture, motion->first);
            put_box(wire.motion_body, motion->second);
            put_box(wire.motion_capture, motion->second);
            wire.sample_s = FRAME_SECONDS;
        }
        if (edge) {
            wire.edge = HyprimateWindowEdgeBottom;
            wire.edge_frame[0] = edge->edge_distance;
            wire.edge_frame[1] = edge->capture_far;
            wire.edge_frame[2] = edge->body_near;
            wire.edge_frame[3] = edge->body_far;
            wire.edge_frame[4] = edge->body_t0;
            wire.edge_frame[5] = edge->body_t1;
        }
        return wire;
    }

    struct TickState {
        std::uint64_t tick = 0;
        bool terminal = false;
        Box source_box{};
        Box oracle_bounds{};
        s::WindowPose staged{};
        double oracle_local_elapsed = 0;
    };

    TickState observe_project(s::Instance &instance,
        Smoke &oracle,
        const SmokeParams &params,
        const s::Values &values,
        HyprimateWindowObservationV1 wire,
        double &event_oracle_origin,
        std::string &error) {
        HyprimateWindowStepResultV1 result{};
        error.clear();
        require(instance.observe_window(wire, values, result, error),
            "Observe failed at tick " + std::to_string(wire.tick) + ": " + error);

        const bool entry = (wire.flags & HyprimateWindowEventEntry) != 0;
        if (entry) event_oracle_origin = oracle.frame({wire.capture[2], wire.capture[3]}).time;
        if (entry && (wire.event == HyprimateOpen || wire.event == HyprimateClose)) {
            const bool opening = wire.event == HyprimateOpen;
            const SmokeRoute route{.edge = wire.edge == HyprimateWindowEdgeBottom,
                .direction = {0, 1},
                .reach = wire.edge_frame[0]};
            const auto &capture = opening ? wire.rest_capture : wire.capture;
            oracle.begin(opening ? hyprimate::Transition::Open : hyprimate::Transition::Close,
                wire.requested_duration_s,
                {capture[2], capture[3]},
                route);
        }
        if (!(wire.flags & HyprimateWindowDying) && !(wire.flags & HyprimateWindowMovementEnabled))
            oracle.stop_motion();
        if ((wire.motion_flags & HyprimateWindowMotionSample) &&
            !(wire.flags & HyprimateWindowDying) && (wire.flags & HyprimateWindowMovementEnabled)) {
            const Box from = read_box(wire.motion_from_capture);
            const Box to = read_box(wire.motion_capture);
            oracle.drive({to.x + to.w * 0.5 - from.x - from.w * 0.5,
                             to.y + to.h * 0.5 - from.y - from.h * 0.5},
                (wire.motion_flags & HyprimateWindowLayoutAnimated) != 0,
                {to.w - from.w, to.h - from.h});
        }
        const Vec2 size{wire.capture[2], wire.capture[3]};
        const bool pointerDrag = !(wire.flags & HyprimateWindowDying) &&
                                 (wire.flags & HyprimateWindowMovementEnabled) &&
                                 (wire.flags & HyprimateWindowMoveHeld);
        oracle.advance(std::min(wire.delta_s, hyprimate::STALL_SECONDS), size, params, pointerDrag);
        const SmokeFrame frame = oracle.frame(size);
        const bool active = oracle.active();
        const auto expectedStatus = active ? HyprimateWindowDraw : HyprimateWindowComplete;
        const auto expectedAction =
            (entry && wire.event == static_cast<std::uint32_t>(s::Event::Open))
                ? HyprimateWindowDrive
                : HyprimateWindowActionNone;
        require(result.status == expectedStatus && result.action == expectedAction,
            "Observe status/action mismatch at tick " + std::to_string(wire.tick));

        TickState state{};
        state.tick = wire.tick;
        state.terminal = !active;
        state.source_box = read_box(wire.capture);
        state.oracle_bounds = oracle.bounds(size);
        state.oracle_local_elapsed = frame.time - event_oracle_origin;
        if (state.terminal) return state;

        auto project = wire;
        project.phase = HyprimateWindowProject;
        project.delta_s = 0;
        s::Frame shaderFrame{};
        shaderFrame.tick = wire.tick;
        shaderFrame.seed = wire.acquisition_seed;
        shaderFrame.event = static_cast<s::Event>(wire.event);
        shaderFrame.elapsed = static_cast<float>(wire.event_elapsed_s);
        shaderFrame.duration = static_cast<float>(wire.requested_duration_s);
        shaderFrame.width = static_cast<float>(size.x);
        shaderFrame.height = static_cast<float>(size.y);
        shaderFrame.scale = static_cast<float>(wire.scale);
        shaderFrame.geometry = {static_cast<float>(wire.capture[0]),
            static_cast<float>(wire.capture[1]),
            static_cast<float>(wire.capture[2]),
            static_cast<float>(wire.capture[3])};
        error.clear();
        require(instance.project_window(project, shaderFrame, error),
            "Project failed at tick " + std::to_string(wire.tick) + ": " + error);
        const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
        require(staged != nullptr, "missing staged pose at tick " + std::to_string(wire.tick));
        state.staged = *staged;
        compare_box(state.staged.pose.bounds,
            native_capture_bounds(state.oracle_bounds),
            "capture-local bounds",
            wire.tick);
        require(close(state.staged.frame.elapsed, state.oracle_local_elapsed, TIME_TOLERANCE),
            "capture-local elapsed mismatch at tick " + std::to_string(wire.tick));
        return state;
    }

    // Exact stationary Close interior stability test (replaces smoke-stationary-close-tests).
    void test_stationary_close(
        s::Program &program, const s::Values &values, SourceTexture &source_tex) {
        constexpr unsigned source_x = 40, source_y = 68;
        constexpr std::uint64_t seed = 7;
        constexpr Box window{source_x, source_y, SRC_W, SRC_H};
        constexpr Box screen{0, 0, STAT_W, STAT_H};
        const auto bottom = hyprimate::resolve_edge_frame(
            window, window, screen, {}, hyprimate::Edge::Bottom, true);
        require(bottom && bottom->edge == hyprimate::Edge::Bottom,
            "stationary Close did not resolve Bottom edge");

        const Image input = source_image(SRC_W, SRC_H);
        source_tex.upload(input, SRC_W, SRC_H);
        const OutputTarget output(STAT_W, STAT_H);
        Image pixels;
        std::string error;
        for (const bool edge_close : {false, true}) {
            s::Instance instance;
            require(instance.initialize(program, SRC_W, SRC_H, error),
                "cannot initialize stationary Smoke Close instance: " + error);
            for (std::uint64_t tick = 1; tick <= 8; ++tick) {
                const double elapsed = tick * FRAME_SECONDS;
                const std::uint32_t flags =
                    HyprimateWindowDying | HyprimateWindowWorkspaceVisible |
                    (tick == 1 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U);
                auto wire = make_observation(tick,
                    s::Event::Close,
                    HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                    flags,
                    FRAME_SECONDS,
                    elapsed,
                    window,
                    window,
                    screen,
                    std::nullopt,
                    seed,
                    edge_close ? bottom : std::nullopt);
                wire.acquisition_seed = seed;
                HyprimateWindowStepResultV1 result{};
                require(instance.observe_window(wire, values, result, error) &&
                            result.status == HyprimateWindowDraw,
                    "stationary Smoke Close Observe failed");
                wire.phase = HyprimateWindowProject;
                wire.delta_s = 0;
                s::Frame frame{};
                frame.tick = tick;
                frame.seed = wire.acquisition_seed;
                frame.event = s::Event::Close;
                frame.elapsed = static_cast<float>(elapsed);
                frame.duration = static_cast<float>(CLOSE_SECONDS);
                frame.width = SRC_W;
                frame.height = SRC_H;
                frame.scale = 1;
                frame.geometry = {source_x, source_y, SRC_W, SRC_H};
                require(instance.project_window(wire, frame, error),
                    "stationary Smoke Close Project failed: " + error);
                render_package(instance,
                    source_tex.view(),
                    window,
                    output,
                    pixels,
                    s::WindowDrawMode::Owner,
                    tick,
                    error);
                constexpr unsigned x = 105;
                for (const unsigned y : {40U, 60U, 80U}) {
                    const auto expected = input[static_cast<std::size_t>(y) * SRC_W + x];
                    const auto actual =
                        pixels[static_cast<std::size_t>(source_y + y) * STAT_W + source_x + x];
                    require(std::abs(int(actual[0]) - int(expected[0])) <= 2 &&
                                std::abs(int(actual[1]) - int(expected[1])) <= 2 &&
                                actual[3] >= 253,
                        "stationary Smoke Close shifted or faded an interior pixel");
                }
            }
            instance.release();
        }
        std::puts("stationary Smoke Close (Inside + Bottom) passed");
    }

    void test_open_lifecycle(s::Program &program,
        const SmokeParams &base_params,
        const s::Values &values,
        SourceTexture &source_tex,
        SmokeGoldenVerifier &goldens,
        unsigned pressure_iterations,
        const std::string &route_name,
        const std::optional<hyprimate::EdgeFrame> &edge) {
        const Box screen{0, 0, CANVAS_W, CANVAS_H};
        const Box open_box{260, 196, SRC_W, SRC_H};
        const Image src_pixels = source_image(SRC_W, SRC_H);
        source_tex.upload(src_pixels, SRC_W, SRC_H);

        s::Instance instance;
        std::string error;
        require(instance.initialize(program, SRC_W, SRC_H, error),
            "cannot initialize Smoke Open instance: " + error);
        SmokeParams open_params = base_params;
        open_params.turbulence = scalar(program.package(), values, "cfg_transit_turbulence");
        Smoke oracle;
        oracle.seed(ACQUISITION_SEED);
        const OutputTarget output(CANVAS_W, CANVAS_H);
        double oracle_origin = 0;
        unsigned positive_ticks = 0;
        std::uint64_t last_rendered_tick = 0;
        bool terminated = false;
        Image pixels;
        const std::uint64_t expected_solver_passes = pressure_iterations + 5;

        for (unsigned sample = 0; sample < 600; ++sample) {
            const double elapsed = sample * FRAME_SECONDS;
            const double delta = sample == 0 ? 0 : FRAME_SECONDS;
            auto wire = make_observation(sample + 1,
                s::Event::Open,
                HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                HyprimateWindowOpenEnabled | HyprimateWindowWorkspaceVisible |
                    (sample == 0 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U),
                delta,
                elapsed,
                open_box,
                open_box,
                screen,
                std::nullopt,
                ACQUISITION_SEED + 3,
                edge,
                OPEN_SECONDS);
            const auto state =
                observe_project(instance, oracle, open_params, values, wire, oracle_origin, error);
            if (state.terminal) {
                require(positive_ticks >= 83 && last_rendered_tick + 1 == state.tick &&
                            !instance.window_pose(s::WindowPoseSelection::Staged) &&
                            !instance.window_pose(s::WindowPoseSelection::Committed),
                    route_name + " Open did not retire receipts cleanly at terminal tick");
                goldens.check(route_name + "-open-settled", CANVAS_W, CANVAS_H, pixels);
                terminated = true;
                break;
            }
            const auto delta_counts = render_package(instance,
                source_tex.view(),
                open_box,
                output,
                pixels,
                s::WindowDrawMode::Owner,
                state.tick,
                error);
            if (sample == 0) {
                require(delta_counts.draws == 1 && delta_counts.update_passes == 0,
                    route_name + " Open Prime unexpectedly ran solver passes");
                require(delta_counts.allocations > 0,
                    route_name + " Open Prime did not allocate fluid grid");
            } else {
                ++positive_ticks;
                require(delta_counts.update_passes == expected_solver_passes,
                    route_name + " Open positive tick solver pass count mismatch");
                require(delta_counts.allocations == 0,
                    route_name + " Open reallocated fluid grid after first owner");
            }
            const double oraclePhase = state.oracle_local_elapsed / OPEN_SECONDS;
            const double pkgPhase = state.staged.frame.elapsed / state.staged.frame.duration;
            require(close(oraclePhase, pkgPhase, TIME_TOLERANCE),
                route_name + " Open normalized phase mismatch");
            if (sample == 83) goldens.check(route_name + "-open-mid", CANVAS_W, CANVAS_H, pixels);
            last_rendered_tick = state.tick;
        }
        require(terminated, route_name + " Open did not terminate within 600 ticks");
        instance.release();
        std::printf("%s Open passed (%u positive ticks)\n", route_name.c_str(), positive_ticks);
    }

    void test_motion_and_close_lifecycle(s::Program &program,
        const SmokeParams &params,
        const s::Values &values,
        SourceTexture &source_tex,
        SmokeGoldenVerifier &goldens,
        unsigned pressure_iterations) {
        const Box screen{0, 0, CANVAS_W, CANVAS_H};
        Box source_box{260, 196, SRC_W, SRC_H};
        source_tex.upload(source_image(SRC_W, SRC_H), SRC_W, SRC_H);

        s::Instance instance;
        std::string error;
        require(instance.initialize(program, SRC_W, SRC_H, error),
            "cannot initialize Smoke motion instance: " + error);
        Smoke oracle;
        oracle.seed(ACQUISITION_SEED);
        SmokeParams close_params = params;
        close_params.turbulence = scalar(program.package(), values, "cfg_transit_turbulence");
        close_params.settle_speed = SmokeParams{}.settle_speed;

        const OutputTarget output(CANVAS_W, CANVAS_H);
        const Vec2 eventPointer{
            source_box.x + 0.23 * source_box.w, source_box.y + 0.20 * source_box.h};
        std::uint64_t tick = 0;
        double oracle_origin = 0;
        double move_elapsed = 0, close_elapsed = 0;
        const std::uint64_t expected_solver_passes = pressure_iterations + 5;

        const auto runObservation = [&](s::Event event,
                                        std::uint32_t prior_event,
                                        std::uint32_t flags,
                                        double delta,
                                        double elapsed,
                                        const Box &now,
                                        const std::optional<std::pair<Box, Box>> &motion,
                                        const std::optional<hyprimate::EdgeFrame> &edge) {
            const std::uint64_t eventSeed = ACQUISITION_SEED + (event == s::Event::Move       ? 1U
                                                                   : event == s::Event::Close ? 2U
                                                                                              : 3U);
            auto wire = make_observation(++tick,
                event,
                prior_event,
                flags,
                delta,
                elapsed,
                now,
                now,
                screen,
                motion,
                eventSeed,
                edge);
            if (flags & HyprimateWindowPointerValid) {
                wire.pointer[0] = eventPointer.x;
                wire.pointer[1] = eventPointer.y;
            }
            return observe_project(instance,
                oracle,
                event == s::Event::Close ? close_params : params,
                values,
                wire,
                oracle_origin,
                error);
        };

        Image pixels, last_owner_pixels;
        std::optional<TickState> last_owner;

        // 1. Move (30 ticks: Prime + 29 driven steps)
        for (unsigned sample = 0; sample < 30; ++sample) {
            const Box previous = source_box;
            source_box.x += 12;
            const double delta = sample == 0 ? 0 : FRAME_SECONDS;
            move_elapsed += delta;
            const auto state = runObservation(s::Event::Move,
                HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                    HyprimateWindowMoveHeld | HyprimateWindowPointerValid |
                    HyprimateWindowWorkspaceVisible |
                    (sample == 0 ? static_cast<unsigned>(HyprimateWindowEventEntry) : 0U),
                delta,
                move_elapsed,
                source_box,
                std::pair{previous, source_box},
                std::nullopt);
            require(!state.terminal, "Smoke Move terminated early");
            const auto counts = render_package(instance,
                source_tex.view(),
                source_box,
                output,
                pixels,
                s::WindowDrawMode::Owner,
                state.tick,
                error);
            if (sample == 0) {
                require(counts.draws == 1 && counts.update_passes == 0,
                    "Move Prime unexpectedly ran solver passes");
                require(counts.allocations > 0, "Move Prime did not allocate fluid grid");
                const auto outside = outside_source_alpha(pixels, CANVAS_W, CANVAS_H, source_box);
                require(outside.sum == 0, "Move Prime leaked alpha outside source");
                goldens.check("move-prime", CANVAS_W, CANVAS_H, pixels);
            } else {
                require(counts.update_passes == expected_solver_passes,
                    "Move positive tick solver pass count mismatch");
                require(counts.allocations == 0, "Move reallocated fluid grid");
            }
            if (sample == 29) {
                const auto outside = outside_source_alpha(pixels, CANVAS_W, CANVAS_H, source_box);
                require(outside.nonzero > 0 && outside.sum > 1000,
                    "Move wake did not produce visible outside-source alpha");
                goldens.check("move-wake", CANVAS_W, CANVAS_H, pixels);
            }
            last_owner = state;
            last_owner_pixels = pixels;
        }

        // 2. Missed positive Project (tick 31) must remain CPU-only and preserve tick 30's receipt.
        const auto statsBeforeMissed = instance.statistics();
        const Box beforeMissed = source_box;
        source_box.x += 12;
        move_elapsed += FRAME_SECONDS;
        const auto missed = runObservation(s::Event::Move,
            HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
            HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                HyprimateWindowWorkspaceVisible,
            FRAME_SECONDS,
            move_elapsed,
            source_box,
            std::pair{beforeMissed, source_box},
            std::nullopt);
        const auto statsAfterMissed = instance.statistics();
        require(!missed.terminal &&
                    statsAfterMissed.update_passes == statsBeforeMissed.update_passes + 2 &&
                    statsAfterMissed.draws == statsBeforeMissed.draws &&
                    statsAfterMissed.allocations == statsBeforeMissed.allocations &&
                    statsAfterMissed.upload_bytes == statsBeforeMissed.upload_bytes,
            "missed positive Project did not stay CPU-only");
        const auto *committedBeforeReplay = instance.window_pose(s::WindowPoseSelection::Committed);
        require(committedBeforeReplay && committedBeforeReplay->tick == last_owner->tick,
            "missed Project altered committed receipt");

        // 3. Independent second owner must not mutate the first instance's committed/staged state.
        {
            s::Instance other;
            require(other.initialize(program, SRC_W, SRC_H, error),
                "cannot initialize independent Smoke owner: " + error);
            Smoke other_oracle;
            other_oracle.seed(ACQUISITION_SEED);
            double other_origin = 0;
            const Box otherBox = last_owner->source_box;
            Box otherPrev = otherBox;
            otherPrev.x -= 12;
            const auto otherWire = make_observation(1,
                s::Event::Move,
                HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                HyprimateWindowEventEntry | HyprimateWindowOpenEnabled |
                    HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible,
                0,
                0,
                otherBox,
                otherBox,
                screen,
                std::pair{otherPrev, otherBox},
                ACQUISITION_SEED + 1,
                std::nullopt);
            const auto otherState = observe_project(
                other, other_oracle, params, values, otherWire, other_origin, error);
            const OutputTarget otherOut(CANVAS_W, CANVAS_H);
            Image otherPixels;
            const auto otherCounts = render_package(other,
                source_tex.view(),
                otherBox,
                otherOut,
                otherPixels,
                s::WindowDrawMode::Owner,
                otherState.tick,
                error);
            require(otherCounts.draws == 1 && otherCounts.update_passes == 0,
                "independent owner did not commit Prime cleanly");
            const auto afterOther = instance.statistics();
            require(afterOther.update_passes == statsAfterMissed.update_passes &&
                        afterOther.draws == statsAfterMissed.draws &&
                        afterOther.allocations == statsAfterMissed.allocations &&
                        afterOther.upload_bytes == statsAfterMissed.upload_bytes &&
                        instance.window_pose(s::WindowPoseSelection::Committed)->tick ==
                            last_owner->tick &&
                        instance.window_pose(s::WindowPoseSelection::Staged)->tick == missed.tick,
                "independent owner mutated first owner state");
            other.release();
        }

        // 4. Unauthorized Replay rejected without mutating target or counters; valid Replay is
        // byte-identical with zero solver passes or allocations.
        {
            s::Source bad = source_tex.view();
            bad.texture = 0;
            error.clear();
            require(!instance.render_window(bad,
                        package_target(last_owner->source_box, output),
                        s::WindowDrawMode::Replay,
                        last_owner->tick,
                        error),
                "Replay accepted unauthorized zero source");
            Image rejected;
            output.read(rejected);
            require(rejected == last_owner_pixels, "rejected Replay mutated output target");

            const auto beforeReplay = instance.statistics();
            const auto replayCounts = render_package(instance,
                source_tex.view(),
                last_owner->source_box,
                output,
                pixels,
                s::WindowDrawMode::Replay,
                last_owner->tick,
                error);
            require(replayCounts.draws == 1 && replayCounts.update_passes == 0 &&
                        replayCounts.allocations == 0 &&
                        replayCounts.stats.upload_bytes == beforeReplay.upload_bytes &&
                        replayCounts.stats.copy_bytes == beforeReplay.copy_bytes,
                "Replay advanced solver/allocation/upload counters");
            require(pixels == last_owner_pixels, "Replay output differed from pinned owner frame");
            require(
                instance.window_pose(s::WindowPoseSelection::Committed)->tick == last_owner->tick &&
                    instance.window_pose(s::WindowPoseSelection::Staged)->tick == missed.tick,
                "Replay altered committed or staged receipt");
        }

        // 5. Retained Resize (tick 32) retains the first-owner grid with zero reallocations.
        const Box beforeResize = source_box;
        const double centreX = source_box.x + source_box.w * 0.5;
        const double centreY = source_box.y + source_box.h * 0.5;
        source_box = {.x = centreX - 95.49999, .y = centreY - 47.50001, .w = 192, .h = 96};
        source_tex.upload(source_image(192, 96), 192, 96);
        const auto resized = runObservation(s::Event::Resize,
            static_cast<std::uint32_t>(s::Event::Move),
            HyprimateWindowEventEntry | HyprimateWindowRetainedEventEntry |
                HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                HyprimateWindowWorkspaceVisible,
            FRAME_SECONDS,
            FRAME_SECONDS,
            source_box,
            std::pair{beforeResize, source_box},
            std::nullopt);
        require(!resized.terminal, "retained Resize terminated early");
        const auto resizeCounts = render_package(instance,
            source_tex.view(),
            source_box,
            output,
            pixels,
            s::WindowDrawMode::Owner,
            resized.tick,
            error);
        require(
            resizeCounts.update_passes == expected_solver_passes && resizeCounts.allocations == 0,
            "retained Resize reallocated fluid grid or mismatched solver passes");
        goldens.check("retained-resize", CANVAS_W, CANVAS_H, pixels);
        const Image resizeRest = pixels;
        last_owner = resized;

        // 6. Fixed Bottom Close (ticks 33..terminal)
        const auto edge = hyprimate::resolve_edge_frame(
            source_box, source_box, screen, {}, hyprimate::Edge::Bottom, true);
        require(edge && edge->edge == hyprimate::Edge::Bottom,
            "cannot resolve fixed Bottom Close edge");
        const auto checkSolid = [&](const Image &current, const Box &local_bounds) {
            const Box env = absolute_box(source_box, local_bounds);
            const int x0 = std::clamp(int(std::floor(env.x)), 0, int(CANVAS_W));
            const int y0 = std::clamp(int(std::floor(env.y)), 0, int(CANVAS_H));
            const int x1 = std::clamp(int(std::ceil(env.x + env.w)), 0, int(CANVAS_W));
            const int y1 = std::clamp(int(std::ceil(env.y + env.h)), 0, int(CANVAS_H));
            unsigned best = 0;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const std::size_t at = static_cast<std::size_t>(y) * CANVAS_W + x;
                    const unsigned before = resizeRest[at][3];
                    const unsigned now = current[at][3];
                    if (before >= 64 && now >= 64 && now * 2 >= before) best = std::max(best, now);
                }
            }
            require(best >= 64, "Bottom Close lost solid interior alpha relative to pre-close");
        };

        const auto closing = runObservation(s::Event::Close,
            static_cast<std::uint32_t>(s::Event::Resize),
            HyprimateWindowEventEntry | HyprimateWindowRetainedEventEntry | HyprimateWindowDying |
                HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                HyprimateWindowWorkspaceVisible,
            0,
            0,
            source_box,
            std::nullopt,
            edge);
        require(!closing.terminal, "Bottom Close completed on zero-delta entry");
        const auto entryCounts = render_package(instance,
            source_tex.view(),
            source_box,
            output,
            pixels,
            s::WindowDrawMode::Owner,
            closing.tick,
            error);
        require(entryCounts.update_passes == 0 && entryCounts.allocations == 0,
            "zero-delta Bottom Close entry ran solver passes or allocated");
        checkSolid(pixels, read_box(closing.staged.pose.bounds));
        last_owner = closing;

        bool close_terminated = false;
        for (unsigned close_tick = 1; close_tick <= 300; ++close_tick) {
            close_elapsed += FRAME_SECONDS;
            const auto state = runObservation(s::Event::Close,
                static_cast<std::uint32_t>(s::Event::Resize),
                HyprimateWindowDying | HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                    HyprimateWindowWorkspaceVisible,
                FRAME_SECONDS,
                close_elapsed,
                source_box,
                std::nullopt,
                edge);
            if (state.terminal) {
                require(!oracle.closing() && oracle.closed() &&
                            last_owner->tick + 1 == state.tick &&
                            !instance.window_pose(s::WindowPoseSelection::Committed) &&
                            !instance.window_pose(s::WindowPoseSelection::Staged),
                    "fixed Bottom Close did not retire receipts cleanly at terminal tick");
                close_terminated = true;
                break;
            }
            const auto counts = render_package(instance,
                source_tex.view(),
                source_box,
                output,
                pixels,
                s::WindowDrawMode::Owner,
                state.tick,
                error);
            require(counts.update_passes == expected_solver_passes && counts.allocations == 0,
                "fixed Bottom Close reallocated grid or mismatched solver passes");
            if (close_tick <= 8) checkSolid(pixels, read_box(state.staged.pose.bounds));
            if (close_tick == 7) goldens.check("bottom-close-early", CANVAS_W, CANVAS_H, pixels);
            if (close_tick == 30) {
                const auto outside = outside_source_alpha(pixels, CANVAS_W, CANVAS_H, source_box);
                require(outside.nonzero > 0, "Bottom Close dispersal lost outside-source alpha");
                goldens.check("bottom-close-dispersal-mid", CANVAS_W, CANVAS_H, pixels);
            }
            if (close_tick == 60)
                goldens.check("bottom-close-dispersal-late", CANVAS_W, CANVAS_H, pixels);
            last_owner = state;
        }
        require(close_terminated, "fixed Bottom Close did not terminate within 300 ticks");
        instance.release();
        std::puts("Move -> Replay -> Resize -> Bottom Close lifecycle passed");
    }
}  // namespace

int main(int argc, char *const *argv) try {
    std::string package_path;
    bool require_es30 = false;
    bool require_nvidia = false;
    bool update_golden = false;
    unsigned pressure_iterations = 22;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--require-es30")
            require_es30 = true;
        else if (arg == "--require-nvidia")
            require_nvidia = true;
        else if (arg == "--update-golden")
            update_golden = true;
        else if (arg == "--experimental-pressure-iterations" && i + 1 < argc)
            pressure_iterations = static_cast<unsigned>(std::stoul(argv[++i]));
        else if (arg == "--package" && i + 1 < argc)
            package_path = argv[++i];
        else if (package_path.empty())
            package_path = std::string(arg);
        else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (package_path.empty()) {
        std::fprintf(stderr,
            "usage: %s <effect.json> [--require-es30|--require-nvidia] [--update-golden] "
            "[--experimental-pressure-iterations N]\n",
            argv[0]);
        return 2;
    }

    const gl_harness::CContext context(CANVAS_W, CANVAS_H);
    if (!context.valid()) {
        std::fputs("SKIP: EGL unavailable\n", stderr);
        return 77;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    std::printf("GL_VERSION=%s GL_RENDERER=%s\n", glGetString(GL_VERSION), renderer);
    if (require_es30 && (major != 3 || minor != 0)) {
        std::fputs("SKIP: actual GLES 3.0 context required\n", stderr);
        return 77;
    }
    if (require_nvidia) {
        require(renderer && std::string_view(renderer).find("NVIDIA") != std::string_view::npos &&
                    (major > 3 || (major == 3 && minor >= 2)),
            "actual NVIDIA GLES 3.2 context required");
    }

    auto loaded = s::load_package(package_path);
    require(static_cast<bool>(loaded), loaded ? "" : loaded.error());
    validate_package_contract(*loaded, pressure_iterations);
    auto values = s::parameter_values(*loaded);
    require(static_cast<bool>(values), values ? "" : values.error());
    const SmokeParams params = movement_parameters(*loaded, *values);

    s::Program program;
    std::string error;
    require(program.initialize_window(std::move(*loaded), *values, error, eglGetProcAddress),
        "cannot initialize Smoke package program: " + error);

    SourceTexture source_tex;
    test_stationary_close(program, *values, source_tex);

    SmokeGoldenVerifier goldens{
        std::filesystem::path(HYPRIMATE_GOLDEN_DIR),
        is_llvmpipe(),
        update_golden,
        {},
    };

    test_open_lifecycle(
        program, params, *values, source_tex, goldens, pressure_iterations, "inside", std::nullopt);

    auto bottom_values = *values;
    const auto dirParam = std::ranges::find(
        program.package().parameters, std::string_view{"direction"}, &s::Parameter::name);
    require(dirParam != program.package().parameters.end(), "missing direction parameter");
    bottom_values[static_cast<std::size_t>(dirParam - program.package().parameters.begin())]
        .integer = 2;
    const Box open_box{260, 196, SRC_W, SRC_H};
    const Box screen{0, 0, CANVAS_W, CANVAS_H};
    const auto bottom_edge = hyprimate::resolve_edge_frame(
        open_box, open_box, screen, {}, hyprimate::Edge::Bottom, true);
    require(bottom_edge && bottom_edge->edge == hyprimate::Edge::Bottom,
        "cannot resolve Bottom Open edge");
    test_open_lifecycle(program,
        params,
        bottom_values,
        source_tex,
        goldens,
        pressure_iterations,
        "bottom",
        bottom_edge);

    test_motion_and_close_lifecycle(
        program, params, *values, source_tex, goldens, pressure_iterations);

    require(goldens.verified.size() == 10,
        "expected 10 Smoke golden checkpoints, verified " +
            std::to_string(goldens.verified.size()));
    require(glGetError() == GL_NO_ERROR, "GLES error after Smoke package tests");
    program.release();
    std::puts("Smoke package golden and behavioral tests passed");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Smoke package tests: %s\n", error.what());
    return 1;
}

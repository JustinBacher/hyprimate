#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <ranges>
#include <utility>
#include <sstream>
#include <vector>
#include <time.h>

#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include "shader/GlesRuntime.hpp"
#include "shader/Package.hpp"
#include "shared/ScopeExit.hpp"
#include "window/shared/EdgeFrame.hpp"

namespace {
    namespace smoke_package_replay {
        namespace s = hyprimate::shader;
        using hyprimate::Box;
        using hyprimate::Smoke;
        using hyprimate::SmokeFrame;
        using hyprimate::SmokeParams;
        using hyprimate::SmokeRoute;
        using hyprimate::Vec2;

        unsigned canvas_width = 1024;
        unsigned canvas_height = 512;
        constexpr std::uint64_t ACQUISITION_SEED = 5;
        constexpr double FRAME_SECONDS = 1.0 / 60.0;
        // Match the native Smoke Open fallback duration on both lifecycle routes.
        constexpr double OPEN_SECONDS = 1.4;
        constexpr double CLOSE_SECONDS = 1.6;

        constexpr double BOUNDS_TOLERANCE = 1.0e-4;
        constexpr double TIME_TOLERANCE = 1.0e-4;
        // Compare each package to the native material on the same driver.
        // Allow small sampling/derivative differences, not changed trail structure.
        constexpr double FULL_MEAN_TOLERANCE = 0.125;
        constexpr unsigned FULL_P99_TOLERANCE = 4;
        constexpr unsigned FULL_MAX_TOLERANCE = 24;
        constexpr double ACTIVE_MEAN_TOLERANCE = 0.25;
        constexpr unsigned ACTIVE_P99_TOLERANCE = 8;
        constexpr unsigned ACTIVE_MAX_TOLERANCE = FULL_MAX_TOLERANCE;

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
            // SmokeLiveStyle expands the model's capture-local bounds by two logical pixels per side.
            return {.x = model_bounds.x - 2, .y = model_bounds.y - 2,
                .w = model_bounds.w + 4, .h = model_bounds.h + 4};
        }

        Box physical_box(const Box &box, double scale) {
            return {.x = box.x * scale, .y = box.y * scale,
                .w = box.w * scale, .h = box.h * scale};
        }

        bool close(double a, double b, double tolerance = BOUNDS_TOLERANCE) {
            return std::isfinite(a) && std::isfinite(b) && std::abs(a - b) <= tolerance;
        }

        void compare_box(const double (&wire)[4], const Box &native, std::string_view what, std::uint64_t tick) {
            const std::array expected{native.x, native.y, native.w, native.h};
            for (std::size_t i = 0; i < expected.size(); ++i) {
                if (!close(wire[i], expected[i])) {
                    fail("input contract mismatch at tick " + std::to_string(tick) + " (" +
                        std::string(what) + " component " + std::to_string(i) + "): native=" +
                        std::to_string(expected[i]) + " candidate=" + std::to_string(wire[i]));
                }
            }
        }

        const s::Value &parameter(const s::Package &package, const s::Values &values, std::string_view name) {
            const auto found = std::ranges::find(package.parameters, name, &s::Parameter::name);
            require(found != package.parameters.end(), "input contract mismatch: missing package parameter " +
                std::string(name));
            const auto index = static_cast<std::size_t>(found - package.parameters.begin());
            require(index < values.size(), "input contract mismatch: missing parameter value " + std::string(name));
            return values[index];
        }

        double scalar(const s::Package &package, const s::Values &values, std::string_view name) {
            const auto &value = parameter(package, values, name);
            require(value.type == s::ValueType::Float, "input contract mismatch: " + std::string(name) +
                " is not a float");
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
            require(color.type == s::ValueType::Vec4,
                "input contract mismatch: cfg_color is not a vec4");
            const auto channel = [&](std::size_t lane) {
                return static_cast<std::uint32_t>(std::clamp(
                    std::lround(static_cast<double>(color.numbers[lane]) * 255.0), 0L, 255L));
            };
            result.color = (channel(3) << 24) | (channel(0) << 16) | (channel(1) << 8) | channel(2);
            return result;
        }

        void validate_package_contract(const s::Package &package, unsigned pressure_iterations = 22) {
            require(package.window_lifecycle.has_value(),
                "input contract mismatch: package is not a window-lifecycle effect");
            require(package.supports(s::Event::Open) && package.supports(s::Event::Move) &&
                    package.supports(s::Event::Resize) && package.supports(s::Event::Close),
                "input contract mismatch: package must support Open, Move, Resize, and Close");
            const auto &lifecycle = *package.window_lifecycle;
            require(lifecycle.close_placement == s::WindowClosePlacement::Fixed && lifecycle.close_edge &&
                    lifecycle.close_edge->bounds == s::WindowEdgeBounds::Screen &&
                    lifecycle.close_edge->fallback == s::WindowEdge::Bottom &&
                    lifecycle.close_edge->side == s::WindowCloseSide::Auto &&
                    lifecycle.close_edge->preferred_parameter &&
                    *lifecycle.close_edge->preferred_parameter < package.parameters.size() &&
                    package.parameters[*lifecycle.close_edge->preferred_parameter].name == "direction" &&
                    package.parameters[*lifecycle.close_edge->preferred_parameter].initial.integer == -1,
                "input contract mismatch: package close policy is not fixed Bottom-on-screen via default direction fallback");
            require(lifecycle.open_edge &&
                    lifecycle.open_edge->bounds == s::WindowEdgeBounds::Screen &&
                    lifecycle.open_edge->preferred_parameter &&
                    *lifecycle.open_edge->preferred_parameter < package.parameters.size() &&
                    package.parameters[*lifecycle.open_edge->preferred_parameter].name == "direction" &&
                    package.parameters[*lifecycle.open_edge->preferred_parameter].initial.type == s::ValueType::Int &&
                    package.parameters[*lifecycle.open_edge->preferred_parameter].initial.integer == -1,
                "input contract mismatch: package Open policy is not screen-relative with default Inside direction");
            for (const auto &[passName, samplerName] :
                std::array<std::pair<std::string_view, std::string_view>, 2>{{
                    {"dye", "u_window"}, {"composite", "u_window"}}}) {
                const auto pass = std::ranges::find(package.passes, passName, &s::Pass::name);
                require(pass != package.passes.end(),
                    "input contract mismatch: missing package pass " + std::string(passName));
                const auto binding = std::ranges::find(pass->inputs, samplerName, &s::Binding::name);
                require(binding != pass->inputs.end() && binding->resource.kind == s::ResourceKind::Source,
                    "input contract mismatch: " + std::string(passName) +
                        " must bind u_window to the named source");
            }

            const std::array<std::pair<std::string_view, unsigned>, 6> solverValue{{
                {"velocity", 1}, {"divergence", 1},
                {"pressure", pressure_iterations},
                {"project", 1}, {"advect", 1}, {"dye", 1}}};
            std::size_t next = 0;
            for (const auto &pass : package.passes) {
                if (pass.phase != s::Phase::Update || !pass.cpu.empty() || !pass.kernel.empty())
                    continue;
                require(next < solverValue.size() && pass.name == solverValue[next].first &&
                        pass.iterations == solverValue[next].second && !pass.compute,
                    "input contract mismatch: package GPU solver order/iteration schedule differs at pass " +
                        pass.name);
                ++next;
            }
            require(next == solverValue.size(),
                "input contract mismatch: package is missing a native Smoke solver pass");
        }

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
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(width),
                    static_cast<GLsizei>(height));
                glGenFramebuffers(1, &framebuffer);
                glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                    "cannot create RGBA8 comparison target");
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
        };

        void read_frame(const OutputTarget &target, Image &frame) {
            frame.resize(static_cast<std::size_t>(target.width) * target.height);
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            glReadPixels(0, 0, static_cast<GLsizei>(target.width), static_cast<GLsizei>(target.height),
                GL_RGBA, GL_UNSIGNED_BYTE, frame.data());
        }

        struct CaptureTiming {
            double cpu_ms = 0, wall_ms = 0;
        };

        double clock_ms(clockid_t clock) {
            timespec value{};
            require(clock_gettime(clock, &value) == 0, "cannot read capture timing clock");
            return double(value.tv_sec) * 1000.0 + double(value.tv_nsec) / 1.0e6;
        }

        struct CaptureClock {
            double cpu, wall;
            explicit CaptureClock(bool synchronize) {
                if (synchronize) glFinish();
                wall = clock_ms(CLOCK_MONOTONIC);
                cpu = clock_ms(CLOCK_THREAD_CPUTIME_ID);
            }
            CaptureTiming finish(bool synchronize) const {
                const double elapsedCpu = clock_ms(CLOCK_THREAD_CPUTIME_ID) - cpu;
                if (synchronize) glFinish();
                return {elapsedCpu, clock_ms(CLOCK_MONOTONIC) - wall};
            }
        };

        struct CaptureRecord {
            unsigned pair;
            std::uint64_t current_tick, committed_tick;
            std::string_view label;
            CaptureTiming native, project, package;
        };
        void write_json_string(std::ostream &out, std::string_view value) {
            constexpr char hex[] = "0123456789abcdef";
            out << '"';
            for (const unsigned char c : value) {
                if (c == '"' || c == '\\') out << '\\' << char(c);
                else if (c < 0x20) out << "\\u00" << hex[c >> 4] << hex[c & 15];
                else out << char(c);
            }
            out << '"';
        }


        struct NativeRender {
            std::size_t textures = 0, framebuffers = 0;
            unsigned draws = 0, solver_draws = 0;
            GLint grid_width = 0, grid_height = 0;
            bool mixed_internal_viewports = false;
        };
        NativeRender render_native(Harness &harness,
            CSmokeField &field,
            const SmokeFrame &frame,
            const SSmokeTarget &target,
            const OutputTarget &output,
            Image &pixels,
            bool advance,
            CaptureTiming *timing = nullptr) {
            std::optional<CaptureClock> clock;
            if (timing) clock.emplace(true);
            output.clear();
            harness.frame = frame;
            harness.target = target;
            harness.canvas = {static_cast<double>(output.width), static_cast<double>(output.height)};
            NativeRender counters;
            {
                const AllocationTrace allocations(false);
                const DrawTrace draws(
                    static_cast<GLint>(output.width), static_cast<GLint>(output.height));
                if (advance && !harness.material.simulate(field, frame, target, harness.images()))
                    fail("native CSmokeMaterial rejected the eligible synthetic source");
                glBindFramebuffer(GL_FRAMEBUFFER, output.framebuffer);
                glViewport(0, 0, static_cast<GLsizei>(output.width), static_cast<GLsizei>(output.height));
                harness.material.draw(field, frame, target, harness.images());
                counters.textures = allocations.textures.size();
                counters.framebuffers = allocations.framebuffers.size();
                counters.draws = draws.draws;
                counters.solver_draws = draws.internal_draws;
                counters.grid_width = draws.internal_width;
                counters.mixed_internal_viewports = draws.mixed_internal_viewports;
                counters.grid_height = draws.internal_height;
            }
            if (timing) *timing = clock->finish(true);
            read_frame(output, pixels);
            return counters;
        }

        struct PackageRender {
            std::size_t textures = 0, framebuffers = 0;
            std::uint64_t draws = 0, solver_draws = 0, update_passes = 0;
            GLint grid_width = 0, grid_height = 0;
            bool mixed_internal_viewports = false;
            s::Statistics statistics;
        };

        s::Target package_target(const Box &source_box, const OutputTarget &output) {
            const double width = source_box.w;
            const double height = source_box.h;
            require(width > 0 && height > 0, "input contract mismatch: invalid synthetic source extent");
            s::Target target{.framebuffer = output.framebuffer, .texture = output.texture,
                .width = output.width, .height = output.height,
                .domain = {static_cast<float>(-source_box.x / width),
                    static_cast<float>(-source_box.y / height),
                    static_cast<float>(output.width / width), static_cast<float>(output.height / height)},
                .clear_before_render = true,
                .physical_placement = s::PhysicalPlacement{{0.F, 0.F},
                    {float(source_box.x), float(source_box.y), float(source_box.w), float(source_box.h)}}};
            return target;
        }

        PackageRender render_package(s::Instance &instance,
            const s::Source &source,
            const s::Target &target,
            const OutputTarget &output,
            Image &pixels,
            s::WindowDrawMode mode,
            std::uint64_t tick,
            std::string &error) {
            require(source.texture != 0 && source.width > 0 && source.height > 0 &&
                    source.uv == std::array<float, 4>{0.F, 0.F, 1.F, 1.F},
                "input contract mismatch: package replay must sample the full synthetic source texture");
            require(target.framebuffer == output.framebuffer && target.texture == output.texture &&
                    target.width == output.width && target.height == output.height &&
                    target.origin_x == 0 && target.origin_y == 0 && target.clips.empty() &&
                    !target.composite && !target.blur_mask && !target.private_clip,
                "input contract mismatch: package replay requires the full private RGBA8 target without compositor clips");
            output.clear();
            PackageRender counters;
            const auto before = instance.statistics();
            {
                const AllocationTrace allocations(false);
                const DrawTrace draws(
                    static_cast<GLint>(output.width), static_cast<GLint>(output.height));
                error.clear();
                if (!instance.render_window(source, target, mode, tick, error))
                    fail("input contract mismatch at tick " + std::to_string(tick) + " (" +
                        (mode == s::WindowDrawMode::Owner ? "Owner" : "Replay") + " render): " +
                        (error.empty() ? "runtime returned no diagnostic" : error));
                counters.textures = allocations.textures.size();
                counters.framebuffers = allocations.framebuffers.size();
                counters.draws = draws.draws;
                counters.solver_draws = draws.internal_draws;
                counters.grid_width = draws.internal_width;
                counters.mixed_internal_viewports = draws.mixed_internal_viewports;
                counters.grid_height = draws.internal_height;
            }
            counters.statistics = instance.statistics();
            require(counters.statistics.update_passes >= before.update_passes,
                "shader runtime update-pass counter regressed");
            counters.update_passes = counters.statistics.update_passes - before.update_passes;
            require(counters.statistics.draws >= before.draws &&
                    counters.statistics.draws - before.draws == counters.draws,
                "GPU draw counter mismatch between shader runtime and observed GLES submissions");
            read_frame(output, pixels);
            return counters;
        }

        struct FrameErrors {
            std::array<std::uint64_t, 256> histogram{};
            std::uint64_t pixels = 0, channel_error = 0, reference_nonzero_pixels = 0;
            unsigned maximum = 0;

            [[nodiscard]] double mean() const {
                return pixels ? static_cast<double>(channel_error) / (4.0 * static_cast<double>(pixels)) : 0;
            }
            [[nodiscard]] double pixel_max_mean() const {
                std::uint64_t sum = 0;
                for (std::size_t i = 0; i < histogram.size(); ++i) sum += i * histogram[i];
                return pixels ? static_cast<double>(sum) / static_cast<double>(pixels) : 0;
            }
            [[nodiscard]] bool legacy_visual_pass() const {
                return mean() <= FULL_MEAN_TOLERANCE && percentile(999, 1000) <= FULL_P99_TOLERANCE &&
                    maximum <= FULL_MAX_TOLERANCE;
            }
            [[nodiscard]] bool visual_policy_pass(bool native_reference) const {
                return maximum <= 8 && pixel_max_mean() <= .25 && fraction_above(5) <= .001 &&
                    (!native_reference || reference_nonzero_pixels != 0 || maximum == 0);
            }
            [[nodiscard]] unsigned percentile(unsigned numerator, unsigned denominator) const {
                if (!pixels) return 0;
                const std::uint64_t rank = (pixels * numerator + denominator - 1) / denominator;
                std::uint64_t seen = 0;
                for (unsigned value = 0; value < histogram.size(); ++value) {
                    seen += histogram[value];
                    if (seen >= rank) return value;
                }
                return 255;
            }
            [[nodiscard]] unsigned p95() const { return percentile(95, 100); }
            [[nodiscard]] unsigned p99() const { return percentile(99, 100); }
            [[nodiscard]] unsigned p999() const { return percentile(999, 1000); }
            [[nodiscard]] double fraction_above(unsigned threshold) const {
                std::uint64_t count = 0;
                for (unsigned i = threshold + 1; i < histogram.size(); ++i) count += histogram[i];
                return pixels ? static_cast<double>(count) / static_cast<double>(pixels) : 0;
            }
        };
        struct CaseSpanStatus {
            unsigned compared_frames = 0, legacy_failed_frames = 0, policy_failed_frames = 0;

            void add(const FrameErrors &frame, bool native_reference) {
                ++compared_frames;
                legacy_failed_frames += !frame.legacy_visual_pass();
                policy_failed_frames += !frame.visual_policy_pass(native_reference);
            }
            [[nodiscard]] bool legacy_pass() const { return legacy_failed_frames == 0; }
            [[nodiscard]] bool policy_pass() const { return policy_failed_frames == 0; }
            [[nodiscard]] std::string format() const {
                return "frame_legacy=" + std::string(legacy_pass() ? "PASS" : "FAIL") +
                    " frame_policy=" + (policy_pass() ? "PASS" : "FAIL") +
                    " legacy_failed_frames=" + std::to_string(legacy_failed_frames) +
                    " policy_failed_frames=" + std::to_string(policy_failed_frames) +
                    " compared_frames=" + std::to_string(compared_frames);
            }
        };

        void require_case_span(const CaseSpanStatus &status, bool legacy, bool policy,
            unsigned legacy_failures, unsigned policy_failures, unsigned frames) {
            require(status.legacy_pass() == legacy && status.policy_pass() == policy &&
                status.legacy_failed_frames == legacy_failures &&
                status.policy_failed_frames == policy_failures && status.compared_frames == frames,
                "visual metrics self-test: case span counts");
        }
        FrameErrors frame_errors(const Image &native, const Image &candidate, unsigned width,
            unsigned x0, unsigned y0, unsigned x1, unsigned y1);

        void require_formatted_case_span(const CaseSpanStatus &status, std::string_view expected) {
            require(status.format() == expected, "visual metrics self-test: case span formatting");
        }
        int visual_metrics_self_test() {
            const Image zero(2);
            const Image delta{{1, 2, 3, 4}, {8, 0, 0, 0}};
            const auto values = frame_errors(zero, delta, 2, 0, 0, 2, 1);
            require(values.mean() == 2.25 && values.pixel_max_mean() == 6 &&
                values.percentile(999, 1000) == 8 && values.maximum == 8 &&
                values.fraction_above(2) == 1 && values.fraction_above(5) == .5 &&
                values.fraction_above(8) == 0 && values.reference_nonzero_pixels == 0,
                "visual metrics self-test: numeric deltas");
            const auto equal = frame_errors(zero, zero, 2, 0, 0, 2, 1);
            require(equal.mean() == 0 && equal.pixel_max_mean() == 0 && equal.maximum == 0 &&
                equal.visual_policy_pass(true), "visual metrics self-test: zero");
            Image empty(100), leak(100);
            leak[0][0] = 1;
            const auto emptyLeak = frame_errors(empty, leak, 100, 0, 0, 100, 1);
            require(emptyLeak.mean() < .25 && emptyLeak.pixel_max_mean() < .25 &&
                !emptyLeak.visual_policy_pass(true) && emptyLeak.visual_policy_pass(false),
                "visual metrics self-test: empty native leak");
            empty[1][3] = 1;
            const auto nonempty = frame_errors(empty, leak, 100, 0, 0, 100, 1);
            require(nonempty.reference_nonzero_pixels == 1 && nonempty.visual_policy_pass(true) &&
                emptyLeak.reference_nonzero_pixels == 0 && !emptyLeak.visual_policy_pass(true),
                "visual metrics self-test: per-frame native empty association");

            Image reference(8), candidate(8);
            for (auto &pixel : reference) pixel = {32, 32, 32, 32};
            candidate = reference;
            CaseSpanStatus failing;
            FrameErrors aggregate;
            for (unsigned frame = 0; frame < 16; ++frame) {
                if (frame == 0)
                    for (auto &pixel : candidate) pixel = {33, 33, 33, 33};
                const auto metrics = frame_errors(reference, candidate, 8, 0, 0, 8, 1);
                if (frame == 0)
                    require(metrics.mean() == 1 && metrics.pixel_max_mean() == 1 &&
                        !metrics.legacy_visual_pass() && !metrics.visual_policy_pass(false),
                        "visual metrics self-test: one-LSB frame fails both gates");
                aggregate.pixels += metrics.pixels;
                aggregate.channel_error += metrics.channel_error;
                aggregate.maximum = std::max(aggregate.maximum, metrics.maximum);
                for (std::size_t i = 0; i < aggregate.histogram.size(); ++i)
                    aggregate.histogram[i] += metrics.histogram[i];
                failing.add(metrics, false);
                candidate = reference;
            }
            require(aggregate.pixels == 128 && aggregate.channel_error == 32 &&
                aggregate.mean() == .0625 && aggregate.pixel_max_mean() == .0625 &&
                aggregate.percentile(999, 1000) == 1 && aggregate.maximum == 1 &&
                aggregate.legacy_visual_pass() && aggregate.visual_policy_pass(false),
                "visual metrics self-test: aggregate passes despite one failed frame");
            require_case_span(failing, false, false, 1, 1, 16);
            require_formatted_case_span(failing,
                "frame_legacy=FAIL frame_policy=FAIL legacy_failed_frames=1 policy_failed_frames=1 compared_frames=16");
            CaseSpanStatus passing;
            for (unsigned frame = 0; frame < 16; ++frame)
                passing.add(frame_errors(reference, reference, 8, 0, 0, 8, 1), false);
            require_case_span(passing, true, true, 0, 0, 16);
            require_formatted_case_span(passing,
                "frame_legacy=PASS frame_policy=PASS legacy_failed_frames=0 policy_failed_frames=0 compared_frames=16");
            std::puts("visual metrics self-test PASS");
            return 0;
        }

        FrameErrors frame_errors(const Image &native, const Image &candidate, unsigned width,
            unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
            require(native.size() == candidate.size(), "RGBA8 frame extent mismatch");
            FrameErrors errors;
            for (unsigned y = y0; y < y1; ++y) {
                for (unsigned x = x0; x < x1; ++x) {
                    const auto &a = native[static_cast<std::size_t>(y) * width + x];
                    const auto &b = candidate[static_cast<std::size_t>(y) * width + x];
                    errors.reference_nonzero_pixels += a[0] != 0 || a[1] != 0 || a[2] != 0 || a[3] != 0;
                    unsigned pixel_max = 0;
                    for (std::size_t channel = 0; channel < 4; ++channel) {
                        const unsigned delta = static_cast<unsigned>(std::abs(int(a[channel]) - int(b[channel])));
                        errors.channel_error += delta;
                        pixel_max = std::max(pixel_max, delta);
                    }
                    ++errors.histogram[pixel_max];
                    errors.maximum = std::max(errors.maximum, pixel_max);
                    ++errors.pixels;
                }
            }
            return errors;
        }

        Box absolute_box(const Box &source, const Box &local) {
            return {.x = source.x + local.x, .y = source.y + local.y, .w = local.w, .h = local.h};
        }

        Box union_box(const Box &a, const Box &b) {
            const double x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
            const double x1 = std::max(a.x + a.w, b.x + b.w);
            const double y1 = std::max(a.y + a.h, b.y + b.h);
            return {.x = x0, .y = y0, .w = x1 - x0, .h = y1 - y0};
        }

        struct ComparedFrame {
            FrameErrors full, active;
            unsigned active_x0 = 0, active_y0 = 0, active_x1 = 0, active_y1 = 0;
        };

        ComparedFrame compare_frames(const Image &native, const Image &candidate,
            const Box &source, const Box &native_bounds, const Box &candidate_bounds,
            std::uint64_t tick, std::string_view label, bool &visual_parity, bool defer_visual_failure,
            double scale = 1) {
            ComparedFrame result;
            result.full = frame_errors(native, candidate, canvas_width, 0, 0, canvas_width, canvas_height);
            const Box active = physical_box(
                union_box(absolute_box(source, native_bounds), absolute_box(source, candidate_bounds)), scale);
            const int x0 = std::clamp(static_cast<int>(std::floor(active.x)), 0, static_cast<int>(canvas_width));
            const int y0 = std::clamp(static_cast<int>(std::floor(active.y)), 0, static_cast<int>(canvas_height));
            const int x1 = std::clamp(static_cast<int>(std::ceil(active.x + active.w)), 0, static_cast<int>(canvas_width));
            const int y1 = std::clamp(static_cast<int>(std::ceil(active.y + active.h)), 0, static_cast<int>(canvas_height));
            require(x1 > x0 && y1 > y0, "input contract mismatch: empty active union at tick " +
                std::to_string(tick));
            result.active_x0 = static_cast<unsigned>(x0);
            result.active_y0 = static_cast<unsigned>(y0);
            result.active_x1 = static_cast<unsigned>(x1);
            result.active_y1 = static_cast<unsigned>(y1);
            result.active = frame_errors(native, candidate, canvas_width,
                result.active_x0, result.active_y0, result.active_x1, result.active_y1);
            const auto matches = [](const FrameErrors &e, double mean_tolerance,
                                     unsigned p99_tolerance, unsigned max_tolerance) {
                return e.mean() <= mean_tolerance && e.p99() <= p99_tolerance &&
                    e.maximum <= max_tolerance;
            };
            if (!matches(result.full, FULL_MEAN_TOLERANCE, FULL_P99_TOLERANCE, FULL_MAX_TOLERANCE) ||
                !matches(result.active, ACTIVE_MEAN_TOLERANCE, ACTIVE_P99_TOLERANCE, ACTIVE_MAX_TOLERANCE)) {
                std::fprintf(stderr,
                    "RGBA8 mismatch tick=%llu label=%.*s full(mean=%.3f p99=%u max=%u) "
                    "active(mean=%.3f p99=%u max=%u)\n",
                    static_cast<unsigned long long>(tick), static_cast<int>(label.size()), label.data(),
                    result.full.mean(), result.full.p99(), result.full.maximum,
                    result.active.mean(), result.active.p99(), result.active.maximum);
                for (std::size_t pixel = 0; pixel < native.size(); ++pixel) {
                    const auto &a = native[pixel], &b = candidate[pixel];
                    const unsigned maximum = std::max({
                        static_cast<unsigned>(std::abs(int(a[0]) - int(b[0]))),
                        static_cast<unsigned>(std::abs(int(a[1]) - int(b[1]))),
                        static_cast<unsigned>(std::abs(int(a[2]) - int(b[2]))),
                        static_cast<unsigned>(std::abs(int(a[3]) - int(b[3]))),
                    });
                    if (maximum != result.full.maximum) continue;
                    std::fprintf(stderr, "max pixel (%zu,%zu) native=(%u,%u,%u,%u) package=(%u,%u,%u,%u)\n",
                        pixel % canvas_width, pixel / canvas_width,
                        unsigned(a[0]), unsigned(a[1]), unsigned(a[2]), unsigned(a[3]),
                        unsigned(b[0]), unsigned(b[1]), unsigned(b[2]), unsigned(b[3]));
                    break;
                }
                visual_parity = false;
                if (!defer_visual_failure)
                    fail("native/candidate RGBA8 error exceeded the reported inequality tolerances");
            }
            return result;
        }

        struct AlphaCoverage {
            std::uint64_t sum = 0;
            std::uint64_t nonzero = 0;
        };

        AlphaCoverage outside_source_alpha(const Image &pixels, const Box &source) {
            AlphaCoverage result;
            for (unsigned y = 0; y < canvas_height; ++y) {
                for (unsigned x = 0; x < canvas_width; ++x) {
                    if (x >= source.x && x < source.x + source.w && y >= source.y && y < source.y + source.h)
                        continue;
                    const unsigned alpha = pixels[static_cast<std::size_t>(y) * canvas_width + x][3];
                    result.sum += alpha;
                    result.nonzero += alpha != 0;
                }
            }
            return result;
        }

        void save_pair(const std::filesystem::path &directory, std::uint64_t tick,
            std::string_view label, const Image &native, const Image &candidate) {
            if (directory.empty()) return;
            std::filesystem::create_directories(directory);
            char prefix[96];
            (void)std::snprintf(prefix, sizeof prefix, "tick-%06llu-%.*s",
                static_cast<unsigned long long>(tick), static_cast<int>(label.size()), label.data());
            const auto write = [&](std::string_view suffix, const Image &image) {
                const auto path = directory / (std::string(prefix) + std::string(suffix) + ".rgba8");
                std::ofstream file(path, std::ios::binary);
                if (!file) fail("cannot write paired RGBA8 capture " + path.string());
                file.write(reinterpret_cast<const char *>(image.data()),
                    static_cast<std::streamsize>(image.size() * sizeof(Pixel)));
                if (!file) fail("short write of paired RGBA8 capture " + path.string());
            };
            write("-native", native);
            write("-candidate", candidate);
        }

        void print_errors(std::uint64_t tick, std::string_view label, const ComparedFrame &errors,
            double scale = 1) {
            std::printf("scale=%.2f tick=%llu %-14.*s full RGBA8 mean=%.6f p95=%u p99=%u p999=%u max=%u >2=%.6f >8=%.6f; "
                        "active[%u,%u..%u,%u] mean=%.6f p95=%u p99=%u p999=%u max=%u >2=%.6f >8=%.6f\n",
                scale, static_cast<unsigned long long>(tick), static_cast<int>(label.size()), label.data(),
                errors.full.mean(), errors.full.p95(), errors.full.p99(), errors.full.p999(), errors.full.maximum,
                errors.full.fraction_above(2), errors.full.fraction_above(8),
                errors.active_x0, errors.active_y0, errors.active_x1, errors.active_y1,
                errors.active.mean(), errors.active.p95(), errors.active.p99(), errors.active.p999(), errors.active.maximum,
                errors.active.fraction_above(2), errors.active.fraction_above(8));
        }

        struct TickState {
            std::uint64_t tick = 0;
            bool terminal = false;
            Box source_box{};
            SmokeFrame native_frame{};
            Box native_bounds{};
            s::WindowPose staged{};
            double native_local_elapsed = 0;
            HyprimateWindowObservationV1 observation{};
        };

        HyprimateWindowObservationV1 make_observation(std::uint64_t tick, s::Event event,
            std::uint32_t previous_event, std::uint32_t flags, double delta, double elapsed,
            const Box &box, const Box &goal, const Box &screen, const std::optional<std::pair<Box, Box>> &motion,
            std::uint64_t event_seed, const std::optional<hyprimate::EdgeFrame> &edge,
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
                if (!close(motion->first.x, motion->second.x) || !close(motion->first.y, motion->second.y))
                    wire.motion_flags |= HyprimateWindowTranslated;
                if (!close(motion->first.w, motion->second.w) || !close(motion->first.h, motion->second.h))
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

        TickState observe_project(s::Instance &instance, Smoke &native, const SmokeParams &params,
            const s::Values &values, HyprimateWindowObservationV1 wire,
            double &event_native_origin, std::string &error) {
            const std::string context = "tick " + std::to_string(wire.tick) + " event " +
                std::to_string(wire.event);
            HyprimateWindowStepResultV1 result{};
            error.clear();
            if (!instance.observe_window(wire, values, result, error))
                fail("input contract mismatch at " + context + " Observe: " +
                    (error.empty() ? "runtime returned no diagnostic" : error));

            const bool entry = (wire.flags & HyprimateWindowEventEntry) != 0;
            if (entry) event_native_origin = native.frame({wire.capture[2], wire.capture[3]}).time;
            if (entry && (wire.event == HyprimateOpen || wire.event == HyprimateClose)) {
                const bool opening = wire.event == HyprimateOpen;
                const SmokeRoute route{.edge = wire.edge == HyprimateWindowEdgeBottom,
                    .direction = {0, 1}, .reach = wire.edge_frame[0]};
                const auto &capture = opening ? wire.rest_capture : wire.capture;
                native.begin(opening ? hyprimate::Transition::Open : hyprimate::Transition::Close,
                    wire.requested_duration_s, {capture[2], capture[3]}, route);
            }
            if (!(wire.flags & HyprimateWindowDying) && !(wire.flags & HyprimateWindowMovementEnabled))
                native.stop_motion();
            if ((wire.motion_flags & HyprimateWindowMotionSample) &&
                !(wire.flags & HyprimateWindowDying) &&
                (wire.flags & HyprimateWindowMovementEnabled)) {
                const Box from = read_box(wire.motion_from_capture);
                const Box to = read_box(wire.motion_capture);
                native.drive({to.x + to.w * 0.5 - from.x - from.w * 0.5,
                    to.y + to.h * 0.5 - from.y - from.h * 0.5},
                    (wire.motion_flags & HyprimateWindowLayoutAnimated) != 0,
                    {to.w - from.w, to.h - from.h});
            }
            // The draw source is in physical pixels; the native model frame uses logical pixels.
            const Box drawSource = physical_box(read_box(wire.capture), wire.scale);
            const Vec2 size{drawSource.w / wire.scale, drawSource.h / wire.scale};
            const bool pointerDrag = !(wire.flags & HyprimateWindowDying) &&
                (wire.flags & HyprimateWindowMovementEnabled) &&
                (wire.flags & HyprimateWindowMoveHeld);
            native.advance(std::min(wire.delta_s, hyprimate::STALL_SECONDS), size, params, pointerDrag);
            const SmokeFrame frame = native.frame(size);
            const bool active = native.active();
            const auto expectedStatus = active ? HyprimateWindowDraw : HyprimateWindowComplete;
            const auto expectedAction = (entry && wire.event == static_cast<std::uint32_t>(s::Event::Open))
                ? HyprimateWindowDrive : HyprimateWindowActionNone;
            if (result.status != expectedStatus || result.action != expectedAction)
                fail("input contract mismatch at " + context + " Observe: native status/action=" +
                    std::to_string(expectedStatus) + "/" + std::to_string(expectedAction) +
                    " candidate=" + std::to_string(result.status) + "/" + std::to_string(result.action));

            TickState state{.tick = wire.tick, .terminal = !active,
                .source_box = read_box(wire.capture), .native_frame = frame,
                .native_bounds = native.bounds(size), .native_local_elapsed = frame.time - event_native_origin,
                .observation = wire};
            if (state.terminal) {
                const double intervalStart = wire.event_elapsed_s - wire.delta_s;
                const double intervalEnd = wire.event_elapsed_s;
                if (!(state.native_local_elapsed > intervalStart - TIME_TOLERANCE &&
                        state.native_local_elapsed <= intervalEnd + TIME_TOLERANCE))
                    fail("input contract mismatch at " + context +
                        " terminal native time is outside host observation interval: native=" +
                        std::to_string(state.native_local_elapsed) + " host-interval=(" +
                        std::to_string(intervalStart) + ", " + std::to_string(intervalEnd) + "]");
                return state;
            }

            auto project = wire;
            project.phase = HyprimateWindowProject;
            project.delta_s = 0;
            const s::Frame shaderFrame{.tick = wire.tick,
                .seed = wire.acquisition_seed,
                .event = static_cast<s::Event>(wire.event),
                .elapsed = static_cast<float>(wire.event_elapsed_s),
                .duration = static_cast<float>(wire.requested_duration_s),
                .width = static_cast<float>(size.x),
                .height = static_cast<float>(size.y),
                .scale = static_cast<float>(wire.scale),
                .geometry = {static_cast<float>(wire.capture[0]), static_cast<float>(wire.capture[1]),
                    static_cast<float>(wire.capture[2]), static_cast<float>(wire.capture[3])}};
            error.clear();
            if (!instance.project_window(project, shaderFrame, error))
                fail("input contract mismatch at " + context + " Project: " +
                    (error.empty() ? "runtime returned no diagnostic" : error));
            const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
            require(staged && staged->tick == wire.tick,
                "input contract mismatch at " + context + " Project: missing staged owner receipt");
            state.staged = *staged;
            compare_box(state.staged.pose.bounds, native_capture_bounds(state.native_bounds),
                "capture-local bounds", wire.tick);
            if (!close(state.staged.frame.elapsed, state.native_local_elapsed, TIME_TOLERANCE))
                fail("input contract mismatch at " + context + " capture-local time: native=" +
                    std::to_string(state.native_local_elapsed) + " candidate=" +
                    std::to_string(state.staged.frame.elapsed));
            return state;
        }

        PackageRender render_owner(s::Instance &instance,
            const s::Source &source,
            const OutputTarget &output,
            const Box &box,
            std::uint64_t tick,
            Image &pixels,
            std::string &error) {
            return render_package(instance, source, package_target(box, output), output, pixels,
                s::WindowDrawMode::Owner, tick, error);
        }

        void test_stationary_close(s::Program &program, const s::Values &values, Harness &harness) {
            constexpr int source_x = 40, source_y = 68, screen_height = 288;
            constexpr std::uint64_t seed = 7;
            constexpr Box window{source_x, source_y, TW, TH};
            constexpr Box screen{0, 0, W, screen_height};
            const auto bottom = hyprimate::resolve_edge_frame(
                window, window, screen, {}, hyprimate::Edge::Bottom, true);
            require(bottom && bottom->edge == hyprimate::Edge::Bottom,
                "stationary Close fixture did not resolve the Bottom edge");

            const Image input = source_image(TW, TH);
            harness.upload(input);
            const s::Source source{.texture = harness.texture, .width = TW, .height = TH};
            const OutputTarget output(W, screen_height);
            Image pixels;
            std::string error;
            for (const bool edge_close : {false, true}) {
                const std::string_view route = edge_close ? "Bottom" : "Inside";
                s::Instance instance;
                if (!instance.initialize(program, TW, TH, error))
                    fail("cannot initialize the stationary Smoke Close instance: " + error);
                for (std::uint64_t tick = 1; tick <= 8; ++tick) {
                    const double elapsed = tick * FRAME_SECONDS;
                    const std::uint32_t flags = HyprimateWindowDying |
                                                HyprimateWindowWorkspaceVisible |
                                                (tick == 1 ? HyprimateWindowEventEntry : 0U);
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
                    if (!instance.observe_window(wire, values, result, error))
                        fail("stationary Smoke Close Observe: " + error);
                    require(result.status == HyprimateWindowDraw,
                        "stationary Smoke Close did not draw");
                    wire.phase = HyprimateWindowProject;
                    wire.delta_s = 0;
                    const s::Frame frame{.tick = tick,
                        .seed = wire.acquisition_seed,
                        .event = s::Event::Close,
                        .elapsed = static_cast<float>(elapsed),
                        .duration = static_cast<float>(CLOSE_SECONDS),
                        .width = TW,
                        .height = TH,
                        .scale = 1,
                        .geometry = {source_x, source_y, TW, TH}};
                    if (!instance.project_window(wire, frame, error))
                        fail("stationary Smoke Close Project: " + error);
                    render_owner(instance, source, output, window, tick, pixels, error);
                    // Compare at fixed canvas positions with the original opaque source.
                    // The still-solid interior must not shift or scale as the smoke head forms.
                    constexpr int x = 105;
                    for (const int y : {40, 60, 80}) {
                        const auto expected = input[static_cast<std::size_t>(y * TW + x)];
                        const auto actual =
                            pixels[static_cast<std::size_t>((source_y + y) * W + source_x + x)];
                        if (std::abs(int(actual[0]) - int(expected[0])) > 2 ||
                            std::abs(int(actual[1]) - int(expected[1])) > 2 || actual[3] < 253)
                            fail(std::string(route) +
                                 " stationary Smoke Close shifted or faded an "
                                 "interior pixel at tick " +
                                 std::to_string(tick) + ", source y=" + std::to_string(y) +
                                 " (expected R/G " + std::to_string(expected[0]) + "/" +
                                 std::to_string(expected[1]) + ", got R/G/A " +
                                 std::to_string(actual[0]) + "/" + std::to_string(actual[1]) + "/" +
                                 std::to_string(actual[3]) + ")");
                    }
                }
            }
            require(glGetError() == GL_NO_ERROR, "GLES error after stationary Smoke Close");
        }

        void check_render_counts(const TickState &state, const NativeRender &native,
            const PackageRender &candidate, GLint &frozen_grid_width, GLint &frozen_grid_height,
            std::size_t &native_allocations, std::uint64_t &candidate_allocations,
            std::uint64_t &native_update_draws, std::uint64_t &candidate_update_passes,
            unsigned pressure_iterations) {
            const bool prime = state.native_frame.time == 0 && state.tick == 1;
            const unsigned expectedSolverDraws = prime ? 0U : 27U;
            const unsigned candidateSolverDraws = prime ? 0U : pressure_iterations + 5U;
            require(native.solver_draws == expectedSolverDraws,
                "native GPU update draw count at tick " + std::to_string(state.tick) +
                    " was " + std::to_string(native.solver_draws) + " expected " +
                    std::to_string(expectedSolverDraws));
            require(candidate.solver_draws == candidateSolverDraws,
                "candidate GPU update draw count at tick " + std::to_string(state.tick) +
                    " was " + std::to_string(candidate.solver_draws) + " expected " +
                    std::to_string(candidateSolverDraws));
            require(candidate.update_passes == candidateSolverDraws,
                "candidate GPU update-pass counter at tick " + std::to_string(state.tick) +
                    " was " + std::to_string(candidate.update_passes) + " expected " +
                    std::to_string(candidateSolverDraws));
            if (!prime && frozen_grid_width == 0) {
                require(native.grid_width > 0 && native.grid_height > 0,
                    "native first positive Project did not expose its frozen grid");
                require(native.grid_width == 320 && native.grid_height == 297 &&
                        candidate.grid_width == 320 && candidate.grid_height == 297,
                    "first positive Project did not retain the agreed 320x297 owner grid");
                frozen_grid_width = native.grid_width;
                frozen_grid_height = native.grid_height;
            }
            require(!native.mixed_internal_viewports && !candidate.mixed_internal_viewports,
                "fluid update draw sequence changed internal viewport within one owner tick");
            native_update_draws += native.solver_draws;
            candidate_update_passes += candidate.update_passes;
            if (prime) {
                require(native.textures > 0 && native.framebuffers > 0,
                    "native Prime did not allocate its first-owner field");
                require(candidate.textures > 0,
                    "candidate Prime did not allocate first-owner GPU resources");
                native_allocations += native.textures + native.framebuffers;
                candidate_allocations += candidate.statistics.allocations;
            } else {
                require(native.textures == 0 && native.framebuffers == 0,
                    "native field reallocated after Prime");
                require(candidate.textures == 0 && candidate.framebuffers == 0,
                    "candidate reallocated GPU objects after Prime");
                require(native.grid_width == frozen_grid_width && native.grid_height == frozen_grid_height,
                    "native first-owner grid changed after Prime");
                require(candidate.grid_width == frozen_grid_width && candidate.grid_height == frozen_grid_height,
                    "candidate first-owner grid changed after Prime");
            }
        }

        struct Worst {
            double mean = 0;
            unsigned p99 = 0, maximum = 0;
            std::uint64_t tick = 0;
        };

        void update_worst(Worst &worst, const FrameErrors &errors, std::uint64_t tick) {
            if (errors.mean() > worst.mean) {
                worst.mean = errors.mean();
                worst.tick = tick;
            }
            worst.p99 = std::max(worst.p99, errors.p99());
            worst.maximum = std::max(worst.maximum, errors.maximum);
        }

        void compare_and_capture(const TickState &state, std::string_view label,
            const Image &native, const Image &candidate, const std::filesystem::path &capture,
            Worst &full_worst, Worst &active_worst, bool print,
            bool &visual_parity, bool defer_visual_failure) {
            if (print) save_pair(capture, state.tick, label, native, candidate);
            const ComparedFrame errors = compare_frames(native, candidate, state.source_box,
                native_capture_bounds(state.native_bounds), read_box(state.staged.pose.bounds), state.tick, label,
                visual_parity, defer_visual_failure, state.observation.scale);
            print_errors(state.tick, label, errors, state.observation.scale);
            update_worst(full_worst, errors.full, state.tick);
            update_worst(active_worst, errors.active, state.tick);
        }
        // Each control receives the same inputs as exactly one owner, but is
        // advanced separately. Comparing against it also catches shared GPU state.
        void run_owner_isolation(s::Program &program, const s::Values &values,
            const SmokeParams &params, unsigned count, unsigned pressure_iterations) {
            constexpr unsigned widthValue = 128, heightValue = 96;
            struct Owner {
                s::Instance instance, control;
                Smoke native, control_native;
                double origin = 0, control_origin = 0;
                GLuint texture = 0;
                Box box{};
                TickState committed{}, staged{};
                Image pixels, prime_pixels;
                ~Owner() {
                    instance.release();
                    control.release();
                    if (texture) glDeleteTextures(1, &texture);
                }
            };
            std::vector<std::unique_ptr<Owner>> owners;
            OutputTarget output(widthValue, heightValue);
            std::string error;
            const Box screen{.x = 0, .y = 0, .w = widthValue, .h = heightValue};
            const auto source = [](const Owner &owner) {
                return s::Source{.texture = owner.texture, .width = unsigned(owner.box.w),
                    .height = unsigned(owner.box.h), .uv = {0.F, 0.F, 1.F, 1.F}};
            };
            const auto initialize = [&](s::Instance &instance, const Box &box) {
                error.clear();
                if (!instance.initialize(program, unsigned(box.w), unsigned(box.h), error))
                    fail("owner isolation initialization failed: " + error);
            };
            const auto observe = [&](Owner &owner, s::Instance &instance, Smoke &native,
                                     double &origin, unsigned id, unsigned sample) {
                Box previous = owner.box;
                previous.x -= 3 + id;
                auto wire = make_observation(sample + 1, s::Event::Move,
                    HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                    HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                        HyprimateWindowWorkspaceVisible |
                        (sample == 0 ? HyprimateWindowEventEntry : 0),
                    sample == 0 ? 0 : FRAME_SECONDS, sample * FRAME_SECONDS,
                    owner.box, owner.box, screen, std::pair{previous, owner.box},
                    200 + id, std::nullopt);
                wire.acquisition_seed = 100 + id;
                auto state = observe_project(instance, native, params, values, wire, origin, error);
                require(!state.terminal, "owner isolation Move became terminal");
                return state;
            };
            const auto draw = [&](Owner &owner, s::Instance &instance, const TickState &state,
                                  s::WindowDrawMode mode, Image &pixels) {
                return render_package(instance, source(owner), package_target(state.source_box, output),
                    output, pixels, mode, state.tick, error);
            };
            const auto checkReceipts = [](const Owner &owner) {
                const auto *committed = owner.instance.window_pose(s::WindowPoseSelection::Committed);
                const auto *staged = owner.instance.window_pose(s::WindowPoseSelection::Staged);
                require(committed && committed->tick == owner.committed.tick &&
                        staged && staged->tick == owner.staged.tick,
                    "owner isolation changed committed or staged receipt");
            };
            for (unsigned id = 0; id < count; ++id) {
                auto owner = std::make_unique<Owner>();
                owner->box = {.x = double(12 + id * 3), .y = double(16 + id * 2),
                    .w = double(40 + id * 2), .h = double(32 + id)};
                owner->native.seed(100 + id);
                owner->control_native.seed(100 + id);
                glGenTextures(1, &owner->texture);
                glBindTexture(GL_TEXTURE_2D, owner->texture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                Image image = source_image(int(owner->box.w), int(owner->box.h));
                for (auto &pixel : image) {
                    pixel[0] = static_cast<unsigned char>((unsigned(pixel[0]) + id * 23) % 256);
                    pixel[2] = static_cast<unsigned char>((unsigned(pixel[2]) + id * 19) % 256);
                }
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, int(owner->box.w), int(owner->box.h),
                    0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
                initialize(owner->instance, owner->box);
                initialize(owner->control, owner->box);
                owners.push_back(std::move(owner));
            }
            // Owners and their controls run in opposite orders, with genuine
            // Owner renders publishing each independent GPU receipt.
            for (unsigned sample = 0; sample < 2; ++sample) {
                for (unsigned id = 0; id < count; ++id) {
                    auto &owner = *owners[id];
                    owner.committed = observe(owner, owner.instance, owner.native, owner.origin, id, sample);
                    Image pixels;
                    const auto result = draw(owner, owner.instance, owner.committed,
                        s::WindowDrawMode::Owner, pixels);
                    require(result.update_passes == (sample ? pressure_iterations + 5 : 0) &&
                            owner.instance.window_pose(s::WindowPoseSelection::Committed) &&
                            owner.instance.window_pose(s::WindowPoseSelection::Committed)->tick == sample + 1,
                        "owner isolation failed to promote a real Owner render");
                    owner.pixels = std::move(pixels);
                    if (sample == 0) owner.prime_pixels = owner.pixels;
                }
                for (unsigned index = count; index-- > 0;) {
                    auto &owner = *owners[index];
                    const auto state = observe(owner, owner.control, owner.control_native,
                        owner.control_origin, index, sample);
                    Image pixels;
                    const auto result = draw(owner, owner.control, state, s::WindowDrawMode::Owner, pixels);
                    require(result.update_passes == (sample ? pressure_iterations + 5 : 0) &&
                            pixels == owner.pixels,
                        "owner isolation differs from its independent control");
                }
            }
            for (unsigned id = count; id-- > 0;) {
                auto &owner = *owners[id];
                owner.staged = observe(owner, owner.instance, owner.native, owner.origin, id, 2);
                checkReceipts(owner);
            }
            const auto replay = [&](Owner &owner) {
                checkReceipts(owner);
                const auto before = owner.instance.statistics();
                Image pixels;
                const auto result = draw(owner, owner.instance, owner.committed,
                    s::WindowDrawMode::Replay, pixels);
                require(pixels == owner.pixels && result.draws == 1 && result.solver_draws == 0 &&
                        result.update_passes == 0 && result.textures == 0 && result.framebuffers == 0 &&
                        result.statistics.draws == before.draws + 1 &&
                        result.statistics.update_passes == before.update_passes &&
                        result.statistics.allocations == before.allocations &&
                        result.statistics.allocated_bytes == before.allocated_bytes &&
                        result.statistics.upload_bytes == before.upload_bytes &&
                        result.statistics.copy_bytes == before.copy_bytes,
                    "owner isolation Replay changed pixels or accounting");
                checkReceipts(owner);
            };
            for (unsigned id = count; id-- > 0;) replay(*owners[id]);
            std::vector<s::Statistics> before_release;
            for (unsigned id = 1; id < count; ++id)
                before_release.push_back(owners[id]->instance.statistics());
            owners[0]->instance.release();
            require(!owners[0]->instance.window_pose(s::WindowPoseSelection::Committed) &&
                    !owners[0]->instance.window_pose(s::WindowPoseSelection::Staged) &&
                    owners[0]->instance.statistics().allocated_bytes == 0,
                "released owner retained receipts or allocation accounting");
            for (unsigned id = 1; id < count; ++id) {
                const auto &before = before_release[id - 1];
                const auto &after = owners[id]->instance.statistics();
                require(after.draws == before.draws && after.update_passes == before.update_passes &&
                        after.allocations == before.allocations && after.allocated_bytes == before.allocated_bytes &&
                        after.upload_bytes == before.upload_bytes && after.copy_bytes == before.copy_bytes,
                    "releasing an owner changed another owner's accounting");
                replay(*owners[id]);
            }

            // Reuse the released owner's input, but compare two fresh stores,
            // not the released owner's old pixels.
            auto &first = *owners[0];
            // Its control has completed all comparisons; retire it before
            // allocating two fresh stores so the eight-owner case stays within
            // the runtime's sixteen-live-instance limit.
            first.control.release();
            require(first.control.statistics().allocated_bytes == 0,
                "released owner control retained allocation accounting");
            s::Instance fresh, fresh_control;
            initialize(fresh, first.box);
            initialize(fresh_control, first.box);
            require(!fresh.window_pose(s::WindowPoseSelection::Committed) &&
                    !fresh.window_pose(s::WindowPoseSelection::Staged),
                "fresh owner inherited a receipt");
            Smoke fresh_native, control_native;
            fresh_native.seed(100);
            control_native.seed(100);
            double fresh_origin = 0, control_origin = 0;
            const auto freshState = observe(first, fresh, fresh_native, fresh_origin, 0, 0);
            const auto controlState = observe(first, fresh_control, control_native, control_origin, 0, 0);
            Image fresh_pixels, control_pixels;
            const auto freshCounts = draw(first, fresh, freshState, s::WindowDrawMode::Owner, fresh_pixels);
            const auto controlCounts = draw(first, fresh_control, controlState,
                s::WindowDrawMode::Owner, control_pixels);
            require(freshCounts.update_passes == 0 && controlCounts.update_passes == 0 &&
                    fresh_pixels == control_pixels && fresh_pixels == first.prime_pixels,
                "fresh owner inherited a ghost field");
            fresh.release();
            fresh_control.release();
            for (auto &owner : owners) {
                owner->instance.release();
                owner->control.release();
                require(owner->instance.statistics().allocated_bytes == 0 &&
                        owner->control.statistics().allocated_bytes == 0,
                    "owner isolation cleanup retained allocation accounting");
            }
            owners.clear();
            require(glGetError() == GL_NO_ERROR, "GLES error after owner isolation cleanup");
            std::printf("Owner isolation: %u independent owners and controls passed\n", count);
        }

        int run(int argc, char *const *argv, Harness &harness, const SSmokePrograms &programs) try {
            std::filesystem::path package_path, capture_dir, timing_path;
            if (const char *capture = std::getenv("SMOKE_CAPTURE_DIR"); capture != nullptr)
                capture_dir = capture;
            bool require_es30 = false, require_nvidia = false, workspace_capture = false;
            bool owner_isolation = false, stationary_close = false;
            bool skip_timing = false;
            std::optional<unsigned> owner_count;
            std::optional<double> requested_scale;
            std::optional<unsigned> experimental_pressure_iterations;
            for (int i = 1; i < argc; ++i) {
                const std::string_view arg(argv[i]);
                if (arg == "--package" && i + 1 < argc)
                    package_path = argv[++i];
                else if (arg == "--require-es30")
                    require_es30 = true;
                else if ((arg == "--render-node" || arg == "--require-pci") && i + 1 < argc)
                    ++i;
                else if (arg == "--require-nvidia")
                    require_nvidia = true;
                else if (arg == "--workspace-capture")
                    workspace_capture = true;
                else if (arg == "--owner-isolation")
                    owner_isolation = true;
                else if (arg == "--stationary-close")
                    stationary_close = true;
                else if (arg == "--timing-json" && i + 1 < argc) {
                    require(timing_path.empty(), "--timing-json specified more than once");
                    timing_path = argv[++i];
                    require(!timing_path.empty() && !std::string_view(argv[i]).starts_with("--"),
                        "--timing-json requires a nonempty file path");
                } else if (arg == "--skip-timing") {
                    require(!skip_timing, "--skip-timing specified more than once");
                    skip_timing = true;
                } else if (arg == "--scale" && i + 1 < argc) {
                    const std::string_view value(argv[++i]);
                    require(!requested_scale && (value == "0.75" || value == "1" || value == "1.5"),
                        "scale must be specified once as 0.75, 1, or 1.5");
                    requested_scale = value == "0.75" ? 0.75 : value == "1.5" ? 1.5 : 1.0;
                } else if (arg == "--owners" && i + 1 < argc) {
                    const std::string_view value(argv[++i]);
                    unsigned count = 0;
                    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), count);
                    require(!owner_count && ec == std::errc{} && end == value.data() + value.size() &&
                            (count == 2 || count == 4 || count == 8),
                        "owners must be specified once as 2, 4, or 8");
                    owner_count = count;
                } else if (arg == "--capture-dir" && i + 1 < argc)
                    capture_dir = argv[++i];
                else if (arg == "--experimental-pressure-iterations" && i + 1 < argc) {
                    const std::string_view value(argv[++i]);
                    unsigned iterations = 0;
                    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), iterations);
                    require(ec == std::errc{} && end == value.data() + value.size() &&
                            iterations > 0 && iterations <= 22,
                        "experimental pressure iterations must be an integer from 1 to 22");
                    require(!experimental_pressure_iterations,
                        "experimental pressure iterations specified more than once");
                    experimental_pressure_iterations = iterations;
                }
                else {
                    std::fprintf(stderr,
                        "usage: %s --package <absolute-effect.json> [--scale 0.75|1|1.5] [--require-es30|--require-nvidia --render-node /dev/dri/renderDNN --require-pci BDF] [--capture-dir DIR] [--experimental-pressure-iterations N] [--workspace-capture [--timing-json FILE] [--skip-timing]] [--owner-isolation --owners 2|4|8] [--stationary-close]\n",
                        argv[0]);
                    return 2;
                }
            }
            if (package_path.empty() || !package_path.is_absolute()) {
                std::fprintf(stderr, "usage: %s --package <absolute-effect.json> [--scale 0.75|1|1.5] [--require-es30|--require-nvidia --render-node /dev/dri/renderDNN --require-pci BDF] [--capture-dir DIR] [--experimental-pressure-iterations N] [--workspace-capture [--timing-json FILE] [--skip-timing]] [--owner-isolation --owners 2|4|8] [--stationary-close]\n",
                    argv[0]);
                return 2;
            }
            require(owner_isolation == owner_count.has_value(),
                "--owner-isolation and --owners 2|4|8 must be specified together");
            require(!owner_isolation || !workspace_capture,
                "owner isolation and workspace capture are separate modes");
            require(
                !stationary_close || (!owner_isolation && !workspace_capture && !requested_scale),
                "--stationary-close is a separate scale-1 replay");
            require((timing_path.empty() && !skip_timing) || workspace_capture,
                "--timing-json and --skip-timing require --workspace-capture");
            require(!requested_scale || (!owner_isolation && !workspace_capture),
                "--scale is only supported for ordinary lifecycle replay");
            const double scale = requested_scale.value_or(1.0);
            canvas_width = static_cast<unsigned>(1024 * scale);
            canvas_height = static_cast<unsigned>(512 * scale);
            if (!owner_isolation && !workspace_capture && !stationary_close)
                std::printf(
                    "Lifecycle scale=%.2f physical target=%ux%u initial source=%ux%u resize "
                    "source=%ux%u\n",
                    scale,
                    canvas_width,
                    canvas_height,
                    unsigned(160 * scale),
                    unsigned(120 * scale),
                    unsigned(192 * scale),
                    unsigned(96 * scale));
            require(!(require_es30 && require_nvidia), "choose only one GLES backend requirement");
            const unsigned pressureIterations = experimental_pressure_iterations.value_or(22);
            // Fractional runs report every lifecycle phase even when a visual limit is exceeded;
            // the existing limits still determine the final result.
            const bool deferVisualFailure = experimental_pressure_iterations.has_value() || scale != 1;
            bool visual_parity = true;
            require(std::ranges::all_of(programs.ids, [](GLuint id) { return id != 0; }),
                "native Smoke fixture programs are incomplete");
            require(std::filesystem::exists(package_path),
                "input contract mismatch: effect.json does not exist: " + package_path.string());
            GLint major = 0, minor = 0;
            glGetIntegerv(GL_MAJOR_VERSION, &major);
            glGetIntegerv(GL_MINOR_VERSION, &minor);
            if (require_es30 && (major != 3 || minor != 0)) {
                std::fprintf(stderr, "SKIP: comparator requires an actual GLES 3.0 context\n");
                return 77;
            }
            const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
            const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
            require(renderer && version, "missing GL renderer/version");
            if (workspace_capture && require_es30)
                require(std::string_view(renderer).find("llvmpipe") != std::string_view::npos,
                    "Mesa llvmpipe with actual GLES 3.0 required");
            if (require_nvidia)
                require(major == 3 && minor == 2 && std::string_view(renderer).find("NVIDIA") != std::string_view::npos,
                    "NVIDIA with actual GLES 3.2 required");
            std::fprintf(stderr, "%s | %s\n", version, renderer);

            auto loaded = s::load_package(package_path.string());
            if (!loaded) fail("cannot load staged Smoke package: " + loaded.error());
            validate_package_contract(*loaded, pressureIterations);
            auto values = s::parameter_values(*loaded);
            if (!values) fail("cannot read Smoke package defaults: " + values.error());
            const bool captureProjection = loaded->window_lifecycle->capture_projection.has_value();
            require(timing_path.empty() || skip_timing || captureProjection,
                "--timing-json requires private capture projection; Replay is not private capture");
            const SmokeParams params = movement_parameters(*loaded, *values);
            s::Program program;
            std::string error;
            error.clear();
            if (!program.initialize_window(std::move(*loaded), *values, error, eglGetProcAddress))
                fail("cannot initialize raw GLES Smoke package: " +
                    (error.empty() ? "runtime returned no diagnostic" : error));
            if (stationary_close) {
                test_stationary_close(program, *values, harness);
                program.release();
                return 0;
            }
            if (owner_isolation) {
                run_owner_isolation(program, *values, params, *owner_count, pressureIterations);
                program.release();
                return 0;
            }
            s::Instance instance;
            error.clear();
            if (!instance.initialize(program, unsigned(160 * scale), unsigned(120 * scale), error))
                fail("cannot initialize Smoke package instance: " +
                    (error.empty() ? "runtime returned no diagnostic" : error));

            glBindTexture(GL_TEXTURE_2D, harness.texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            constexpr unsigned initialWidth = 160, initialHeight = 120;
            harness.upload(source_image(unsigned(initialWidth * scale), unsigned(initialHeight * scale)),
                unsigned(initialWidth * scale), unsigned(initialHeight * scale));
            OutputTarget native_output(canvas_width, canvas_height);
            OutputTarget candidate_output(canvas_width, canvas_height);
            CSmokeField native_field;
            const hyprimate::ScopeExit releaseField{
                [&]() noexcept { native_field.release(); }};

            Smoke native;
            native.seed(ACQUISITION_SEED);
            double event_native_origin = 0;
            Box source_box{.x = 260, .y = 196, .w = initialWidth, .h = initialHeight};
            const Box screen{.x = 0, .y = 0, .w = canvas_width / scale, .h = canvas_height / scale};
            std::uint64_t tick = 0;
            double move_elapsed = 0, resize_elapsed = 0, close_elapsed = 0;
            std::optional<TickState> last_owner;
            Image native_pixels, candidate_pixels, last_native_pixels, last_candidate_pixels;
            Worst full_worst, active_worst;
            std::size_t native_allocations = 0;
            std::uint64_t candidate_allocations = 0;
            GLint grid_width = 0, grid_height = 0;
            std::uint64_t native_update_draws = 0, candidate_update_passes = 0;
            unsigned observed_updates = 0;

            const auto sourceFor = [&](const Box &box) {
                return s::Source{.texture = harness.texture,
                    .width = static_cast<unsigned>(box.w * scale), .height = static_cast<unsigned>(box.h * scale),
                    .uv = {0.F, 0.F, 1.F, 1.F}};
            };
            const auto targetFor = [&](const Box &box) {
                return SSmokeTarget{.origin = {0, 0}, .source_pos = {box.x * scale, box.y * scale},
                    .source_size = {box.w * scale, box.h * scale}};
            };
            std::vector<CaptureRecord> capture_records;
            const bool timingEnabled = !timing_path.empty() && !skip_timing;
            const unsigned trajectories = timingEnabled ? 8 : 1;
            for (unsigned pair = 0; pair < (workspace_capture ? trajectories : 0); ++pair) {
                if (pair) {
                    instance.release();
                    error.clear();
                    if (!instance.initialize(program, initialWidth, initialHeight, error))
                        fail("cannot initialize independent timing instance: " + error);
                    native_field.release();
                    native = Smoke{};
                    native.seed(ACQUISITION_SEED);
                    event_native_origin = 0;
                    source_box = {.x = 260, .y = 196, .w = initialWidth, .h = initialHeight};
                    tick = 0;
                    move_elapsed = 0;
                    grid_width = grid_height = 0;
                    native_allocations = 0;
                    candidate_allocations = native_update_draws = candidate_update_passes = 0;
                }
            if (workspace_capture) {
                std::printf("Workspace capture material/runtime diagnostic only: no compositor eligibility, "
                            "protected-content, or wall-clock synchronization claim.\n");
                CSmokeField capture_field;
                const hyprimate::ScopeExit releaseCapture{
                    [&]() noexcept { capture_field.release(); }};
                OutputTarget capture_native_output(canvas_width, canvas_height);
                OutputTarget capture_package_output(canvas_width, canvas_height);
                Image capture_native, capture_package, previous_native, previous_package;
                const auto observeMove = [&](bool entry) {
                    const Box previous = source_box;
                    source_box.x += 12;
                    const double delta = entry ? 0 : FRAME_SECONDS;
                    move_elapsed += delta;
                    const auto wire = make_observation(++tick, s::Event::Move,
                        HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                        HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                            HyprimateWindowWorkspaceVisible | (entry ? HyprimateWindowEventEntry : 0),
                        delta, move_elapsed, source_box, source_box, screen,
                        std::pair{previous, source_box}, ACQUISITION_SEED + 1, std::nullopt);
                    return observe_project(instance, native, params, *values, wire, event_native_origin, error);
                };
                const auto own = [&](const TickState &state) {
                    require(!state.terminal, "workspace Move became terminal");
                    const auto n = render_native(harness, native_field, state.native_frame,
                        targetFor(state.source_box), native_output, native_pixels, true);
                    const auto p = render_owner(instance, sourceFor(state.source_box), candidate_output,
                        state.source_box, state.tick, candidate_pixels, error);
                    check_render_counts(state, n, p, grid_width, grid_height, native_allocations,
                        candidate_allocations, native_update_draws, candidate_update_passes, pressureIterations);
                };
                TickState owner;
                for (unsigned sample = 0; sample < 30; ++sample) {
                    owner = observeMove(sample == 0);
                    own(owner);
                }
                const auto liveNativeAlpha = outside_source_alpha(native_pixels, owner.source_box);
                const auto livePackageAlpha = outside_source_alpha(candidate_pixels, owner.source_box);
                require(liveNativeAlpha.sum > 1000 && livePackageAlpha.sum > 1000,
                    "workspace diagnostic requires a visible mature Move wake");
                const auto projectCapture = [&](const TickState &current, CaptureTiming *timing = nullptr) {
                    const auto *model = instance.capture_model_observation();
                    require(model && model->tick == current.tick,
                        "workspace capture did not retain the current observed model");
                    auto observation = *model;
                    observation.phase = HyprimateWindowProject;
                    observation.delta_s = 0;
                    put_box(observation.capture, current.source_box);
                    const s::Frame frame{.tick = observation.tick, .seed = observation.acquisition_seed,
                        .event = static_cast<s::Event>(observation.event),
                        .elapsed = static_cast<float>(observation.event_elapsed_s),
                        .duration = static_cast<float>(observation.requested_duration_s),
                        .width = static_cast<float>(current.source_box.w / observation.scale),
                        .height = static_cast<float>(current.source_box.h / observation.scale),
                        .scale = static_cast<float>(observation.scale),
                        .geometry = {static_cast<float>(current.source_box.x),
                            static_cast<float>(current.source_box.y), static_cast<float>(current.source_box.w),
                            static_cast<float>(current.source_box.h)}};
                    error.clear();
                    std::optional<CaptureClock> clock;
                    if (timing) clock.emplace(false);
                    const bool projected = instance.project_capture(observation, frame, error);
                    if (timing) *timing = clock->finish(false);
                    if (!projected) fail("workspace capture Project failed: " + error);
                    const auto *pose = instance.capture_pose();
                    require(pose && pose->tick == current.tick, "workspace capture missing private pose");
                    compare_box(pose->pose.bounds, native_capture_bounds(current.native_bounds),
                        "workspace capture-local bounds", current.tick);
                    require(close(pose->frame.elapsed, current.native_local_elapsed, TIME_TOLERANCE),
                        "workspace capture projected the wrong model time");
                    return *pose;
                };
                const auto drawCapture = [&](const TickState &current, Image &pixels,
                                              CaptureTiming *timing = nullptr) {
                    std::optional<CaptureClock> clock;
                    if (timing) clock.emplace(true);
                    capture_package_output.clear();
                    PackageRender counters;
                    {
                        const AllocationTrace allocations(false);
                        const DrawTrace draws(static_cast<GLint>(capture_package_output.width),
                            static_cast<GLint>(capture_package_output.height));
                        error.clear();
                        if (!instance.render_capture(sourceFor(current.source_box),
                                package_target(current.source_box, capture_package_output), error))
                            fail("workspace capture render failed: " + error);
                        counters.textures = allocations.textures.size();
                        counters.framebuffers = allocations.framebuffers.size();
                        counters.draws = draws.draws;
                        counters.solver_draws = draws.internal_draws;
                    }
                    if (timing) *timing = clock->finish(true);
                    read_frame(capture_package_output, pixels);
                    return counters;
                };
                const auto capture = [&](const TickState &current, const TickState &committed,
                                         std::string_view label, unsigned expected_native_steps) {
                    Image before_native, before_package, after_native, after_package;
                    const auto liveN = render_native(harness, native_field, committed.native_frame,
                        targetFor(committed.source_box), native_output, before_native, false);
                    const auto liveP = render_package(instance, sourceFor(committed.source_box),
                        package_target(committed.source_box, candidate_output), candidate_output, before_package,
                        s::WindowDrawMode::Replay, committed.tick, error);
                    require(liveN.solver_draws == 0 && liveP.solver_draws == 0 && liveP.update_passes == 0,
                        "live snapshot unexpectedly advanced a solver");
                    const auto stats = instance.statistics();
                    const auto *staged = instance.window_pose(s::WindowPoseSelection::Staged);
                    const auto *published = instance.window_pose(s::WindowPoseSelection::Committed);
                    require(published && published->tick == committed.tick &&
                            (current.tick == committed.tick ? !staged : staged && staged->tick == current.tick),
                        "workspace capture started with unexpected receipts");
                    CaptureRecord record{.pair = pair, .current_tick = current.tick,
                        .committed_tick = committed.tick, .label = label};
                    NativeRender n;
                    PackageRender p;
                    auto capture_bounds = read_box(committed.staged.pose.bounds);
                    const auto nativeCapture = [&] {
                        n = render_native(harness, capture_field, current.native_frame,
                            targetFor(current.source_box), capture_native_output, capture_native, true,
                            timingEnabled ? &record.native : nullptr);
                    };
                    const auto privateCapture = [&] {
                        const auto pose = projectCapture(current, timingEnabled ? &record.project : nullptr);
                        capture_bounds = read_box(pose.pose.bounds);
                        p = drawCapture(current, capture_package, timingEnabled ? &record.package : nullptr);
                    };
                    if (captureProjection && timingEnabled && pair % 2) {
                        privateCapture();
                        nativeCapture();
                    } else {
                        nativeCapture();
                        if (captureProjection) privateCapture();
                    }
                    if (captureProjection) {
                        const unsigned expectedSteps = expected_native_steps ? pressureIterations + 5 : 0;
                        require(n.solver_draws == expected_native_steps && p.solver_draws == expectedSteps,
                            "workspace private capture used an unexpected solver schedule");
                        const auto afterCapture = instance.statistics();
                        require(afterCapture.draws == stats.draws &&
                                afterCapture.update_passes == stats.update_passes &&
                                afterCapture.allocations == stats.allocations &&
                                afterCapture.allocated_bytes == stats.allocated_bytes &&
                                afterCapture.upload_bytes == stats.upload_bytes &&
                                afterCapture.copy_bytes == stats.copy_bytes,
                            "workspace private capture changed live runtime counters");
                    } else {
                        const auto p = render_package(instance, sourceFor(current.source_box),
                            package_target(current.source_box, capture_package_output), capture_package_output,
                            capture_package, s::WindowDrawMode::Replay, committed.tick, error);
                        const auto afterCapture = instance.statistics();
                        require(n.solver_draws == expected_native_steps && p.solver_draws == 0 &&
                                p.update_passes == 0 && p.draws == 1 && p.textures == 0 && p.framebuffers == 0 &&
                                afterCapture.draws == stats.draws + 1 &&
                                afterCapture.update_passes == stats.update_passes &&
                                afterCapture.allocations == stats.allocations &&
                                afterCapture.allocated_bytes == stats.allocated_bytes &&
                                afterCapture.upload_bytes == stats.upload_bytes &&
                                afterCapture.copy_bytes == stats.copy_bytes,
                            "workspace replay changed package state counters or used an unexpected solver schedule");
                    }
                    const auto *after_staged = instance.window_pose(s::WindowPoseSelection::Staged);
                    require((current.tick == committed.tick ? !after_staged :
                                after_staged && after_staged->tick == current.tick) &&
                            instance.window_pose(s::WindowPoseSelection::Committed) &&
                            instance.window_pose(s::WindowPoseSelection::Committed)->tick == committed.tick,
                        "workspace capture changed staged or committed receipt");
                    const auto afterN = render_native(harness, native_field, committed.native_frame,
                        targetFor(committed.source_box), native_output, after_native, false);
                    const auto afterP = render_package(instance, sourceFor(committed.source_box),
                        package_target(committed.source_box, candidate_output), candidate_output, after_package,
                        s::WindowDrawMode::Replay, committed.tick, error);
                    require(afterN.solver_draws == 0 && afterP.solver_draws == 0 &&
                            afterP.update_passes == 0 && before_native == after_native &&
                            before_package == after_package,
                        "workspace capture changed the live owner pixels or solver state");
                    const auto errors = compare_frames(capture_native, capture_package, current.source_box,
                        native_capture_bounds(current.native_bounds), capture_bounds,
                        current.tick, label, visual_parity, true);
                    const auto report = [](const char *region, const FrameErrors &e) {
                        std::printf(" %s max=%u mean=%.6f p999=%u fraction>2=%.6f fraction>8=%.6f",
                            region, e.maximum, e.mean(), e.p999(), e.fraction_above(2), e.fraction_above(8));
                    };
                    std::printf("workspace %.*s tick=%llu committed=%llu", int(label.size()), label.data(),
                        static_cast<unsigned long long>(current.tick), static_cast<unsigned long long>(committed.tick));
                    report("full", errors.full);
                    report("active", errors.active);
                    const auto a = outside_source_alpha(capture_native, current.source_box);
                    const auto b = outside_source_alpha(capture_package, current.source_box);
                    std::printf(" exterior-alpha native(sum=%llu nonzero=%llu) package(sum=%llu nonzero=%llu)\n",
                        static_cast<unsigned long long>(a.sum), static_cast<unsigned long long>(a.nonzero),
                        static_cast<unsigned long long>(b.sum), static_cast<unsigned long long>(b.nonzero));
                    save_pair(capture_dir, current.tick, label, capture_native, capture_package);
                    if (timingEnabled) capture_records.push_back(std::move(record));
                };
                capture(owner, owner, "workspace-first", 0);
                previous_native = capture_native;
                previous_package = capture_package;
                capture(owner, owner, "workspace-repeat", 0);
                require(capture_native == previous_native && capture_package == previous_package,
                    "same-frame workspace capture was not repeatable");
                owner = observeMove(false);
                own(owner);
                capture(owner, owner, "workspace-next", 27);
                const auto staged = observeMove(false);
                require(!staged.terminal, "workspace staged Move became terminal");
                capture(staged, owner, "workspace-staged", 27);
                if (captureProjection) {
                    Image before_failure, after_failure;
                    (void)render_package(instance, sourceFor(owner.source_box),
                        package_target(owner.source_box, candidate_output), candidate_output, before_failure,
                        s::WindowDrawMode::Replay, owner.tick, error);
                    // A rejected raster must discard even a successfully projected private lane.
                    (void)projectCapture(staged);
                    auto invalid_source = sourceFor(staged.source_box);
                    invalid_source.texture = 0;
                    error.clear();
                    require(!instance.render_capture(invalid_source,
                            package_target(staged.source_box, capture_package_output), error),
                        "workspace capture accepted an invalid source");
                    require(instance.window_pose(s::WindowPoseSelection::Staged) &&
                            instance.window_pose(s::WindowPoseSelection::Staged)->tick == staged.tick &&
                            instance.window_pose(s::WindowPoseSelection::Committed) &&
                            instance.window_pose(s::WindowPoseSelection::Committed)->tick == owner.tick &&
                            instance.capture_model_observation() &&
                            instance.capture_model_observation()->tick == staged.tick,
                        "failed workspace capture changed live receipts or observed model");
                    (void)render_package(instance, sourceFor(owner.source_box),
                        package_target(owner.source_box, candidate_output), candidate_output, after_failure,
                        s::WindowDrawMode::Replay, owner.tick, error);
                    require(before_failure == after_failure,
                        "failed workspace capture changed the live field");
                    capture_field.release();
                    capture(staged, owner, "workspace-retry", 0);
                    instance.discard_capture();
                    own(staged);
                    require(instance.window_pose(s::WindowPoseSelection::Committed) &&
                            instance.window_pose(s::WindowPoseSelection::Committed)->tick == staged.tick,
                        "workspace capture consumed or poisoned the pending owner frame");
                }
                require(glGetError() == GL_NO_ERROR, "GLES error after workspace capture diagnostic");
                std::printf("Workspace capture visual gate: %s (material/runtime only).\n",
                    visual_parity ? "PASS" : "FAIL");
            }
            }
            if (workspace_capture) {
                if (!timing_path.empty()) {
                    std::ofstream out(timing_path);
                    require(bool(out), "cannot open timing JSON: " + timing_path.string());
                    out.precision(17);
                    out << "{\"schema\":\"smoke-workspace-capture-timing-v1\",\"timing_skipped\":"
                        << (skip_timing ? "true" : "false")
                        << ",\"trajectories\":" << trajectories
                        << ",\"renderer\":";
                    write_json_string(out, renderer);
                    out << ",\"gl_version\":";
                    write_json_string(out, version);
                    out << ",\"canvas\":{\"width\":" << canvas_width << ",\"height\":" << canvas_height
                        << "},\"source\":{\"width\":" << initialWidth << ",\"height\":" << initialHeight
                        << "},\"pressure_iterations\":" << pressureIterations
                        << ",\"private_capture\":" << (captureProjection ? "true" : "false")
                        << ",\"order\":" << (timingEnabled ? "\"even native-first, odd package-first\"" : "null")
                        << ",\"units\":\"milliseconds\",\"cpu\":\"calling-thread submission\","
                           "\"wall\":\"monotonic; raster includes terminal glFinish, not pure GPU time\","
                           "\"project\":\"CPU projection without glFinish\","
                           "\"overhead\":\"allocation and draw-count tracing included in raster timings\","
                           "\"readback_included\":false,\"records\":[";
                    bool first = true;
                    for (const auto &record : capture_records) {
                        if (!first) out << ',';
                        first = false;
                        out << "{\"pair\":" << record.pair << ",\"current_tick\":" << record.current_tick
                            << ",\"committed_tick\":" << record.committed_tick << ",\"capture\":\"" << record.label
                            << "\",\"native\":{\"cpu_ms\":" << record.native.cpu_ms
                            << ",\"wall_ms\":" << record.native.wall_ms
                            << "},\"project\":{\"cpu_ms\":" << record.project.cpu_ms
                            << ",\"wall_ms\":" << record.project.wall_ms
                            << "},\"package\":{\"cpu_ms\":" << record.package.cpu_ms
                            << ",\"wall_ms\":" << record.package.wall_ms << "}}";
                    }
                    out << "]}\n";
                    out.close();
                    require(bool(out), "cannot write timing JSON: " + timing_path.string());
                }
                instance.release();
                program.release();
                return visual_parity ? 0 : 1;
            }
            const auto compareOpen = [&](std::string_view route_name, const s::Values &open_values,
                const std::optional<hyprimate::EdgeFrame> &edge) {
                s::Instance open_instance;
                error.clear();
                if (!open_instance.initialize(program, unsigned(160 * scale), unsigned(120 * scale), error))
                    fail("cannot initialize Smoke Open comparison instance: " +
                        (error.empty() ? "runtime returned no diagnostic" : error));
                SmokeParams open_params = params;
                open_params.turbulence = scalar(
                    program.package(), open_values, "cfg_transit_turbulence");
                Smoke open_native;
                open_native.seed(ACQUISITION_SEED);
                CSmokeField open_field;
                const hyprimate::ScopeExit releaseOpenField{
                    [&]() noexcept { open_field.release(); }};
                const OutputTarget openNativeOutput(canvas_width, canvas_height);
                const OutputTarget openCandidateOutput(canvas_width, canvas_height);
                const Box openBox = source_box;
                double native_open_origin = 0;
                GLint open_grid_width = 0, open_grid_height = 0;
                std::size_t open_native_allocations = 0;
                std::uint64_t open_candidate_allocations = 0;
                std::uint64_t open_native_draws = 0, open_candidate_passes = 0;
                unsigned positive_open_ticks = 0;
                std::optional<std::uint64_t> terminal_tick;
                double terminal_elapsed = 0;
                std::uint64_t last_rendered_tick = 0;
                Worst open_full_worst, open_active_worst;
                Image open_native_pixels, open_candidate_pixels;
                for (unsigned sample = 0; sample < 600; ++sample) {
                    const double elapsed = sample * FRAME_SECONDS;
                    const double delta = sample == 0 ? 0 : FRAME_SECONDS;
                    auto wire = make_observation(sample + 1, s::Event::Open,
                        HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                        HyprimateWindowOpenEnabled | HyprimateWindowWorkspaceVisible |
                            (sample == 0 ? HyprimateWindowEventEntry : 0),
                        delta, elapsed, openBox, openBox, screen, std::nullopt,
                        ACQUISITION_SEED + 3, edge, OPEN_SECONDS);
                    wire.scale = scale;
                    const auto state = observe_project(open_instance, open_native, open_params,
                        open_values, wire, native_open_origin, error);
                    if (state.terminal) {
                        require(positive_open_ticks >= 83 && last_rendered_tick + 1 == state.tick &&
                                !open_instance.window_pose(s::WindowPoseSelection::Staged) &&
                                !open_instance.window_pose(s::WindowPoseSelection::Committed),
                            "terminal Smoke Open did not retire the last drawable receipt after the original coverage");
                        save_pair(capture_dir, last_rendered_tick, std::string(route_name) + "-open-last",
                            open_native_pixels, open_candidate_pixels);
                        terminal_tick = state.tick;
                        terminal_elapsed = elapsed;
                        break;
                    }

                    const auto nativeTarget = targetFor(openBox);
                    const auto source = sourceFor(openBox);
                    const auto nativeCounts = render_native(harness,
                        open_field,
                        state.native_frame,
                        nativeTarget,
                        openNativeOutput,
                        open_native_pixels,
                        true);
                    const auto candidateCounts = render_owner(open_instance,
                        source,
                        openCandidateOutput,
                        physical_box(openBox, scale),
                        state.tick,
                        open_candidate_pixels,
                        error);
                    check_render_counts(state, nativeCounts, candidateCounts,
                        open_grid_width, open_grid_height, open_native_allocations,
                        open_candidate_allocations, open_native_draws, open_candidate_passes, pressureIterations);
                    if (sample != 0) ++positive_open_ticks;
                    last_rendered_tick = state.tick;

                    const double nativePhase = state.native_local_elapsed / OPEN_SECONDS;
                    const double candidatePhase = state.staged.frame.elapsed /
                        state.staged.frame.duration;
                    require(close(nativePhase, candidatePhase, TIME_TOLERANCE),
                        "Open native/package normalized phases differ at tick " +
                            std::to_string(state.tick) + ": native=" + std::to_string(nativePhase) +
                            " candidate=" + std::to_string(candidatePhase));
                    const std::string label = std::string(route_name) +
                        (sample == 0 ? "-open-prime" : sample == 1 ? "-open-first-step" : "-open");
                    compare_and_capture(state, label, open_native_pixels, open_candidate_pixels,
                        capture_dir, open_full_worst, open_active_worst,
                        sample == 0 || sample == 1 || sample == 83, visual_parity, deferVisualFailure);
                }
                require(terminal_tick.has_value(), "Smoke Open did not terminate within 600 ticks");
                std::printf("%.*s Open: %u positive ticks; natural terminal tick=%llu elapsed=%.3f; "
                            "worst full RGBA8 mean=%.3f p99=%u max=%u; "
                            "worst active-union mean=%.3f p99=%u max=%u\n",
                    static_cast<int>(route_name.size()), route_name.data(), positive_open_ticks,
                    static_cast<unsigned long long>(*terminal_tick), terminal_elapsed,
                    open_full_worst.mean, open_full_worst.p99, open_full_worst.maximum,
                    open_active_worst.mean, open_active_worst.p99, open_active_worst.maximum);
                open_instance.release();
            };

            compareOpen("inside", *values, std::nullopt);
            auto bottom_open_values = *values;
            const auto directionParameter = std::ranges::find(
                program.package().parameters, std::string_view{"direction"}, &s::Parameter::name);
            require(directionParameter != program.package().parameters.end(),
                "input contract mismatch: configured Bottom Open requires direction parameter");
            const auto directionIndex = static_cast<std::size_t>(
                directionParameter - program.package().parameters.begin());
            require(bottom_open_values[directionIndex].type == s::ValueType::Int,
                "input contract mismatch: configured Bottom Open direction is not an integer");
            bottom_open_values[directionIndex].integer = 2;
            const auto bottomOpenEdge = hyprimate::resolve_edge_frame(source_box, source_box, screen, {},
                hyprimate::Edge::Bottom, true);
            require(bottomOpenEdge && bottomOpenEdge->edge == hyprimate::Edge::Bottom,
                "input contract mismatch: synthetic capture cannot resolve configured Bottom Open");
            compareOpen("bottom", bottom_open_values, bottomOpenEdge);

            // Native Close uses transition turbulence and never inherits movement settle speed.
            auto close_params = params;
            close_params.turbulence = scalar(program.package(), *values, "cfg_transit_turbulence");
            close_params.settle_speed = SmokeParams{}.settle_speed;
            // Hyprland repeats the desktop grab point throughout the drag. An off-centre
            // grab must still contract around the moving window, as in native Smoke.
            const Vec2 eventPointer{source_box.x + .23 * source_box.w, source_box.y + .20 * source_box.h};
            const auto runObservation = [&](s::Event event, std::uint32_t prior_event,
                std::uint32_t flags, double delta, double elapsed, const Box &now, const Box &goal,
                const std::optional<std::pair<Box, Box>> &motion,
                const std::optional<hyprimate::EdgeFrame> &edge) {
                const std::uint64_t eventSeed = ACQUISITION_SEED +
                    (event == s::Event::Move ? 1U : event == s::Event::Close ? 2U : 3U);
                auto wire = make_observation(++tick, event, prior_event, flags, delta, elapsed,
                    now, goal, screen, motion, eventSeed, edge);
                wire.scale = scale;
                if (flags & HyprimateWindowPointerValid) {
                    wire.pointer[0] = eventPointer.x;
                    wire.pointer[1] = eventPointer.y;
                }
                return observe_project(instance, native, event == s::Event::Close ? close_params : params,
                    *values, wire, event_native_origin, error);
            };

            std::printf("Offscreen phase-locked Smoke comparator; no live-compositor eligibility claim. "
                        "Protected content, opening alpha, and wall-clock timing are unqualified.\n");
            std::printf("RGBA8 inequality tolerances: full mean<=%.2f/p99<=%u/max<=%u; "
                        "active-union mean<=%.2f/p99<=%u/max<=%u; bounds/time<=%.4g.\n",
                FULL_MEAN_TOLERANCE, FULL_P99_TOLERANCE, FULL_MAX_TOLERANCE,
                ACTIVE_MEAN_TOLERANCE, ACTIVE_P99_TOLERANCE, ACTIVE_MAX_TOLERANCE,
                BOUNDS_TOLERANCE);

            for (unsigned sample = 0; sample < 30; ++sample) {
                const Box previous = source_box;
                source_box.x += 12;
                const double delta = sample == 0 ? 0 : FRAME_SECONDS;
                move_elapsed += delta;
                const auto state = runObservation(s::Event::Move,
                    HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                    HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                        HyprimateWindowMoveHeld | HyprimateWindowPointerValid |
                        HyprimateWindowWorkspaceVisible | (sample == 0 ? HyprimateWindowEventEntry : 0),
                    delta, move_elapsed, source_box, source_box,
                    std::pair{previous, source_box}, std::nullopt);
                require(!state.terminal, "Smoke Move became terminal before Prime/positive replay");
                const auto nativeTarget = targetFor(source_box);
                const auto source = sourceFor(source_box);
                const auto nativeCounts = render_native(harness, native_field, state.native_frame,
                    nativeTarget, native_output, native_pixels, true);
                const auto candidateCounts = render_owner(instance, source, candidate_output,
                    physical_box(source_box, scale), state.tick, candidate_pixels, error);
                check_render_counts(state, nativeCounts, candidateCounts,
                    grid_width, grid_height, native_allocations, candidate_allocations,
                    native_update_draws, candidate_update_passes, pressureIterations);
                const auto label = sample == 0 ? std::string_view("move-prime") :
                    sample == 1 ? std::string_view("move-first-step") :
                    sample == 29 ? std::string_view("move-wake") : std::string_view("move");
                compare_and_capture(state, label, native_pixels, candidate_pixels, capture_dir,
                    full_worst, active_worst, sample == 0 || sample == 1 || sample == 29,
                    visual_parity, deferVisualFailure);
                if (sample == 29) {
                    const auto nativeAlpha = outside_source_alpha(native_pixels, physical_box(source_box, scale));
                    const auto candidateAlpha = outside_source_alpha(candidate_pixels, physical_box(source_box, scale));
                    require(nativeAlpha.nonzero > 0 && nativeAlpha.sum > 1000 &&
                            candidateAlpha.nonzero > 0 && candidateAlpha.sum > 1000,
                        "Move wake did not produce visible alpha outside the synthetic source");
                }
                if (sample != 0) ++observed_updates;
                last_owner = state;
                last_native_pixels = native_pixels;
                last_candidate_pixels = candidate_pixels;
                if (sample == 0) {
                    // Prime is storage publication only; neither route may run solver passes.
                    require(nativeCounts.draws == 1 && candidateCounts.draws == 1,
                        "Prime must composite once without solver draws");
                    require(nativeCounts.grid_width == 0 && candidateCounts.grid_width == 0,
                        "Prime unexpectedly submitted a solver draw");
                    const auto nativeAlpha = outside_source_alpha(native_pixels, physical_box(source_box, scale));
                    const auto candidateAlpha = outside_source_alpha(candidate_pixels, physical_box(source_box, scale));
                    require(nativeAlpha.sum == 0 && candidateAlpha.sum == 0,
                        "Prime should leave all wake/outside-source alpha transparent");
                }
            }

            // Positive tick 31 is observed/projected but deliberately not owned. Replay tick 30's
            // committed receipt with its old frame and source placement on both routes.
            const auto packageStatsBeforeMissed = instance.statistics();
            const Box beforeMissed = source_box;
            source_box.x += 12;
            move_elapsed += FRAME_SECONDS;
            const auto missed = runObservation(s::Event::Move, HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                    HyprimateWindowWorkspaceVisible,
                FRAME_SECONDS, move_elapsed, source_box, source_box,
                std::pair{beforeMissed, source_box}, std::nullopt);
            const auto packageStatsAfterMissed = instance.statistics();
            // Observe and Project are counted as update passes even when no GPU work is owned.
            require(packageStatsAfterMissed.update_passes == packageStatsBeforeMissed.update_passes + 2 &&
                    packageStatsAfterMissed.draws == packageStatsBeforeMissed.draws &&
                    packageStatsAfterMissed.allocations == packageStatsBeforeMissed.allocations &&
                    packageStatsAfterMissed.upload_bytes == packageStatsBeforeMissed.upload_bytes,
                "missed positive Project did not stay CPU-only");
            require(!missed.terminal && last_owner && last_owner->tick + 1 == missed.tick,
                "missed positive Project fixture is not consecutive to its pinned owner");
            const auto *committed_before_replay = instance.window_pose(s::WindowPoseSelection::Committed);
            require(committed_before_replay && committed_before_replay->tick == last_owner->tick,
                "missed Project changed the previously committed package receipt");
            // A second owner must not alter the first instance's committed or pending state.
            {
                s::Instance other;
                error.clear();
                if (!other.initialize(program, unsigned(160 * scale), unsigned(120 * scale), error))
                    fail("cannot initialize independent Smoke owner: " + error);
                Smoke other_native;
                other_native.seed(ACQUISITION_SEED);
                double other_origin = 0;
                const Box otherBox = last_owner->source_box;
                Box other_previous = otherBox;
                other_previous.x -= 12;
                auto other_wire = make_observation(1, s::Event::Move,
                    HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                    HyprimateWindowEventEntry | HyprimateWindowOpenEnabled |
                        HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible,
                    0, 0, otherBox, otherBox, screen, std::pair{other_previous, otherBox},
                    ACQUISITION_SEED + 1, std::nullopt);
                other_wire.scale = scale;
                const auto otherState = observe_project(other, other_native, params, *values,
                    other_wire, other_origin, error);
                require(!otherState.terminal, "independent Smoke owner became terminal on entry");
                const OutputTarget otherOutput(canvas_width, canvas_height);
                Image other_pixels;
                const auto otherCounts = render_owner(other,
                    sourceFor(otherBox),
                    otherOutput,
                    physical_box(otherBox, scale),
                    otherState.tick,
                    other_pixels,
                    error);
                require(otherCounts.solver_draws == 0 && otherCounts.update_passes == 0 &&
                        otherCounts.draws == 1 && other.window_pose(s::WindowPoseSelection::Committed) &&
                        other.window_pose(s::WindowPoseSelection::Committed)->tick == otherState.tick,
                    "independent Smoke owner did not commit its own Prime");
                const auto afterOther = instance.statistics();
                require(afterOther.update_passes == packageStatsAfterMissed.update_passes &&
                        afterOther.draws == packageStatsAfterMissed.draws &&
                        afterOther.allocations == packageStatsAfterMissed.allocations &&
                        afterOther.upload_bytes == packageStatsAfterMissed.upload_bytes &&
                        instance.window_pose(s::WindowPoseSelection::Committed) &&
                        instance.window_pose(s::WindowPoseSelection::Committed)->tick == last_owner->tick &&
                        instance.window_pose(s::WindowPoseSelection::Staged) &&
                        instance.window_pose(s::WindowPoseSelection::Staged)->tick == missed.tick,
                    "independent owner mutated the first owner's state");
                other.release();
            }
            auto unauthorized_source = sourceFor(last_owner->source_box);
            unauthorized_source.texture = 0;
            error.clear();
            require(!instance.render_window(unauthorized_source,
                    package_target(physical_box(last_owner->source_box, scale), candidate_output),
                    s::WindowDrawMode::Replay, last_owner->tick, error),
                "Replay accepted an unauthorized source");
            Image rejected_pixels;
            read_frame(candidate_output, rejected_pixels);
            const auto afterRejection = instance.statistics();
            require(rejected_pixels == last_candidate_pixels &&
                    afterRejection.draws == packageStatsAfterMissed.draws &&
                    afterRejection.update_passes == packageStatsAfterMissed.update_passes &&
                    afterRejection.allocations == packageStatsAfterMissed.allocations &&
                    afterRejection.upload_bytes == packageStatsAfterMissed.upload_bytes,
                "rejected Replay mutated its target or owner state");
            const auto replayNativeCounts = render_native(harness, native_field,
                last_owner->native_frame, targetFor(last_owner->source_box), native_output, native_pixels, false);
            const auto packageStatsBeforeReplay = instance.statistics();
            const auto replayCandidateCounts = render_package(instance, sourceFor(last_owner->source_box),
                package_target(physical_box(last_owner->source_box, scale), candidate_output), candidate_output,
                candidate_pixels, s::WindowDrawMode::Replay, last_owner->tick, error);
            require(replayNativeCounts.solver_draws == 0 && replayCandidateCounts.solver_draws == 0 &&
                    replayNativeCounts.draws == 1 && replayCandidateCounts.draws == 1,
                "Replay must composite the pinned state without running either fluid solver");
            const auto replayErrors = compare_frames(native_pixels, candidate_pixels,
                last_owner->source_box, native_capture_bounds(last_owner->native_bounds),
                read_box(last_owner->staged.pose.bounds), missed.tick, "missed-project-replay",
                visual_parity, deferVisualFailure, scale);
            print_errors(missed.tick, "missed-replay", replayErrors, scale);
            update_worst(full_worst, replayErrors.full, missed.tick);
            update_worst(active_worst, replayErrors.active, missed.tick);
            save_pair(capture_dir, missed.tick, "missed-project-replay", native_pixels, candidate_pixels);
            require(native_pixels.size() == last_native_pixels.size() &&
                    std::equal(native_pixels.begin(), native_pixels.end(), last_native_pixels.begin()) &&
                    candidate_pixels.size() == last_candidate_pixels.size() &&
                    std::equal(candidate_pixels.begin(), candidate_pixels.end(), last_candidate_pixels.begin()),
                "same-driver Replay changed its pinned RGBA8 frame");
            require(replayCandidateCounts.update_passes == 0 &&
                    replayCandidateCounts.statistics.update_passes == packageStatsBeforeReplay.update_passes &&
                    replayCandidateCounts.statistics.draws == packageStatsBeforeReplay.draws + 1 &&
                    replayCandidateCounts.statistics.allocations == packageStatsBeforeReplay.allocations &&
                    replayCandidateCounts.statistics.allocated_bytes == packageStatsBeforeReplay.allocated_bytes &&
                    replayCandidateCounts.statistics.upload_bytes == packageStatsBeforeReplay.upload_bytes &&
                    replayCandidateCounts.statistics.copy_bytes == packageStatsBeforeReplay.copy_bytes &&
                    replayCandidateCounts.textures == 0 && replayCandidateCounts.framebuffers == 0 &&
                    replayNativeCounts.textures == 0 && replayNativeCounts.framebuffers == 0,
                "Replay advanced package update/transfer/allocation counters or failed to issue one composite draw");
            const auto *committed_after_replay = instance.window_pose(s::WindowPoseSelection::Committed);
            const auto *staged_after_replay = instance.window_pose(s::WindowPoseSelection::Staged);
            require(committed_after_replay && committed_after_replay->tick == last_owner->tick &&
                    staged_after_replay && staged_after_replay->tick == missed.tick,
                "Replay did not retain the old committed receipt and newer staged receipt");

            // Retained resize near pixel-center boundaries, without reallocating the first-owner grid.
            const Box beforeResize = source_box;
            const double centreX = source_box.x + source_box.w * 0.5;
            const double centreY = source_box.y + source_box.h * 0.5;
            source_box = {.x = centreX - 95.49999, .y = centreY - 47.50001, .w = 192, .h = 96};
            resize_elapsed = FRAME_SECONDS;
            const auto resizedPixels = source_image(unsigned(192 * scale), unsigned(96 * scale));
            harness.upload(resizedPixels, unsigned(192 * scale), unsigned(96 * scale));
            const auto resized = runObservation(s::Event::Resize,
                static_cast<std::uint32_t>(s::Event::Move),
                HyprimateWindowEventEntry | HyprimateWindowRetainedEventEntry |
                    HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                    HyprimateWindowWorkspaceVisible,
                FRAME_SECONDS, resize_elapsed, source_box, source_box,
                std::pair{beforeResize, source_box}, std::nullopt);
            require(!resized.terminal, "retained Resize became terminal");
            const auto nativeResizeCounts = render_native(harness, native_field, resized.native_frame,
                targetFor(source_box), native_output, native_pixels, true);
            const auto candidateResizeCounts = render_owner(instance, sourceFor(source_box),
                candidate_output, physical_box(source_box, scale), resized.tick, candidate_pixels, error);
            check_render_counts(resized, nativeResizeCounts, candidateResizeCounts,
                grid_width, grid_height, native_allocations, candidate_allocations,
                native_update_draws, candidate_update_passes, pressureIterations);
            ++observed_updates;
            compare_and_capture(resized, "retained-resize", native_pixels, candidate_pixels,
                capture_dir, full_worst, active_worst, true, visual_parity, deferVisualFailure);
            require(nativeResizeCounts.textures == 0 && nativeResizeCounts.framebuffers == 0 &&
                    candidateResizeCounts.textures == 0 && candidateResizeCounts.framebuffers == 0,
                "centered Resize reallocated a first-owner GPU grid");
            const Image resizeNativeRest = native_pixels;
            const Image resizeCandidateRest = candidate_pixels;
            last_owner = resized;

            // Fixed Bottom Close starts on the retained capture and keeps the source crop pinned.
            const auto edge = hyprimate::resolve_edge_frame(source_box, source_box, screen, {},
                hyprimate::Edge::Bottom, true);
            require(edge && edge->edge == hyprimate::Edge::Bottom,
                "input contract mismatch: synthetic capture cannot resolve fixed Bottom close");
            const std::uint32_t closeFlags = HyprimateWindowEventEntry |
                HyprimateWindowRetainedEventEntry | HyprimateWindowDying |
                HyprimateWindowOpenEnabled | HyprimateWindowMovementEnabled |
                HyprimateWindowWorkspaceVisible;
            const auto closing = runObservation(s::Event::Close,
                static_cast<std::uint32_t>(s::Event::Resize), closeFlags, 0, 0,
                source_box, source_box, std::nullopt, edge);
            require(!closing.terminal, "fixed Bottom Close completed on entry");
            const auto closeNativeCounts = render_native(harness, native_field, closing.native_frame,
                targetFor(source_box), native_output, native_pixels, true);
            const auto closeCandidateCounts = render_owner(instance, sourceFor(source_box),
                candidate_output, physical_box(source_box, scale), closing.tick, candidate_pixels, error);
            require(closeNativeCounts.solver_draws == 0 && closeCandidateCounts.solver_draws == 0,
                "zero-delta Close entry unexpectedly advanced the fluid solver");
            require(closeCandidateCounts.update_passes == 0,
                "zero-delta Close entry incremented candidate update-pass counters");
            compare_and_capture(closing, "bottom-close-entry", native_pixels, candidate_pixels,
                capture_dir, full_worst, active_worst, true, visual_parity, deferVisualFailure);
            const auto checkSolid = [&](const Image &image, const Image &rest,
                const Box &local_bounds, const char *route) {
                const Box envelope = physical_box(absolute_box(source_box, local_bounds), scale);
                const int x0 = std::clamp(static_cast<int>(std::floor(envelope.x)),
                    0, static_cast<int>(canvas_width));
                const int y0 = std::clamp(static_cast<int>(std::floor(envelope.y)),
                    0, static_cast<int>(canvas_height));
                const int x1 = std::clamp(static_cast<int>(std::ceil(envelope.x + envelope.w)),
                    0, static_cast<int>(canvas_width));
                const int y1 = std::clamp(static_cast<int>(std::ceil(envelope.y + envelope.h)),
                    0, static_cast<int>(canvas_height));
                unsigned best_before = 0, best_now = 0;
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const std::size_t at = static_cast<std::size_t>(y) * canvas_width +
                            static_cast<unsigned>(x);
                        const unsigned before = rest[at][3], now = image[at][3];
                        if (before >= 64 && now >= 64 && now * 2 >= before && now > best_now) {
                            best_before = before;
                            best_now = now;
                        }
                    }
                }
                require(best_now >= 64,
                    std::string(route) + " fixed Bottom Close lost all materially nonzero alpha probes "
                    "within its native envelope relative to pre-close alpha");
                std::printf("%s Bottom Close alpha probe: pre-close=%u current=%u (>=64, >=50%% retained)\n",
                    route, best_before, best_now);
            };
            checkSolid(native_pixels, resizeNativeRest,
                native_capture_bounds(closing.native_bounds), "native");
            checkSolid(candidate_pixels, resizeCandidateRest,
                read_box(closing.staged.pose.bounds), "candidate");
            last_owner = closing;

            for (unsigned close_tick = 1; ; ++close_tick) {
                close_elapsed += FRAME_SECONDS;
                const auto state = runObservation(s::Event::Close,
                    static_cast<std::uint32_t>(s::Event::Resize),
                    HyprimateWindowDying | HyprimateWindowOpenEnabled |
                        HyprimateWindowMovementEnabled | HyprimateWindowWorkspaceVisible,
                    FRAME_SECONDS, close_elapsed, source_box, source_box, std::nullopt, edge);
                if (state.terminal) {
                    require(!native.closing() && native.closed(),
                        "native fixed Bottom Close did not report its exact terminal state");
                    require(last_owner && last_owner->tick + 1 == state.tick &&
                            !instance.window_pose(s::WindowPoseSelection::Committed) &&
                            !instance.window_pose(s::WindowPoseSelection::Staged),
                        "terminal Smoke observation must retire the previous owner's drawable receipt");
                    std::printf("fixed Bottom Close terminal tick=%llu native-local=%.9f s "
                                "host-event-elapsed=%.9f s (native=%s candidate=%s)\n",
                        static_cast<unsigned long long>(state.tick), state.native_local_elapsed,
                        state.observation.event_elapsed_s, native.closed() ? "closed" : "active",
                        instance.window_pose(s::WindowPoseSelection::Committed) ? "active" : "closed");
                    break;
                }
                const auto nativeCounts = render_native(harness, native_field, state.native_frame,
                    targetFor(source_box), native_output, native_pixels, true);
                const auto candidateCounts = render_owner(instance, sourceFor(source_box),
                    candidate_output, physical_box(source_box, scale), state.tick, candidate_pixels, error);
                require(nativeCounts.solver_draws == 27 &&
                        candidateCounts.solver_draws == pressureIterations + 5 &&
                        candidateCounts.update_passes == pressureIterations + 5,
                    "positive fixed Bottom Close tick did not run the expected native/candidate solver schedule");
                native_update_draws += nativeCounts.solver_draws;
                candidate_update_passes += candidateCounts.update_passes;
                require(nativeCounts.textures == 0 && nativeCounts.framebuffers == 0 &&
                        candidateCounts.textures == 0 && candidateCounts.framebuffers == 0,
                    "fixed Bottom Close reallocated the retained first-owner grid");
                const auto label = close_tick <= 8 ? std::string_view("bottom-close-early") :
                    close_tick % 30 == 0 ? std::string_view("bottom-close-dispersal") :
                    std::string_view("bottom-close");
                compare_and_capture(state, label, native_pixels, candidate_pixels, capture_dir,
                    full_worst, active_worst, close_tick <= 8 || close_tick % 30 == 0,
                    visual_parity, deferVisualFailure);
                if (close_tick <= 8) {
                    checkSolid(native_pixels, resizeNativeRest,
                        native_capture_bounds(state.native_bounds), "native");
                    checkSolid(candidate_pixels, resizeCandidateRest,
                        read_box(state.staged.pose.bounds), "candidate");
                }
                if (close_tick == 30) {
                    const auto a = outside_source_alpha(native_pixels, physical_box(source_box, scale));
                    const auto b = outside_source_alpha(candidate_pixels, physical_box(source_box, scale));
                    require(a.nonzero > 0 && b.nonzero > 0,
                        "fixed Bottom Close dispersal did not retain outside-source alpha");
                }
                last_owner = state;
                ++observed_updates;
            }

            std::printf("native first-owner GL names=%zu; candidate first-owner allocations=%llu; "
                        "frozen grid=%dx%d; positive owner updates=%u "
                        "(native GPU update draws=%llu, candidate update passes=%llu); paired frames=%s\n",
                native_allocations, static_cast<unsigned long long>(candidate_allocations),
                grid_width, grid_height, observed_updates,
                static_cast<unsigned long long>(native_update_draws),
                static_cast<unsigned long long>(candidate_update_passes),
                capture_dir.empty() ? "not requested" : capture_dir.c_str());
            std::printf("worst full-frame RGBA8: mean=%.3f p99=%u max=%u (tick=%llu); "
                        "worst active-union: mean=%.3f p99=%u max=%u (tick=%llu)\n",
                full_worst.mean, full_worst.p99, full_worst.maximum,
                static_cast<unsigned long long>(full_worst.tick),
                active_worst.mean, active_worst.p99, active_worst.maximum,
                static_cast<unsigned long long>(active_worst.tick));
            require(glGetError() == GL_NO_ERROR, "GLES error after Smoke package replay");
            if (experimental_pressure_iterations)
                std::printf("Experimental pressure schedule=%u: replay state gates PASS; "
                            "native visual parity %s (not a qualification).\n",
                    pressureIterations, visual_parity ? "PASS" : "FAIL");
            instance.release();
            program.release();
            return visual_parity ? 0 : 1;
        } catch (const std::exception &error) {
            std::fprintf(stderr, "Smoke package replay: %s\n", error.what());
            return 1;
        }
    }  // namespace smoke_package_replay

    int run_smoke_package_replay(
        int argc, char *const *argv, Harness &harness, const SSmokePrograms &programs) {
        return smoke_package_replay::run(argc, argv, harness, programs);
    }
}  // namespace

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <ranges>
#include <utility>

#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include "shader/GlesRuntime.hpp"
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

        constexpr unsigned CANVAS_WIDTH = 1024;
        constexpr unsigned CANVAS_HEIGHT = 512;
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
            const double lifetime_ms = scalar(package, values, "cfg_trail_lifetime");
            result.trail_lifetime = lifetime_ms > 0 ? std::max(0.1, lifetime_ms / 1000.0) : 0;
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

        void validate_package_contract(const s::Package &package) {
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
            for (const auto &[pass_name, sampler_name] :
                std::array<std::pair<std::string_view, std::string_view>, 2>{{
                    {"dye", "u_window"}, {"composite", "u_window"}}}) {
                const auto pass = std::ranges::find(package.passes, pass_name, &s::Pass::name);
                require(pass != package.passes.end(),
                    "input contract mismatch: missing package pass " + std::string(pass_name));
                const auto binding = std::ranges::find(pass->inputs, sampler_name, &s::Binding::name);
                require(binding != pass->inputs.end() && binding->resource.kind == s::ResourceKind::Source,
                    "input contract mismatch: " + std::string(pass_name) +
                        " must bind u_window to the named source");
            }

            constexpr std::array<std::pair<std::string_view, unsigned>, 6> SOLVER{{
                {"velocity", 1}, {"divergence", 1}, {"pressure", 22},
                {"project", 1}, {"advect", 1}, {"dye", 1}}};
            std::size_t next = 0;
            for (const auto &pass : package.passes) {
                if (pass.phase != s::Phase::Update || !pass.cpu.empty() || !pass.kernel.empty())
                    continue;
                require(next < SOLVER.size() && pass.name == SOLVER[next].first &&
                        pass.iterations == SOLVER[next].second && !pass.compute,
                    "input contract mismatch: package GPU solver order/iteration schedule differs at pass " +
                        pass.name);
                ++next;
            }
            require(next == SOLVER.size(),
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

        struct NativeRender {
            std::size_t textures = 0, framebuffers = 0;
            unsigned draws = 0, solver_draws = 0;
            GLint grid_width = 0, grid_height = 0;
            bool mixed_internal_viewports = false;
        };
        NativeRender render_native(Harness &harness, CSmokeField &field, const SmokeFrame &frame,
            const SSmokeTarget &target, OutputTarget &output, Image &pixels, bool advance) {
            output.clear();
            harness.frame = frame;
            harness.target = target;
            harness.canvas = {static_cast<double>(output.width), static_cast<double>(output.height)};
            NativeRender counters;
            {
                AllocationTrace allocations(false);
                DrawTrace draws(static_cast<GLint>(output.width), static_cast<GLint>(output.height));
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

        PackageRender render_package(s::Instance &instance, const s::Source &source,
            const s::Target &target, OutputTarget &output, Image &pixels, s::WindowDrawMode mode,
            std::uint64_t tick, std::string &error) {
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
                AllocationTrace allocations(false);
                DrawTrace draws(static_cast<GLint>(output.width), static_cast<GLint>(output.height));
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
            std::uint64_t pixels = 0, channel_error = 0;
            unsigned maximum = 0;

            [[nodiscard]] double mean() const {
                return pixels ? static_cast<double>(channel_error) / (4.0 * static_cast<double>(pixels)) : 0;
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
        };

        FrameErrors frame_errors(const Image &native, const Image &candidate, unsigned width,
            unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
            require(native.size() == candidate.size(), "RGBA8 frame extent mismatch");
            FrameErrors errors;
            for (unsigned y = y0; y < y1; ++y) {
                for (unsigned x = x0; x < x1; ++x) {
                    const auto &a = native[static_cast<std::size_t>(y) * width + x];
                    const auto &b = candidate[static_cast<std::size_t>(y) * width + x];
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
            std::uint64_t tick, std::string_view label) {
            ComparedFrame result;
            result.full = frame_errors(native, candidate, CANVAS_WIDTH, 0, 0, CANVAS_WIDTH, CANVAS_HEIGHT);
            const Box active = union_box(absolute_box(source, native_bounds), absolute_box(source, candidate_bounds));
            const int x0 = std::clamp(static_cast<int>(std::floor(active.x)), 0, static_cast<int>(CANVAS_WIDTH));
            const int y0 = std::clamp(static_cast<int>(std::floor(active.y)), 0, static_cast<int>(CANVAS_HEIGHT));
            const int x1 = std::clamp(static_cast<int>(std::ceil(active.x + active.w)), 0, static_cast<int>(CANVAS_WIDTH));
            const int y1 = std::clamp(static_cast<int>(std::ceil(active.y + active.h)), 0, static_cast<int>(CANVAS_HEIGHT));
            require(x1 > x0 && y1 > y0, "input contract mismatch: empty active union at tick " +
                std::to_string(tick));
            result.active_x0 = static_cast<unsigned>(x0);
            result.active_y0 = static_cast<unsigned>(y0);
            result.active_x1 = static_cast<unsigned>(x1);
            result.active_y1 = static_cast<unsigned>(y1);
            result.active = frame_errors(native, candidate, CANVAS_WIDTH,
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
                        pixel % CANVAS_WIDTH, pixel / CANVAS_WIDTH,
                        unsigned(a[0]), unsigned(a[1]), unsigned(a[2]), unsigned(a[3]),
                        unsigned(b[0]), unsigned(b[1]), unsigned(b[2]), unsigned(b[3]));
                    break;
                }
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
            for (unsigned y = 0; y < CANVAS_HEIGHT; ++y) {
                for (unsigned x = 0; x < CANVAS_WIDTH; ++x) {
                    if (x >= source.x && x < source.x + source.w && y >= source.y && y < source.y + source.h)
                        continue;
                    const unsigned alpha = pixels[static_cast<std::size_t>(y) * CANVAS_WIDTH + x][3];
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

        void print_errors(std::uint64_t tick, std::string_view label, const ComparedFrame &errors) {
            std::printf("tick=%llu %-14.*s full RGBA8 mean=%.3f p95=%u p99=%u max=%u; "
                        "active[%u,%u..%u,%u] mean=%.3f p95=%u p99=%u max=%u\n",
                static_cast<unsigned long long>(tick), static_cast<int>(label.size()), label.data(),
                errors.full.mean(), errors.full.p95(), errors.full.p99(), errors.full.maximum,
                errors.active_x0, errors.active_y0, errors.active_x1, errors.active_y1,
                errors.active.mean(), errors.active.p95(), errors.active.p99(), errors.active.maximum);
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
            wire.phase = HYPRIMATE_WINDOW_OBSERVE;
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
                wire.motion_flags = HYPRIMATE_WINDOW_MOTION_SAMPLE;
                if (!close(motion->first.x, motion->second.x) || !close(motion->first.y, motion->second.y))
                    wire.motion_flags |= HYPRIMATE_WINDOW_TRANSLATED;
                if (!close(motion->first.w, motion->second.w) || !close(motion->first.h, motion->second.h))
                    wire.motion_flags |= HYPRIMATE_WINDOW_RESIZED;
                if ((wire.motion_flags & (HYPRIMATE_WINDOW_TRANSLATED | HYPRIMATE_WINDOW_RESIZED)) != 0)
                    wire.motion_flags |= HYPRIMATE_WINDOW_CAPTURE_CHANGED;
                put_box(wire.motion_from_body, motion->first);
                put_box(wire.motion_from_capture, motion->first);
                put_box(wire.motion_body, motion->second);
                put_box(wire.motion_capture, motion->second);
                wire.sample_s = FRAME_SECONDS;
            }
            if (edge) {
                wire.edge = HYPRIMATE_WINDOW_EDGE_BOTTOM;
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

            const bool entry = (wire.flags & HYPRIMATE_WINDOW_EVENT_ENTRY) != 0;
            if (entry) event_native_origin = native.frame({wire.capture[2] / wire.scale,
                wire.capture[3] / wire.scale}).time;
            if (entry && (wire.event == HYPRIMATE_OPEN || wire.event == HYPRIMATE_CLOSE)) {
                const bool opening = wire.event == HYPRIMATE_OPEN;
                const SmokeRoute route{.edge = wire.edge == HYPRIMATE_WINDOW_EDGE_BOTTOM,
                    .direction = {0, 1}, .reach = wire.edge_frame[0]};
                const auto &capture = opening ? wire.rest_capture : wire.capture;
                native.begin(opening ? hyprimate::Transition::Open : hyprimate::Transition::Close,
                    wire.requested_duration_s, {capture[2] / wire.scale, capture[3] / wire.scale}, route);
            }
            if (!(wire.flags & HYPRIMATE_WINDOW_DYING) && !(wire.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED))
                native.stop_motion();
            if ((wire.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) &&
                !(wire.flags & HYPRIMATE_WINDOW_DYING) &&
                (wire.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED)) {
                const Box from = read_box(wire.motion_from_capture);
                const Box to = read_box(wire.motion_capture);
                native.drive({to.x + to.w * 0.5 - from.x - from.w * 0.5,
                    to.y + to.h * 0.5 - from.y - from.h * 0.5},
                    (wire.motion_flags & HYPRIMATE_WINDOW_LAYOUT_ANIMATED) != 0,
                    {to.w - from.w, to.h - from.h});
            }
            const Vec2 size{wire.capture[2] / wire.scale, wire.capture[3] / wire.scale};
            native.advance(std::min(wire.delta_s, hyprimate::STALL_SECONDS), size, params,
                (wire.flags & (HYPRIMATE_WINDOW_POINTER_VALID | HYPRIMATE_WINDOW_MOVE_HELD)) ==
                    (HYPRIMATE_WINDOW_POINTER_VALID | HYPRIMATE_WINDOW_MOVE_HELD));
            const SmokeFrame frame = native.frame(size);
            const bool active = native.active();
            const auto expected_status = active ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
            const auto expected_action = (entry && wire.event == static_cast<std::uint32_t>(s::Event::Open))
                ? HYPRIMATE_WINDOW_DRIVE : HYPRIMATE_WINDOW_ACTION_NONE;
            if (result.status != expected_status || result.action != expected_action)
                fail("input contract mismatch at " + context + " Observe: native status/action=" +
                    std::to_string(expected_status) + "/" + std::to_string(expected_action) +
                    " candidate=" + std::to_string(result.status) + "/" + std::to_string(result.action));

            TickState state{.tick = wire.tick, .terminal = !active,
                .source_box = read_box(wire.capture), .native_frame = frame,
                .native_bounds = native.bounds(size), .native_local_elapsed = frame.time - event_native_origin,
                .observation = wire};
            if (state.terminal) {
                const double interval_start = wire.event_elapsed_s - wire.delta_s;
                const double interval_end = wire.event_elapsed_s;
                if (!(state.native_local_elapsed > interval_start - TIME_TOLERANCE &&
                        state.native_local_elapsed <= interval_end + TIME_TOLERANCE))
                    fail("input contract mismatch at " + context +
                        " terminal native time is outside host observation interval: native=" +
                        std::to_string(state.native_local_elapsed) + " host-interval=(" +
                        std::to_string(interval_start) + ", " + std::to_string(interval_end) + "]");
                return state;
            }

            auto project = wire;
            project.phase = HYPRIMATE_WINDOW_PROJECT;
            project.delta_s = 0;
            const s::Frame shader_frame{.tick = wire.tick,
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
            if (!instance.project_window(project, shader_frame, error))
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

        PackageRender render_owner(s::Instance &instance, const s::Source &source, OutputTarget &output,
            const Box &box, std::uint64_t tick, Image &pixels, std::string &error) {
            return render_package(instance, source, package_target(box, output), output, pixels,
                s::WindowDrawMode::Owner, tick, error);
        }

        void check_render_counts(const TickState &state, const NativeRender &native,
            const PackageRender &candidate, GLint &frozen_grid_width, GLint &frozen_grid_height,
            std::size_t &native_allocations, std::uint64_t &candidate_allocations,
            std::uint64_t &native_update_draws, std::uint64_t &candidate_update_passes) {
            const bool prime = state.native_frame.time == 0 && state.tick == 1;
            const unsigned expected_solver_draws = prime ? 0U : 27U;
            require(native.solver_draws == expected_solver_draws,
                "native GPU update draw count at tick " + std::to_string(state.tick) +
                    " was " + std::to_string(native.solver_draws) + " expected " +
                    std::to_string(expected_solver_draws));
            require(candidate.solver_draws == expected_solver_draws,
                "candidate GPU update draw count at tick " + std::to_string(state.tick) +
                    " was " + std::to_string(candidate.solver_draws) + " expected " +
                    std::to_string(expected_solver_draws));
            require(candidate.update_passes == expected_solver_draws,
                "candidate GPU update-pass counter at tick " + std::to_string(state.tick) +
                    " was " + std::to_string(candidate.update_passes) + " expected " +
                    std::to_string(expected_solver_draws));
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
            Worst &full_worst, Worst &active_worst, bool print) {
            if (print) save_pair(capture, state.tick, label, native, candidate);
            const ComparedFrame errors = compare_frames(native, candidate, state.source_box,
                native_capture_bounds(state.native_bounds), read_box(state.staged.pose.bounds), state.tick, label);
            if (print) print_errors(state.tick, label, errors);
            update_worst(full_worst, errors.full, state.tick);
            update_worst(active_worst, errors.active, state.tick);
        }

        int run(int argc, char **argv, Harness &harness, const SSmokePrograms &programs) try {
            std::filesystem::path package_path, capture_dir;
            if (const char *capture = std::getenv("SMOKE_CAPTURE_DIR"); capture != nullptr)
                capture_dir = capture;
            bool require_es30 = false;
            for (int i = 1; i < argc; ++i) {
                const std::string_view arg(argv[i]);
                if (arg == "--package" && i + 1 < argc) package_path = argv[++i];
                else if (arg == "--require-es30") require_es30 = true;
                else if (arg == "--capture-dir" && i + 1 < argc) capture_dir = argv[++i];
                else {
                    std::fprintf(stderr,
                        "usage: %s --package <absolute-effect.json> [--require-es30] [--capture-dir DIR]\n",
                        argv[0]);
                    return 2;
                }
            }
            if (package_path.empty() || !package_path.is_absolute()) {
                std::fprintf(stderr, "usage: %s --package <absolute-effect.json> [--require-es30] [--capture-dir DIR]\n",
                    argv[0]);
                return 2;
            }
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
            std::fprintf(stderr, "%s | %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));

            auto loaded = s::load_package(package_path.string());
            if (!loaded) fail("cannot load staged Smoke package: " + loaded.error());
            validate_package_contract(*loaded);
            auto values = s::parameter_values(*loaded);
            if (!values) fail("cannot read Smoke package defaults: " + values.error());
            const SmokeParams params = movement_parameters(*loaded, *values);
            s::Program program;
            std::string error;
            error.clear();
            if (!program.initialize_window(std::move(*loaded), *values, error, eglGetProcAddress))
                fail("cannot initialize raw GLES Smoke package: " +
                    (error.empty() ? "runtime returned no diagnostic" : error));
            s::Instance instance;
            error.clear();
            if (!instance.initialize(program, 160, 120, error))
                fail("cannot initialize Smoke package instance: " +
                    (error.empty() ? "runtime returned no diagnostic" : error));

            glBindTexture(GL_TEXTURE_2D, harness.texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            constexpr unsigned INITIAL_WIDTH = 160, INITIAL_HEIGHT = 120;
            harness.upload(source_image(INITIAL_WIDTH, INITIAL_HEIGHT), INITIAL_WIDTH, INITIAL_HEIGHT);
            OutputTarget native_output(CANVAS_WIDTH, CANVAS_HEIGHT);
            OutputTarget candidate_output(CANVAS_WIDTH, CANVAS_HEIGHT);
            CSmokeField native_field;
            struct ReleaseField {
                CSmokeField &field;
                ~ReleaseField() { field.release(); }
            } release_field{native_field};

            Smoke native;
            native.seed(ACQUISITION_SEED);
            double event_native_origin = 0;
            Box source_box{.x = 260, .y = 196, .w = INITIAL_WIDTH, .h = INITIAL_HEIGHT};
            const Box screen{.x = 0, .y = 0, .w = CANVAS_WIDTH, .h = CANVAS_HEIGHT};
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

            const auto source_for = [&](const Box &box) {
                return s::Source{.texture = harness.texture,
                    .width = static_cast<unsigned>(box.w), .height = static_cast<unsigned>(box.h),
                    .uv = {0.F, 0.F, 1.F, 1.F}};
            };
            const auto target_for = [&](const Box &box) {
                return SSmokeTarget{.origin = {0, 0}, .source_pos = {box.x, box.y},
                    .source_size = {box.w, box.h}};
            };
            const auto compare_open = [&](std::string_view route_name, const s::Values &open_values,
                const std::optional<hyprimate::EdgeFrame> &edge) {
                s::Instance open_instance;
                error.clear();
                if (!open_instance.initialize(program, 160, 120, error))
                    fail("cannot initialize Smoke Open comparison instance: " +
                        (error.empty() ? "runtime returned no diagnostic" : error));
                SmokeParams open_params = params;
                open_params.turbulence = scalar(
                    program.package(), open_values, "cfg_transit_turbulence");
                Smoke open_native;
                open_native.seed(ACQUISITION_SEED);
                CSmokeField open_field;
                struct ReleaseOpenField {
                    CSmokeField &field;
                    ~ReleaseOpenField() { field.release(); }
                } release_open_field{open_field};
                OutputTarget open_native_output(CANVAS_WIDTH, CANVAS_HEIGHT);
                OutputTarget open_candidate_output(CANVAS_WIDTH, CANVAS_HEIGHT);
                const Box open_box = source_box;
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
                        HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE |
                            (sample == 0 ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0),
                        delta, elapsed, open_box, open_box, screen, std::nullopt,
                        ACQUISITION_SEED + 3, edge, OPEN_SECONDS);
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

                    const auto native_target = target_for(open_box);
                    const auto source = source_for(open_box);
                    const auto native_counts = render_native(harness, open_field, state.native_frame,
                        native_target, open_native_output, open_native_pixels, true);
                    const auto candidate_counts = render_owner(open_instance, source,
                        open_candidate_output, open_box, state.tick, open_candidate_pixels, error);
                    check_render_counts(state, native_counts, candidate_counts,
                        open_grid_width, open_grid_height, open_native_allocations,
                        open_candidate_allocations, open_native_draws, open_candidate_passes);
                    if (sample != 0) ++positive_open_ticks;
                    last_rendered_tick = state.tick;

                    const double native_phase = state.native_local_elapsed / OPEN_SECONDS;
                    const double candidate_phase = state.staged.frame.elapsed /
                        state.staged.frame.duration;
                    require(close(native_phase, candidate_phase, TIME_TOLERANCE),
                        "Open native/package normalized phases differ at tick " +
                            std::to_string(state.tick) + ": native=" + std::to_string(native_phase) +
                            " candidate=" + std::to_string(candidate_phase));
                    const std::string label = std::string(route_name) +
                        (sample == 0 ? "-open-prime" : sample == 1 ? "-open-first-step" : "-open");
                    compare_and_capture(state, label, open_native_pixels, open_candidate_pixels,
                        capture_dir, open_full_worst, open_active_worst,
                        sample == 0 || sample == 1 || sample == 83);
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

            compare_open("inside", *values, std::nullopt);
            auto bottom_open_values = *values;
            const auto direction_parameter = std::ranges::find(
                program.package().parameters, std::string_view{"direction"}, &s::Parameter::name);
            require(direction_parameter != program.package().parameters.end(),
                "input contract mismatch: configured Bottom Open requires direction parameter");
            const auto direction_index = static_cast<std::size_t>(
                direction_parameter - program.package().parameters.begin());
            require(bottom_open_values[direction_index].type == s::ValueType::Int,
                "input contract mismatch: configured Bottom Open direction is not an integer");
            bottom_open_values[direction_index].integer = 2;
            const auto bottom_open_edge = hyprimate::resolve_edge_frame(source_box, source_box, screen, {},
                hyprimate::Edge::Bottom, true);
            require(bottom_open_edge && bottom_open_edge->edge == hyprimate::Edge::Bottom,
                "input contract mismatch: synthetic capture cannot resolve configured Bottom Open");
            compare_open("bottom", bottom_open_values, bottom_open_edge);

            const auto run_observation = [&](s::Event event, std::uint32_t prior_event,
                std::uint32_t flags, double delta, double elapsed, const Box &now, const Box &goal,
                const std::optional<std::pair<Box, Box>> &motion,
                const std::optional<hyprimate::EdgeFrame> &edge) {
                const std::uint64_t event_seed = ACQUISITION_SEED +
                    (event == s::Event::Move ? 1U : event == s::Event::Close ? 2U : 3U);
                auto wire = make_observation(++tick, event, prior_event, flags, delta, elapsed,
                    now, goal, screen, motion, event_seed, edge);
                return observe_project(instance, native, params, *values, wire, event_native_origin, error);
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
                const auto state = run_observation(s::Event::Move,
                    HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                    HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
                        HYPRIMATE_WINDOW_WORKSPACE_VISIBLE | (sample == 0 ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0),
                    delta, move_elapsed, source_box, source_box,
                    std::pair{previous, source_box}, std::nullopt);
                require(!state.terminal, "Smoke Move became terminal before Prime/positive replay");
                const auto native_target = target_for(source_box);
                const auto source = source_for(source_box);
                const auto native_counts = render_native(harness, native_field, state.native_frame,
                    native_target, native_output, native_pixels, true);
                const auto candidate_counts = render_owner(instance, source, candidate_output,
                    source_box, state.tick, candidate_pixels, error);
                check_render_counts(state, native_counts, candidate_counts,
                    grid_width, grid_height, native_allocations, candidate_allocations,
                    native_update_draws, candidate_update_passes);
                const auto label = sample == 0 ? std::string_view("move-prime") :
                    sample == 1 ? std::string_view("move-first-step") :
                    sample == 29 ? std::string_view("move-wake") : std::string_view("move");
                compare_and_capture(state, label, native_pixels, candidate_pixels, capture_dir,
                    full_worst, active_worst, sample == 0 || sample == 1 || sample == 29);
                if (sample == 29) {
                    const auto native_alpha = outside_source_alpha(native_pixels, source_box);
                    const auto candidate_alpha = outside_source_alpha(candidate_pixels, source_box);
                    require(native_alpha.nonzero > 0 && native_alpha.sum > 1000 &&
                            candidate_alpha.nonzero > 0 && candidate_alpha.sum > 1000,
                        "Move wake did not produce visible alpha outside the synthetic source");
                }
                if (sample != 0) ++observed_updates;
                last_owner = state;
                last_native_pixels = native_pixels;
                last_candidate_pixels = candidate_pixels;
                if (sample == 0) {
                    // Prime is storage publication only; neither route may run solver passes.
                    require(native_counts.draws == 1 && candidate_counts.draws == 1,
                        "Prime must composite once without solver draws");
                    require(native_counts.grid_width == 0 && candidate_counts.grid_width == 0,
                        "Prime unexpectedly submitted a solver draw");
                    const auto native_alpha = outside_source_alpha(native_pixels, source_box);
                    const auto candidate_alpha = outside_source_alpha(candidate_pixels, source_box);
                    require(native_alpha.sum == 0 && candidate_alpha.sum == 0,
                        "Prime should leave all wake/outside-source alpha transparent");
                }
            }

            // Positive tick 31 is observed/projected but deliberately not owned. Replay tick 30's
            // committed receipt with its old frame and source placement on both routes.
            const auto package_stats_before_missed = instance.statistics();
            const Box before_missed = source_box;
            source_box.x += 12;
            move_elapsed += FRAME_SECONDS;
            const auto missed = run_observation(s::Event::Move, HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT,
                HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
                    HYPRIMATE_WINDOW_WORKSPACE_VISIBLE,
                FRAME_SECONDS, move_elapsed, source_box, source_box,
                std::pair{before_missed, source_box}, std::nullopt);
            const auto package_stats_after_missed = instance.statistics();
            // Observe and Project are counted as update passes even when no GPU work is owned.
            require(package_stats_after_missed.update_passes == package_stats_before_missed.update_passes + 2 &&
                    package_stats_after_missed.draws == package_stats_before_missed.draws &&
                    package_stats_after_missed.allocations == package_stats_before_missed.allocations &&
                    package_stats_after_missed.upload_bytes == package_stats_before_missed.upload_bytes,
                "missed positive Project did not stay CPU-only");
            require(!missed.terminal && last_owner && last_owner->tick + 1 == missed.tick,
                "missed positive Project fixture is not consecutive to its pinned owner");
            const auto *committed_before_replay = instance.window_pose(s::WindowPoseSelection::Committed);
            require(committed_before_replay && committed_before_replay->tick == last_owner->tick,
                "missed Project changed the previously committed package receipt");
            const auto replay_native_counts = render_native(harness, native_field,
                last_owner->native_frame, target_for(last_owner->source_box), native_output, native_pixels, false);
            const auto package_stats_before_replay = instance.statistics();
            const auto replay_candidate_counts = render_package(instance, source_for(last_owner->source_box),
                package_target(last_owner->source_box, candidate_output), candidate_output,
                candidate_pixels, s::WindowDrawMode::Replay, last_owner->tick, error);
            require(replay_native_counts.solver_draws == 0 && replay_candidate_counts.solver_draws == 0 &&
                    replay_native_counts.draws == 1 && replay_candidate_counts.draws == 1,
                "Replay must composite the pinned state without running either fluid solver");
            const auto replay_errors = compare_frames(native_pixels, candidate_pixels,
                last_owner->source_box, native_capture_bounds(last_owner->native_bounds),
                read_box(last_owner->staged.pose.bounds), missed.tick, "missed-project-replay");
            print_errors(missed.tick, "missed-replay", replay_errors);
            update_worst(full_worst, replay_errors.full, missed.tick);
            update_worst(active_worst, replay_errors.active, missed.tick);
            save_pair(capture_dir, missed.tick, "missed-project-replay", native_pixels, candidate_pixels);
            require(native_pixels.size() == last_native_pixels.size() &&
                    std::equal(native_pixels.begin(), native_pixels.end(), last_native_pixels.begin()) &&
                    candidate_pixels.size() == last_candidate_pixels.size() &&
                    std::equal(candidate_pixels.begin(), candidate_pixels.end(), last_candidate_pixels.begin()),
                "same-driver Replay changed its pinned RGBA8 frame");
            require(replay_candidate_counts.update_passes == 0 &&
                    replay_candidate_counts.statistics.update_passes == package_stats_before_replay.update_passes &&
                    replay_candidate_counts.statistics.draws == package_stats_before_replay.draws + 1 &&
                    replay_candidate_counts.statistics.allocations == package_stats_before_replay.allocations,
                "Replay advanced package update/allocation counters or failed to issue one composite draw");
            require(committed_before_replay->tick == last_owner->tick,
                "Replay did not retain the old committed owner receipt");

            // Retained resize near pixel-center boundaries, without reallocating the first-owner grid.
            const Box before_resize = source_box;
            const double centre_x = source_box.x + source_box.w * 0.5;
            const double centre_y = source_box.y + source_box.h * 0.5;
            source_box = {.x = centre_x - 95.49999, .y = centre_y - 47.50001, .w = 192, .h = 96};
            resize_elapsed = FRAME_SECONDS;
            const auto resized_pixels = source_image(192, 96);
            harness.upload(resized_pixels, 192, 96);
            const auto resized = run_observation(s::Event::Resize,
                static_cast<std::uint32_t>(s::Event::Move),
                HYPRIMATE_WINDOW_EVENT_ENTRY | HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY |
                    HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
                    HYPRIMATE_WINDOW_WORKSPACE_VISIBLE,
                FRAME_SECONDS, resize_elapsed, source_box, source_box,
                std::pair{before_resize, source_box}, std::nullopt);
            require(!resized.terminal, "retained Resize became terminal");
            const auto native_resize_counts = render_native(harness, native_field, resized.native_frame,
                target_for(source_box), native_output, native_pixels, true);
            const auto candidate_resize_counts = render_owner(instance, source_for(source_box),
                candidate_output, source_box, resized.tick, candidate_pixels, error);
            check_render_counts(resized, native_resize_counts, candidate_resize_counts,
                grid_width, grid_height, native_allocations, candidate_allocations,
                native_update_draws, candidate_update_passes);
            ++observed_updates;
            compare_and_capture(resized, "retained-resize", native_pixels, candidate_pixels,
                capture_dir, full_worst, active_worst, true);
            require(native_resize_counts.textures == 0 && native_resize_counts.framebuffers == 0 &&
                    candidate_resize_counts.textures == 0 && candidate_resize_counts.framebuffers == 0,
                "centered Resize reallocated a first-owner GPU grid");
            const Image resize_native_rest = native_pixels;
            const Image resize_candidate_rest = candidate_pixels;
            last_owner = resized;

            // Fixed Bottom Close starts on the retained capture and keeps the source crop pinned.
            const auto edge = hyprimate::resolve_edge_frame(source_box, source_box, screen, {},
                hyprimate::Edge::Bottom, true);
            require(edge && edge->edge == hyprimate::Edge::Bottom,
                "input contract mismatch: synthetic capture cannot resolve fixed Bottom close");
            const std::uint32_t close_flags = HYPRIMATE_WINDOW_EVENT_ENTRY |
                HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY | HYPRIMATE_WINDOW_DYING |
                HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
                HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
            const auto closing = run_observation(s::Event::Close,
                static_cast<std::uint32_t>(s::Event::Resize), close_flags, 0, 0,
                source_box, source_box, std::nullopt, edge);
            require(!closing.terminal, "fixed Bottom Close completed on entry");
            const auto close_native_counts = render_native(harness, native_field, closing.native_frame,
                target_for(source_box), native_output, native_pixels, true);
            const auto close_candidate_counts = render_owner(instance, source_for(source_box),
                candidate_output, source_box, closing.tick, candidate_pixels, error);
            require(close_native_counts.solver_draws == 0 && close_candidate_counts.solver_draws == 0,
                "zero-delta Close entry unexpectedly advanced the fluid solver");
            require(close_candidate_counts.update_passes == 0,
                "zero-delta Close entry incremented candidate update-pass counters");
            compare_and_capture(closing, "bottom-close-entry", native_pixels, candidate_pixels,
                capture_dir, full_worst, active_worst, true);
            const auto check_solid = [&](const Image &image, const Image &rest,
                const Box &local_bounds, const char *route) {
                const Box envelope = absolute_box(source_box, local_bounds);
                const int x0 = std::clamp(static_cast<int>(std::floor(envelope.x)),
                    0, static_cast<int>(CANVAS_WIDTH));
                const int y0 = std::clamp(static_cast<int>(std::floor(envelope.y)),
                    0, static_cast<int>(CANVAS_HEIGHT));
                const int x1 = std::clamp(static_cast<int>(std::ceil(envelope.x + envelope.w)),
                    0, static_cast<int>(CANVAS_WIDTH));
                const int y1 = std::clamp(static_cast<int>(std::ceil(envelope.y + envelope.h)),
                    0, static_cast<int>(CANVAS_HEIGHT));
                unsigned best_before = 0, best_now = 0;
                for (int y = y0; y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        const std::size_t at = static_cast<std::size_t>(y) * CANVAS_WIDTH +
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
            check_solid(native_pixels, resize_native_rest,
                native_capture_bounds(closing.native_bounds), "native");
            check_solid(candidate_pixels, resize_candidate_rest,
                read_box(closing.staged.pose.bounds), "candidate");
            last_owner = closing;

            for (unsigned close_tick = 1; ; ++close_tick) {
                close_elapsed += FRAME_SECONDS;
                const auto state = run_observation(s::Event::Close,
                    static_cast<std::uint32_t>(s::Event::Resize),
                    HYPRIMATE_WINDOW_DYING | HYPRIMATE_WINDOW_OPEN_ENABLED |
                        HYPRIMATE_WINDOW_MOVEMENT_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE,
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
                const auto native_counts = render_native(harness, native_field, state.native_frame,
                    target_for(source_box), native_output, native_pixels, true);
                const auto candidate_counts = render_owner(instance, source_for(source_box),
                    candidate_output, source_box, state.tick, candidate_pixels, error);
                require(native_counts.solver_draws == 27 && candidate_counts.solver_draws == 27 &&
                        candidate_counts.update_passes == 27,
                    "positive fixed Bottom Close tick did not run 27 native/candidate solver draws/update passes");
                native_update_draws += native_counts.solver_draws;
                candidate_update_passes += candidate_counts.update_passes;
                require(native_counts.textures == 0 && native_counts.framebuffers == 0 &&
                        candidate_counts.textures == 0 && candidate_counts.framebuffers == 0,
                    "fixed Bottom Close reallocated the retained first-owner grid");
                const auto label = close_tick <= 8 ? std::string_view("bottom-close-early") :
                    close_tick % 30 == 0 ? std::string_view("bottom-close-dispersal") :
                    std::string_view("bottom-close");
                compare_and_capture(state, label, native_pixels, candidate_pixels, capture_dir,
                    full_worst, active_worst, close_tick <= 8 || close_tick % 30 == 0);
                if (close_tick <= 8) {
                    check_solid(native_pixels, resize_native_rest,
                        native_capture_bounds(state.native_bounds), "native");
                    check_solid(candidate_pixels, resize_candidate_rest,
                        read_box(state.staged.pose.bounds), "candidate");
                }
                if (close_tick == 30) {
                    const auto a = outside_source_alpha(native_pixels, source_box);
                    const auto b = outside_source_alpha(candidate_pixels, source_box);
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
            instance.release();
            program.release();
            return 0;
        } catch (const std::exception &error) {
            std::fprintf(stderr, "Smoke package replay: %s\n", error.what());
            return 1;
        }
    }  // namespace smoke_package_replay

    int run_smoke_package_replay(int argc, char **argv, Harness &harness,
        const SSmokePrograms &programs) {
        return smoke_package_replay::run(argc, argv, harness, programs);
    }
}  // namespace
